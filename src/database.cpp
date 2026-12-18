// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "database.h"
#include "stats.h"

#include "configmanager.h"

#if __has_include(<mariadb/errmsg.h>)
#  include <mariadb/errmsg.h>
#else
#  include <mysql/errmsg.h>
#endif

#if __has_include(<mariadb/mysqld_error.h>)
#  include <mariadb/mysqld_error.h>
#else
#  include <mysql/mysqld_error.h>
#endif

#ifndef ER_LOCK_DEADLOCK
#define ER_LOCK_DEADLOCK 1213
#endif
#ifndef ER_LOCK_WAIT_TIMEOUT
#define ER_LOCK_WAIT_TIMEOUT 1205
#endif
#ifndef ER_LOCK_NOWAIT
#define ER_LOCK_NOWAIT 3572 // MySQL 8: NOWAIT found the row locked (MariaDB reports 1205)
#endif
#include "logger.h"
#include <fmt/format.h>
#include <algorithm>
#include <atomic>
#include <cctype>

static constexpr int MAX_RECONNECT_ATTEMPTS = 3;
static constexpr unsigned int MYSQL_CONNECT_TIMEOUT_SECONDS = 5;
static constexpr auto RECONNECT_BACKOFF = std::chrono::seconds(5);
static constexpr unsigned int MYSQL_TIMEOUT_SECONDS = 30;
static constexpr uint64_t DB_INSERT_PACKET_SAFETY_MARGIN = 4096;

namespace {
uint64_t projectedInsertQueryLength(size_t currentLength, size_t additionalGrowth, size_t upsertClauseLength)
{
	// buildQuery() returns: query + " " + values + upsertClause
	return static_cast<uint64_t>(currentLength) + additionalGrowth + 1 + upsertClauseLength;
}

thread_local std::vector<std::string>* tlsQueryCapture = nullptr;
// Set by Database::QuietLockBusyScope: the caller expects and handles lock-busy failures.
thread_local bool tlsQuietLockBusy = false;
// Set by executeSessionCommand: a lost connection is restored but the statement not replayed.
thread_local bool tlsNoReplay = false;
// Set by escapeBlob when it had to return '' for a value it could not escape.
thread_local bool tlsEscapeFailed = false;
// The last connection's charset escapes like escapeOffline (see Database::escapeOffline).
std::atomic<bool> offlineEscapeSafe{false};

bool isLockBusyError(unsigned int error) { return error == ER_LOCK_WAIT_TIMEOUT || error == ER_LOCK_NOWAIT; }
thread_local bool tlsSuppressConnectionErrorLogging = false;

class ScopedConnectionErrorLoggingSuppression final
{
public:
	ScopedConnectionErrorLoggingSuppression() noexcept : previousValue(tlsSuppressConnectionErrorLogging)
	{
		tlsSuppressConnectionErrorLogging = true;
	}

	~ScopedConnectionErrorLoggingSuppression()
	{
		tlsSuppressConnectionErrorLogging = previousValue;
	}

	ScopedConnectionErrorLoggingSuppression(const ScopedConnectionErrorLoggingSuppression&) = delete;
	ScopedConnectionErrorLoggingSuppression& operator=(const ScopedConnectionErrorLoggingSuppression&) = delete;

private:
	bool previousValue;
};

// Account Manager SQL contains identifiers and credential hashes. Database error
// strings can repeat the same values (for example on a duplicate-key failure).
bool isAccountQuery(std::string_view query)
{
	return query.find("`accounts`") != std::string_view::npos;
}

#ifdef STATS_ENABLED
void recordSqlStats(std::string_view query, std::chrono::steady_clock::time_point start)
{
	if (!g_stats.isEnabled() || !g_stats.isRunning()) {
		return;
	}

	if (isAccountQuery(query)) {
		query = "[account query]";
	}
	uint64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
	g_stats.addSqlStats(std::make_unique<Stat>(ns, std::string(query.substr(0, 100)), std::string(query.substr(0, 256))));
}
#endif

struct ThreadCleanup
{
	bool init()
	{
		if (initialized) {
			return true;
		}

		if (mysql_thread_init() != 0) {
			return false;
		}

		initialized = true;
		return true;
	}

	void shutdown()
	{
		if (!initialized) {
			return;
		}

		mysql_thread_end();
		initialized = false;
	}

	~ThreadCleanup()
	{
		shutdown();
	}

private:
	bool initialized = false;
};

ThreadCleanup& getThreadCleanup()
{
	static thread_local ThreadCleanup cleanup;
	return cleanup;
}

Database::ConnectionError::Kind classifyConnectionError(unsigned int code, std::string_view message)
{
	std::string normalized(message);
	std::ranges::transform(normalized, normalized.begin(), [](unsigned char ch) {
		return static_cast<char>(std::tolower(ch));
	});

	if (normalized.find("timed out") != std::string::npos || normalized.find("timeout") != std::string::npos) {
		return Database::ConnectionError::Kind::TIMED_OUT;
	}
	if (code == ER_BAD_DB_ERROR) {
		return Database::ConnectionError::Kind::UNKNOWN_DATABASE;
	}
	if (code == ER_ACCESS_DENIED_ERROR) {
		return Database::ConnectionError::Kind::ACCESS_DENIED;
	}
	if (code == CR_UNKNOWN_HOST) {
		return Database::ConnectionError::Kind::UNKNOWN_HOST;
	}
	if (code == CR_CONNECTION_ERROR || code == CR_CONN_HOST_ERROR) {
		return Database::ConnectionError::Kind::CANNOT_CONNECT;
	}
	return Database::ConnectionError::Kind::OTHER;
}
} // namespace

static tfs::detail::Mysql_ptr connectToDatabase(const Database::ConnectionParams& params, const bool retryIfError,
                                                const bool logConnectionError,
                                                Database::ConnectionError& lastConnectionError)
{
	for (int retryCount = 0; ; ++retryCount) {
		if (retryCount > 0) {
			if (!retryIfError || retryCount > MAX_RECONNECT_ATTEMPTS) {
				if (retryIfError) {
					LOG_ERROR(fmt::format(">> Database: failed to connect after {} attempts. Giving up.", MAX_RECONNECT_ATTEMPTS));
				}
				return nullptr;
			}
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}

		tfs::detail::Mysql_ptr handle{mysql_init(nullptr)};
		if (!handle) {
			lastConnectionError = {0, "Failed to initialize MySQL connection handle.",
			                       Database::ConnectionError::Kind::OTHER};
			if (logConnectionError) {
				LOG_ERROR(">> Database: failed to initialize MySQL connection handle.");
			}
			continue;
		}

		// Set query timeouts to prevent hanging
		{
			unsigned int connectTimeout = MYSQL_CONNECT_TIMEOUT_SECONDS;
			mysql_options(handle.get(), MYSQL_OPT_CONNECT_TIMEOUT, &connectTimeout);
			unsigned int readTimeout = MYSQL_TIMEOUT_SECONDS;
			unsigned int writeTimeout = MYSQL_TIMEOUT_SECONDS;
			mysql_options(handle.get(), MYSQL_OPT_READ_TIMEOUT, &readTimeout);
			mysql_options(handle.get(), MYSQL_OPT_WRITE_TIMEOUT, &writeTimeout);
		}

		// Disable SSL enforcement and verification
#if defined(_WIN32)
		{
			bool ssl_enforce = false;
			bool ssl_verify = false;
			mysql_options(handle.get(), MYSQL_OPT_SSL_ENFORCE, &ssl_enforce);
			mysql_options(handle.get(), MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &ssl_verify);
		}

#else
		{
			#if defined(MARIADB_VERSION_ID)
			bool ssl_enforce = false;
			bool ssl_verify  = false;
			mysql_options(handle.get(), MYSQL_OPT_SSL_ENFORCE, &ssl_enforce);
			mysql_options(handle.get(), MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &ssl_verify);
		    mysql_ssl_set(handle.get(), nullptr, nullptr, nullptr, nullptr, nullptr);
#else
			unsigned int ssl_mode = SSL_MODE_DISABLED;
			mysql_options(handle.get(), MYSQL_OPT_SSL_MODE, &ssl_mode);
#endif
		}
#endif

		// connects to database
		const char* socket = params.socket.empty() ? nullptr : params.socket.c_str();
		if (!mysql_real_connect(handle.get(), params.host.c_str(), params.user.c_str(), params.password.c_str(),
		                        params.database.c_str(), static_cast<unsigned int>(params.port), socket, 0)) {
			lastConnectionError = {mysql_errno(handle.get()), mysql_error(handle.get()),
			                       classifyConnectionError(mysql_errno(handle.get()), mysql_error(handle.get()))};
			if (logConnectionError) {
				LOG_ERROR("MySQL connection error {}: {}", lastConnectionError.code, lastConnectionError.message);
			}
			continue;
		}
		lastConnectionError = {};
		return handle;
	}
}

static bool isLostConnectionError(const unsigned error)
{
	return error == CR_SERVER_LOST || error == CR_SERVER_GONE_ERROR || error == CR_CONN_HOST_ERROR ||
	       error == 1053 /*ER_SERVER_SHUTDOWN*/ || error == CR_CONNECTION_ERROR;
}

// Statement verb and target only (stops before column lists, assignments and literals).
static std::string_view queryHeadForLog(std::string_view query)
{
	const size_t end = query.find_first_of("(='\"");
	return query.substr(0, std::min<size_t>(end == std::string_view::npos ? query.size() : end, 64));
}

enum class TransactionEnd { None, Commit, Rollback };

// Classifies raw-SQL statements that end a transaction (ROLLBACK TO SAVEPOINT does not).
static TransactionEnd transactionEndOf(std::string_view query)
{
	const auto isDelim = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';'; };
	const auto nextWord = [&isDelim](std::string_view& q) {
		while (!q.empty() && isDelim(q.front())) {
			q.remove_prefix(1);
		}
		size_t len = 0;
		while (len < q.size() && !isDelim(q[len])) {
			++len;
		}
		std::string word;
		for (size_t i = 0; i < len; ++i) {
			word.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(q[i]))));
		}
		q.remove_prefix(len);
		return word;
	};
	std::string_view q = query;
	const std::string verb = nextWord(q);
	if (verb == "COMMIT") {
		return TransactionEnd::Commit;
	}
	if (verb == "ROLLBACK") {
		std::string next = nextWord(q);
		if (next == "WORK") {
			next = nextWord(q);
		}
		return next == "TO" ? TransactionEnd::None : TransactionEnd::Rollback;
	}
	return TransactionEnd::None;
}

static bool isReadOnlyStatement(std::string_view query)
{
	while (!query.empty() && (query.front() == ' ' || query.front() == '\t' || query.front() == '\n' ||
	                          query.front() == '\r' || query.front() == '(')) {
		query.remove_prefix(1);
	}
	auto startsWith = [&query](std::string_view word) {
		if (query.size() < word.size()) {
			return false;
		}
		for (size_t i = 0; i < word.size(); ++i) {
			if (std::toupper(static_cast<unsigned char>(query[i])) != word[i]) {
				return false;
			}
		}
		return true;
	};
	// Also covers session/transaction-control statements, which are safe to re-run on a fresh connection
	// when issued outside a transaction (nothing is applied that could be duplicated).
	return startsWith("SELECT") || startsWith("SHOW") || startsWith("DESCRIBE") || startsWith("EXPLAIN") ||
	       startsWith("START TRANSACTION") || startsWith("BEGIN") || startsWith("ROLLBACK") || startsWith("SET ");
}

static bool isValidSqlIdentifier(std::string_view identifier)
{
	if (identifier.empty()) {
		return false;
	}
	const auto isIdentifierHead = [](unsigned char ch) {
		return std::isalpha(ch) || ch == '_';
	};
	const auto isIdentifierTail = [](unsigned char ch) {
		return std::isalnum(ch) || ch == '_';
	};
	if (!isIdentifierHead(static_cast<unsigned char>(identifier.front()))) {
		return false;
	}
	return std::all_of(identifier.begin() + 1, identifier.end(), [isIdentifierTail](char ch) {
		return isIdentifierTail(static_cast<unsigned char>(ch));
	});
}

static void logQueryError(tfs::detail::Mysql_ptr& handle, std::string_view query, std::string_view operation = "mysql_real_query")
{
	if (tlsQuietLockBusy && isLockBusyError(mysql_errno(handle.get()))) {
		return;
	}
	if (isAccountQuery(query)) {
		LOG_ERROR("[Error - {}] Account query failed (SQL error {}).", operation, mysql_errno(handle.get()));
	} else {
		LOG_ERROR(fmt::format("[Error - {}] Query: {}\nMessage: {}", operation, query.substr(0, 256), mysql_error(handle.get())));
	}
}

// Single-attempt query execution. Reconnect/retry is handled by the Database member methods.
static bool executeQuery(tfs::detail::Mysql_ptr& handle, std::string_view query, bool logError = true)
{
	if (mysql_real_query(handle.get(), query.data(), query.length()) != 0) {
		if (logError) {
			logQueryError(handle, query);
		}
		return false;
	}
	return true;
}

bool Database::connect()
{
	static std::once_flag libraryInitFlag;
	std::call_once(libraryInitFlag, [this]() {
		if (mysql_library_init(0, nullptr, nullptr) != 0) {
			setLastConnectionError({0, "Failed to initialize the MySQL client library.",
			                        ConnectionError::Kind::OTHER});
			return;
		}

		libraryInitialized = true;
		LOG_DATABASE(">> Database running in per-thread connection mode (one MySQL connection per worker thread).");
	});

	if (!libraryInitialized) {
		return false;
	}

	connectionParams = ConnectionParams{
		std::string(getString(ConfigManager::MYSQL_HOST)),
		std::string(getString(ConfigManager::MYSQL_USER)),
		std::string(getString(ConfigManager::MYSQL_PASS)),
		std::string(getString(ConfigManager::MYSQL_DB)),
		std::string(getString(ConfigManager::MYSQL_SOCK)),
		static_cast<int>(getInteger(ConfigManager::SQL_PORT))
	};

	ConnectionContext& ctx = [this]() -> ConnectionContext& {
		ScopedConnectionErrorLoggingSuppression guard;
		return getContext();
	}();
	if (!ctx.handle) {
		return false;
	}

	return true;
}

Database::ConnectionError Database::getLastConnectionError() const
{
	std::scoped_lock lock(connectionErrorMutex);
	return lastConnectionError;
}

void Database::setLastConnectionError(ConnectionError error) const
{
	std::scoped_lock lock(connectionErrorMutex);
	lastConnectionError = std::move(error);
}

bool Database::establishConnection(ConnectionContext& ctx, const bool retryIfError,
                                   const bool logConnectionError) const
{
	if (!connectionParams) {
		setLastConnectionError({0, "Database connection parameters were not initialized.",
		                        ConnectionError::Kind::OTHER});
		if (logConnectionError) {
			LOG_ERROR(">> Database: connection parameters not initialized.");
		}
		return false;
	}

	if (!getThreadCleanup().init()) {
		setLastConnectionError({0, "Failed to initialize MySQL thread state.", ConnectionError::Kind::OTHER});
		if (logConnectionError) {
			LOG_ERROR(">> Database: failed to initialize MySQL thread state.");
		}
		return false;
	}

	ConnectionError connectionError;
	ctx.handle = connectToDatabase(*connectionParams, retryIfError, logConnectionError, connectionError);
	ctx.lastErrno = connectionError.code;
	ctx.inTransaction = false;
	ctx.connectionBroken = false;
	if (!ctx.handle) {
		setLastConnectionError(std::move(connectionError));
		return false;
	}
	setLastConnectionError({});
	ctx.lastErrno = 0;
	// In these charsets no multibyte sequence contains an ASCII byte, so a backslash escape
	// inserted byte by byte can never merge into a character: the server reads back exactly
	// the original bytes (escapeOffline). Under NO_BACKSLASH_ESCAPES backslashes are literal
	// (the client library doubles quotes instead), so offline escaping is refused there.
	{
		const char* charset = mysql_character_set_name(ctx.handle.get());
		const std::string_view name{charset ? charset : ""};
		const bool byteSafe = name == "utf8mb4" || name == "utf8mb3" || name == "utf8" || name == "latin1" ||
		                      name == "ascii" || name == "binary";
		const bool backslashEscapes = (ctx.handle->server_status & SERVER_STATUS_NO_BACKSLASH_ESCAPES) == 0;
		offlineEscapeSafe.store(byteSafe && backslashEscapes, std::memory_order_release);
	}
	// A new session: every session setting cached against the previous one is gone.
	static std::atomic<uint64_t> nextConnectionGeneration{0};
	ctx.generation = nextConnectionGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
	ctx.readCommittedAllowed.reset();

	static constexpr std::string_view maxPacketQuery = "SHOW VARIABLES LIKE 'max_allowed_packet'";
	if (mysql_real_query(ctx.handle.get(), maxPacketQuery.data(), maxPacketQuery.size()) == 0) {
		tfs::detail::MysqlResult_ptr res{mysql_store_result(ctx.handle.get())};
		if (res) {
			DBResult result{std::move(res)};
			if (result.hasNext()) {
				ctx.maxPacketSize = result.getNumber<uint64_t>("Value");
			}
		}
	}

	return true;
}

Database::ConnectionContext& Database::getContext() const
{
	thread_local ConnectionContext* tlsContext = nullptr;
	thread_local std::unique_ptr<ConnectionContext> failedContext;
	if (tlsContext) {
		return *tlsContext;
	}

	std::unique_ptr<ConnectionContext> context;
	if (failedContext) {
		// Reuse the failed context so its reconnect backoff survives between calls.
		if (!failedContext->handle) {
			const auto now = std::chrono::steady_clock::now();
			if (now < failedContext->nextReconnectAttempt ||
			    !establishConnection(*failedContext, false, !tlsSuppressConnectionErrorLogging)) {
				if (now >= failedContext->nextReconnectAttempt) {
					failedContext->nextReconnectAttempt = now + RECONNECT_BACKOFF;
				}
				return *failedContext;
			}
		}
		failedContext->nextReconnectAttempt = {};
		context = std::move(failedContext);
	} else {
		context = std::make_unique<ConnectionContext>();
		if (!establishConnection(*context, false, !tlsSuppressConnectionErrorLogging)) {
			context->nextReconnectAttempt = std::chrono::steady_clock::now() + RECONNECT_BACKOFF;
			failedContext = std::move(context);
			return *failedContext;
		}
	}
	ConnectionContext* contextPtr = context.get();

	size_t connectionNumber = 0;
	{
		std::scoped_lock lock{connectionsMutex};
		connections.push_back(std::move(context));
		connectionNumber = connections.size();
	}

	tlsContext = contextPtr;
	LOG_DATABASE(fmt::format(">> Database: opened MySQL connection #{}.", connectionNumber));
	return *tlsContext;
}

bool Database::reconnect(ConnectionContext& ctx) const
{
	LOG_WARN(">> Database: lost connection, attempting reconnect...");

	ctx.handle.reset();
	const bool success = establishConnection(ctx, true);
	if (success) {
		ctx.nextReconnectAttempt = {};
		LOG_DATABASE(">> Database: reconnected successfully.");
	} else {
		ctx.nextReconnectAttempt = std::chrono::steady_clock::now() + RECONNECT_BACKOFF;
	}
	return success;
}

bool Database::ensureConnected(ConnectionContext& ctx) const
{
	if (ctx.handle) {
		const auto now = std::chrono::steady_clock::now();
		// Detect a connection silently dropped by wait_timeout BEFORE sending DML on it.
		if (!ctx.inTransaction && now - ctx.lastUsed > std::chrono::seconds(30)) {
			if (mysql_ping(ctx.handle.get()) != 0) {
				LOG_WARN(">> Database: idle connection is dead, reconnecting before use.");
				ctx.handle.reset();
				if (establishConnection(ctx, false)) {
					ctx.nextReconnectAttempt = {};
				} else {
					ctx.nextReconnectAttempt = now + RECONNECT_BACKOFF;
					return false;
				}
			}
		}
		ctx.lastUsed = now;
		return true;
	}
	if (ctx.inTransaction) {
		// A fresh connection would run the rest of the transaction in autocommit mode.
		return false;
	}
	if (std::chrono::steady_clock::now() < ctx.nextReconnectAttempt) {
		return false;
	}
	// Single quick attempt (bounded by the connect timeout); backoff protects the calling thread.
	if (establishConnection(ctx, false)) {
		ctx.nextReconnectAttempt = {};
		LOG_DATABASE(">> Database: connection re-established.");
		return true;
	}
	ctx.nextReconnectAttempt = std::chrono::steady_clock::now() + RECONNECT_BACKOFF;
	return false;
}

void Database::shutdown()
{
    Database& db = getInstance();
	{
		std::scoped_lock lock{db.connectionsMutex};
		if (!db.connections.empty()) {
			LOG_DATABASE(fmt::format(">> Database: closing {} MySQL connection(s).", db.connections.size()));
		}
		db.connections.clear();
	}

	if (db.libraryInitialized) {
		getThreadCleanup().shutdown();
		mysql_library_end();
		db.libraryInitialized = false;
	}
}

uint64_t Database::connectionGeneration() const { return getContext().generation; }

bool Database::readCommittedAllowed()
{
	ConnectionContext& ctx = getContext();
	// binlog_format is per session (a new session takes the global default): the answer
	// belongs to this connection only and is dropped when it reconnects. The server never
	// changes binlog_format on a live session itself.
	if (ctx.readCommittedAllowed && ctx.generation != 0) {
		return *ctx.readCommittedAllowed;
	}
	// With the binary log in STATEMENT format, InnoDB refuses writes made at READ COMMITTED.
	auto result = storeQuery("SELECT @@GLOBAL.log_bin AS `log_bin`, @@SESSION.binlog_format AS `format`");
	if (!result) {
		return false; // undecided: keep the default isolation, probe again later
	}
	const bool allowed = result->getNumber<uint32_t>("log_bin") == 0 || result->getString("format") != "STATEMENT";
	// storeQuery may itself have reconnected: the answer is about the session it ran on,
	// which is the current one.
	ctx.readCommittedAllowed = allowed;
	if (!allowed) {
		LOG_WARN(">> Database: binlog_format=STATEMENT on this connection; its save transactions keep REPEATABLE READ (gap locks possible).");
	}
	return allowed;
}

bool Database::beginTransaction(bool readCommitted)
{
	ConnectionContext& ctx = getContext();
	if (ctx.inTransaction || tlsQueryCapture) {
		LOG_ERROR(">> Database: nested or captured transaction refused.");
		return false;
	}
	ctx.lastErrno = 0;
	ctx.lastIndeterminate = false;
	// The isolation decision, SET TRANSACTION and START TRANSACTION must run on one session.
	// Replace a dead idle connection first (the ping executeQuery would otherwise do inside
	// SET TRANSACTION), so the READ COMMITTED decision is made for the session that runs it.
	if (!ensureConnected(ctx)) {
		return false;
	}
	// readCommittedAllowed's own probe may reconnect: its answer is then about the new session.
	const bool useReadCommitted = readCommitted && readCommittedAllowed();
	const uint64_t session = ctx.generation;
	// Applies to the next transaction only; the session default is untouched.
	// Never replayed on a replacement session: that session would carry READ COMMITTED into
	// its next transaction, which may run on a STATEMENT binlog (error 1665).
	if (useReadCommitted && !executeSessionCommand("SET TRANSACTION ISOLATION LEVEL READ COMMITTED")) {
		return false;
	}
	if (ctx.generation != session) {
		// Reconnected after the decision: nothing started, the caller retries. If an idle
		// ping reconnected before a successful SET, the new session holds the pending READ
		// COMMITTED it was never checked for: close it so no later transaction inherits it.
		if (useReadCommitted && ctx.handle && ctx.lastErrno == 0) {
			resetBrokenConnection(ctx);
		}
		return false;
	}
	if (!executeQuery("START TRANSACTION")) {
		return false;
	}
	ctx.inTransaction = true;
	if (ctx.generation != session) {
		// Started on a session other than the one the isolation was decided and set for.
		// Nothing was written yet: end it and refuse.
		rollback();
		return false;
	}
	return true;
}

bool Database::rollback()
{
	ConnectionContext& ctx = getContext();
	if (ctx.connectionBroken) {
		// The connection died before COMMIT was sent: the server already rolled the transaction back.
		LOG_WARN(">> Database: transaction connection was lost; server-side rollback assumed, reconnecting on next use.");
		resetBrokenConnection(ctx);
		return true;
	}
	if (!ctx.handle) {
		ctx.inTransaction = false;
		LOG_ERROR(">> Database: not initialized.");
		return false;
	}

	const bool result = mysql_rollback(ctx.handle.get()) == 0;
	if (!result) {
		ctx.lastErrno = mysql_errno(ctx.handle.get());
		LOG_ERROR(fmt::format("[Error - mysql_rollback] Message: {}", mysql_error(ctx.handle.get())));
		// End any still-open transaction before this context can execute more
		// statements. No COMMIT was sent on this rollback path.
		resetBrokenConnection(ctx);
		return true;
	}
	ctx.inTransaction = false;
	return true;
}

bool Database::commit()
{
	ConnectionContext& ctx = getContext();
	ctx.lastIndeterminate = false;
	if (ctx.connectionBroken) {
		// COMMIT was never sent; the server rolled the transaction back.
		LOG_ERROR(">> Database: cannot commit, the transaction connection was lost (rolled back by the server).");
		resetBrokenConnection(ctx);
		return false;
	}
	if (!ctx.handle) {
		ctx.inTransaction = false;
		LOG_ERROR(">> Database: not initialized.");
		return false;
	}

	const bool result = mysql_commit(ctx.handle.get()) == 0;
	if (!result) {
		ctx.lastErrno = mysql_errno(ctx.handle.get());
		LOG_ERROR(fmt::format("[Error - mysql_commit] Message: {}", mysql_error(ctx.handle.get())));
		if (isLostConnectionError(ctx.lastErrno)) {
			// COMMIT may have been applied before the acknowledgement was lost.
			ctx.lastIndeterminate = true;
			resetBrokenConnection(ctx);
		} else {
			// A rejected COMMIT can leave the transaction open. Roll back
			// before returning the context to Lua or another statement.
			rollback();
		}
		return false;
	}
	ctx.inTransaction = false;
	return true;
}

void Database::resetBrokenConnection(ConnectionContext& ctx) const
{
	ctx.handle.reset();
	ctx.inTransaction = false;
	ctx.connectionBroken = false;
	ctx.nextReconnectAttempt = {};
}

bool Database::executeQuery(std::string_view query)
{
	if (tlsQueryCapture) {
		tlsQueryCapture->emplace_back(query);
		return true;
	}

	ConnectionContext& ctx = getContext();
	ctx.lastIndeterminate = false;
	if (ctx.inTransaction && ctx.connectionBroken) {
		// A raw-SQL COMMIT/ROLLBACK still has to end the broken transaction, or the
		// connection would refuse every later statement.
		if (const TransactionEnd end = transactionEndOf(query); end != TransactionEnd::None) {
			resetBrokenConnection(ctx);
			return end == TransactionEnd::Rollback; // the server already discarded the transaction
		}
		LOG_ERROR(">> Database: statement refused, the transaction connection was lost.");
		return false;
	}
	if (!ensureConnected(ctx)) {
		LOG_ERROR(">> Database: not initialized.");
		return false;
	}

#ifdef STATS_ENABLED
	auto time_point = std::chrono::steady_clock::now();
#endif

	ctx.lastIndeterminate = false;
	bool success = ::executeQuery(ctx.handle, query, false);

	if (!success) {
		const unsigned int mysqlError = mysql_errno(ctx.handle.get());
		ctx.lastErrno = mysqlError;
		if (ctx.inTransaction && isLostConnectionError(mysqlError)) {
			// The server rolls the open transaction back; refuse the rest of it and let
			// commit()/rollback() discard the dead handle.
			ctx.connectionBroken = true;
			LOG_ERROR(fmt::format(">> Database: connection lost (error {}) inside a transaction: {}", mysqlError,
			                      queryHeadForLog(query)));
			if (const TransactionEnd end = transactionEndOf(query); end != TransactionEnd::None) {
				// The statement that ends the transaction failed: discard the dead handle now.
				// A lost COMMIT acknowledgement does not prove a rollback.
				ctx.lastIndeterminate = end == TransactionEnd::Commit;
				resetBrokenConnection(ctx);
			}
		} else if (!ctx.inTransaction && isLostConnectionError(mysqlError)) {
			if (!isReadOnlyStatement(query)) {
				ctx.lastIndeterminate = true;
				// The statement may have been applied before the connection dropped; re-running
				// non-idempotent DML could apply it twice. Restore the connection, report failure.
				// Only the statement head is logged: values may hold secrets (e.g. cast passwords).
				LOG_ERROR(fmt::format(">> Database: connection lost (error {}) during a write; outcome is INDETERMINATE and the statement was NOT retried: {}",
				                      mysqlError, queryHeadForLog(query)));
				reconnect(ctx);
			} else if (tlsNoReplay) {
				// Session state: open a clean session, do not move the setting onto it.
				reconnect(ctx);
			} else if (reconnect(ctx)) {
				success = ::executeQuery(ctx.handle, query, false);
				if (!success) {
					ctx.lastErrno = mysql_errno(ctx.handle.get());
					logQueryError(ctx.handle, query);
				} else {
					ctx.lastErrno = 0;
				}
			}
		} else {
			logQueryError(ctx.handle, query);
		}
	} else {
		ctx.lastErrno = 0;
	}

	// executeQuery can be called with command that produces result (e.g. SELECT)
	// we have to store that result, even though we do not need it, otherwise handle will get blocked
	if (success) {
		auto mysql_res = mysql_store_result(ctx.handle.get());
		mysql_free_result(mysql_res);
	}

	// Track raw SQL transaction state to prevent reconnect during transactions
	if (success) {
		std::string_view q{query};
		auto isDelim = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';'; };
		while (!q.empty() && isDelim(q.front())) {
			q.remove_prefix(1);
		}

		auto wordEnd = std::string_view::npos;
		for (size_t i = 0; i < q.size(); ++i) {
			if (isDelim(q[i])) { wordEnd = i; break; }
		}
		std::string_view firstWord = (wordEnd == std::string_view::npos) ? q : q.substr(0, wordEnd);

		char upper[9];
		size_t len = std::min(firstWord.size(), sizeof(upper));
		for (size_t i = 0; i < len; ++i) {
			upper[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(firstWord[i])));
		}
		std::string_view cmd{upper, len};

		if (cmd == "START" || cmd == "BEGIN") {
			ctx.inTransaction = true;
		} else if (cmd == "COMMIT") {
			ctx.inTransaction = false;
		} else if (cmd == "ROLLBACK") {
			// ROLLBACK TO SAVEPOINT does not end the transaction
			auto afterFirst = q.substr(firstWord.size());
			while (!afterFirst.empty() && isDelim(afterFirst.front())) {
				afterFirst.remove_prefix(1);
			}
			auto secondEnd = std::string_view::npos;
			for (size_t i = 0; i < afterFirst.size(); ++i) {
				if (isDelim(afterFirst[i])) { secondEnd = i; break; }
			}
			std::string_view secondWord = (secondEnd == std::string_view::npos) ? afterFirst : afterFirst.substr(0, secondEnd);
			char upper2[3];
			size_t len2 = std::min(secondWord.size(), sizeof(upper2));
			for (size_t i = 0; i < len2; ++i) {
				upper2[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(secondWord[i])));
			}
			if (len2 < 2 || std::string_view{upper2, len2} != "TO") {
				ctx.inTransaction = false;
			}
		}
	}

#ifdef STATS_ENABLED
	recordSqlStats(query, time_point);
#endif

	return success;
}

DBResult_ptr Database::storeQuery(std::string_view query)
{
	ConnectionContext& ctx = getContext();
	if (ctx.connectionBroken || !ensureConnected(ctx)) {
		ctx.lastErrno = CR_SERVER_GONE_ERROR;
		LOG_ERROR(">> Database: read refused without a live connection.");
		return nullptr;
	}

#ifdef STATS_ENABLED
	auto time_point = std::chrono::steady_clock::now();
#endif

	tfs::detail::MysqlResult_ptr res;

	if (!::executeQuery(ctx.handle, query, false)) {
		const unsigned int mysqlError = mysql_errno(ctx.handle.get());
		ctx.lastErrno = mysqlError;
		if (ctx.inTransaction && isLostConnectionError(mysqlError)) {
			ctx.connectionBroken = true;
			LOG_ERROR(fmt::format(">> Database: connection lost (error {}) inside a transaction: {}", mysqlError,
			                      queryHeadForLog(query)));
			return nullptr;
		}
		if (ctx.inTransaction || !isLostConnectionError(mysqlError)) {
			logQueryError(ctx.handle, query);
			return nullptr;
		}
		// Lost connection: reconnect once and retry.
		LOG_WARN(fmt::format(">> Database: lost connection during storeQuery (error {}), attempting reconnect...", mysqlError));
		if (!reconnect(ctx)) {
			return nullptr;
		}
		if (!::executeQuery(ctx.handle, query, false)) {
			ctx.lastErrno = mysql_errno(ctx.handle.get());
			logQueryError(ctx.handle, query);
			return nullptr;
		}
		ctx.lastErrno = 0;
	} else {
		ctx.lastErrno = 0;
	}

	// we should call that every time as someone would call executeQuery('SELECT...')
	// as it is described in MySQL manual: "it doesn't hurt" :P
	res.reset(mysql_store_result(ctx.handle.get()));

	if (!res) {
		ctx.lastErrno = mysql_errno(ctx.handle.get());
		logQueryError(ctx.handle, query, "mysql_store_result");
		return nullptr;
	}

#ifdef STATS_ENABLED
	recordSqlStats(query, time_point);
#endif

	// retrieving results of query
	DBResult_ptr result = std::make_shared<DBResult>(std::move(res));
	if (!result->hasNext()) {
		return nullptr;
	}
	return result;
}

uint64_t Database::getLastInsertId() const
{
	ConnectionContext& ctx = getContext();
	if (!ctx.handle) {
		LOG_ERROR(">> Database: connection not established, cannot get last insert id.");
		return 0;
	}
	return mysql_insert_id(ctx.handle.get());
}

uint64_t Database::getMaxPacketSize() const
{
	return getContext().maxPacketSize;
}

bool Database::isInTransaction() const
{
	return getContext().inTransaction;
}

uint64_t Database::getAffectedRows() const
{
	ConnectionContext& ctx = getContext();
	if (!ctx.handle) {
		return 0;
	}
	const auto rows = mysql_affected_rows(ctx.handle.get());
	if (rows == static_cast<std::remove_const_t<decltype(rows)>>(-1) || ctx.lastErrno != 0) {
		return 0;
	}
	return static_cast<uint64_t>(rows);
}

bool Database::lastQueryWasLockBusy() const { return isLockBusyError(getContext().lastErrno); }
bool Database::lastQueryLostConnection() const { return isLostConnectionError(getContext().lastErrno); }

bool Database::executeSessionCommand(std::string_view query)
{
	const bool previous = std::exchange(tlsNoReplay, true);
	const bool success = executeQuery(query);
	tlsNoReplay = previous;
	return success;
}

void Database::discardSession()
{
	ConnectionContext& ctx = getContext();
	if (ctx.inTransaction || !ctx.handle) {
		return;
	}
	LOG_WARN(">> Database: discarding a session left in an unknown state.");
	resetBrokenConnection(ctx); // the next statement reconnects: a new generation, server defaults
}

Database::QuietLockBusyScope::QuietLockBusyScope() : previous(tlsQuietLockBusy) { tlsQuietLockBusy = true; }

Database::QuietLockBusyScope::~QuietLockBusyScope() { tlsQuietLockBusy = previous; }

bool Database::lastQueryWasDeadlock() const
{
	const unsigned int error = getContext().lastErrno;
	return error == ER_LOCK_DEADLOCK || error == ER_LOCK_WAIT_TIMEOUT;
}

void Database::beginQueryCapture(std::vector<std::string>* buffer)
{
	assert(tlsQueryCapture == nullptr && "nested query capture is not supported");
	tlsQueryCapture = buffer;
}

void Database::endQueryCapture()
{
	assert(tlsQueryCapture != nullptr && "endQueryCapture without matching begin");
	tlsQueryCapture = nullptr;
}

std::string Database::escapeString(std::string_view s) const { return escapeBlob(s.data(), s.length()); }

std::string Database::escapeOffline(std::string_view s)
{
	std::string escaped;
	escaped.reserve(s.size() * 2 + 2);
	escaped.push_back('\'');
	for (const char c : s) {
		switch (c) {
			case '\0': escaped += "\\0"; break;
			case '\n': escaped += "\\n"; break;
			case '\r': escaped += "\\r"; break;
			case '\\': escaped += "\\\\"; break;
			case '\'': escaped += "\\'"; break;
			case '"': escaped += "\\\""; break;
			case '\032': escaped += "\\Z"; break;
			default: escaped.push_back(c); break;
		}
	}
	escaped.push_back('\'');
	return escaped;
}

bool Database::takeEscapeFailure() noexcept { return std::exchange(tlsEscapeFailed, false); }

std::string Database::escapeBlob(const char* s, uint32_t length) const
{
	ConnectionContext& ctx = getContext();
	if (!ctx.handle) {
		if (offlineEscapeSafe.load(std::memory_order_acquire)) {
			return escapeOffline(std::string_view{s, length});
		}
		tlsEscapeFailed = true;
		LOG_ERROR(">> Database: connection not established, cannot escape blob.");
		return "''";
	}

	// the worst case is 2n + 1
	size_t maxLength = (length * 2) + 1;

	std::string escaped;
	escaped.reserve(maxLength + 2);
	escaped.push_back('\'');

	if (length != 0) {
		std::vector<char> output(maxLength);
		const unsigned long escapedLength = mysql_real_escape_string(ctx.handle.get(), output.data(), s, length);
		escaped.append(output.data(), escapedLength);
	}

	escaped.push_back('\'');
	return escaped;
}

DBResult::DBResult(tfs::detail::MysqlResult_ptr&& res) : handle{std::move(res)}
{
	size_t i = 0;

	MYSQL_FIELD* field = mysql_fetch_field(handle.get());
	while (field) {
		listNames[field->name] = i++;
		field = mysql_fetch_field(handle.get());
	}

	row = mysql_fetch_row(handle.get());
}

std::string_view DBResult::getString(std::string_view column) const
{
	auto it = listNames.find(column);
	if (it == listNames.end()) {
		LOG_ERROR(fmt::format("[Error - DBResult::getString] Column '{}' does not exist in result set.", column));
		return {};
	}

	if (!row[it->second]) {
		return {};
	}

	auto size = mysql_fetch_lengths(handle.get())[it->second];
	return {row[it->second], size};
}

std::string_view DBResult::getStream(std::string_view column, unsigned long& size) const
{
	auto it = listNames.find(column);
	if (it == listNames.end()) {
		LOG_ERROR(fmt::format("[Error - DBResult::getStream] Column '{}' doesn't exist in the result set", column));
		size = 0;
		return {};
	}

	if (row[it->second] == nullptr) {
		size = 0;
		return {};
	}

	size = mysql_fetch_lengths(handle.get())[it->second];
	return row[it->second];
}

bool DBResult::hasNext() const { return row != nullptr; }

bool DBResult::next()
{
	row = mysql_fetch_row(handle.get());
	return row != nullptr;
}

DBInsert::DBInsert(std::string_view query) : query{query} { this->length = this->query.length(); }

bool DBInsert::addRow(std::string_view row)
{
	// adds new row to buffer
	const size_t rowLength = row.length();
	const uint64_t maxPacketSize = Database::getInstance().getMaxPacketSize();
	uint64_t maxQueryLength = maxPacketSize > DB_INSERT_PACKET_SAFETY_MARGIN
	                              ? maxPacketSize - DB_INSERT_PACKET_SAFETY_MARGIN
	                              : maxPacketSize;
	if (tlsQueryCapture) {
		// Captured queries are re-escaped into a WAL row, which can nearly double their size.
		maxQueryLength /= 2;
	}

	const bool hasRows = !values.empty();
	const size_t projectedRowLength = rowLength + (hasRows ? 3 : 2);
	if (hasRows &&
	    projectedInsertQueryLength(length, projectedRowLength, upsertClause.length()) > maxQueryLength &&
	    !execute()) {
		return false;
	}

	const bool firstRow = values.empty();
	if (values.empty()) {
		values.reserve(rowLength + 2);
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	} else {
		values.reserve(values.length() + rowLength + 3);
		values.push_back(',');
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	}
	length += rowLength + (firstRow ? 2 : 3);
	return true;
}

bool DBInsert::appendRowForBatch(std::string_view row)
{
	const size_t rowLength = row.length();
	const uint64_t maxPacketSize = Database::getInstance().getMaxPacketSize();
	uint64_t maxQueryLength = maxPacketSize > DB_INSERT_PACKET_SAFETY_MARGIN
	                              ? maxPacketSize - DB_INSERT_PACKET_SAFETY_MARGIN
	                              : maxPacketSize;
	if (tlsQueryCapture) {
		// Captured queries are re-escaped into a WAL row, which can nearly double their size.
		maxQueryLength /= 2;
	}

	const bool hasRows = !values.empty();
	const size_t projectedRowLength = rowLength + (hasRows ? 3 : 2);
	if (projectedInsertQueryLength(length, projectedRowLength, upsertClause.length()) > maxQueryLength) {
		return false;
	}

	const bool firstRow = values.empty();
	if (firstRow) {
		values.reserve(rowLength + 2);
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	} else {
		values.reserve(values.length() + rowLength + 3);
		values.push_back(',');
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	}
	length += rowLength + (firstRow ? 2 : 3);
	return true;
}

bool DBInsert::addRow(std::ostringstream& row)
{
	bool ret = addRow(row.str());
	row.str(std::string());
	return ret;
}

std::string DBInsert::buildQuery() const
{
	if (values.empty()) {
		return {};
	}
	return query + " " + values + upsertClause;
}

bool DBInsert::execute()
{
	if (values.empty()) {
		return true;
	}

	std::string fullQuery = buildQuery();
	bool res = Database::getInstance().executeQuery(fullQuery);
	values.clear();
	length = query.length();
	return res;
}

void DBInsert::upsert(const std::vector<std::string>& columns)
{
	if (columns.empty()) {
		return;
	}

	for (const auto& column : columns) {
		if (!isValidSqlIdentifier(column)) {
			LOG_ERROR(fmt::format("[DBInsert::upsert] Invalid SQL column identifier: {}", column));
			upsertClause.clear();
			return;
		}
	}

	upsertClause = " ON DUPLICATE KEY UPDATE ";
	for (size_t i = 0; i < columns.size(); ++i) {
		upsertClause += fmt::format("`{}` = VALUES(`{}`)", columns[i], columns[i]);
		if (i < columns.size() - 1) {
			upsertClause += ", ";
		}
	}
}

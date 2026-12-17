// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_DATABASE_H
#define FS_DATABASE_H

#include "pugicast.h"
#include <mysql/mysql.h>
#include "logger.h"
#include <fmt/format.h>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

class DBResult;
using DBResult_ptr = std::shared_ptr<DBResult>;

namespace tfs::detail {

struct MysqlDeleter
{
	void operator()(MYSQL* handle) const { mysql_close(handle); }
	void operator()(MYSQL_RES* handle) const { mysql_free_result(handle); }
};

using Mysql_ptr = std::unique_ptr<MYSQL, MysqlDeleter>;
using MysqlResult_ptr = std::unique_ptr<MYSQL_RES, MysqlDeleter>;

} // namespace tfs::detail

class Database
{
public:
	struct ConnectionError
	{
		enum class Kind : uint8_t {
			UNKNOWN_DATABASE,
			ACCESS_DENIED,
			CANNOT_CONNECT,
			TIMED_OUT,
			UNKNOWN_HOST,
			OTHER,
		};

		unsigned int code = 0;
		std::string message;
		Kind kind = Kind::OTHER;
	};

	/**
	 * Singleton implementation.
	 *
	 * @return database connection handler singleton
	 */
	static Database& getInstance()
	{
		static Database instance;
		return instance;
	}

	/**
	 * Connects to the database
	 *
	 * @return true on successful connection, false on error
	 */
	bool connect();
	ConnectionError getLastConnectionError() const;

	/**
	 * Executes command.
	 *
	 * Executes query which doesn't generates results (eg. INSERT, UPDATE, DELETE...).
	 *
	 * @param query command
	 * @return true on success, false on error
	 */
	bool executeQuery(std::string_view query);

	/**
	 * Queries database.
	 *
	 * Executes query which generates results (mostly SELECT).
	 *
	 * @return results object (nullptr on error)
	 */
	DBResult_ptr storeQuery(std::string_view query);

	/**
	 * Escapes string for query.
	 *
	 * Prepares string to fit SQL queries including quoting it.
	 *
	 * @param s string to be escaped
	 * @return quoted string
	 */
	std::string escapeString(std::string_view s) const;

	/**
	 * Escapes binary stream for query.
	 *
	 * Prepares binary stream to fit SQL queries.
	 *
	 * @param s binary stream
	 * @param length stream length
	 * @return quoted string
	 */
	std::string escapeBlob(const char* s, uint32_t length) const;
	// A quoted literal the server reads back as exactly these bytes, for a connection charset
	// where no multibyte character contains an ASCII byte (utf8mb4, utf8mb3, latin1, ascii,
	// binary) and backslash escapes on: \\, ', ", NUL, \n, \r and ^Z escaped. Not always the
	// same text as mysql_real_escape_string (which also escapes lead bytes of invalid UTF-8),
	// always the same stored value.
	// escapeBlob uses it while this thread has no connection, so a snapshot captured during
	// an outage keeps its values instead of turning them into ''.
	static std::string escapeOffline(std::string_view s);
	// True (and cleared) when escapeBlob on this thread could not escape a value since the
	// last call: no connection and a connection charset that is not known to be safe.
	static bool takeEscapeFailure() noexcept;

	/**
	 * Retrieve id of last inserted row
	 *
	 * @return id on success, 0 if last query did not result on any rows with auto_increment keys
	 */
	uint64_t getLastInsertId() const;

	/**
	 * Get database engine version
	 *
	 * @return the database engine version
	 */
	static const char* getClientVersion() { return mysql_get_client_info(); }

	uint64_t getMaxPacketSize() const;

	unsigned int getLastErrno() const { return getContext().lastErrno; }
	/** True if the last executeQuery on this thread lost the connection after sending a non-retried write. */
	bool lastFailureIndeterminate() const { return getContext().lastIndeterminate; }

	uint64_t getAffectedRows() const;

	[[nodiscard]] bool lastQueryWasDeadlock() const;
	// The last statement on this thread found a row locked: NOWAIT refused it or the lock wait timed out.
	[[nodiscard]] bool lastQueryWasLockBusy() const;
	// The last statement on this thread failed because the connection was lost (inside a
	// transaction the server rolls it back: nothing of that transaction was written).
	[[nodiscard]] bool lastQueryLostConnection() const;

	// Runs a session-state statement (SET ...) on the current session only. If the connection
	// drops, the replacement session is opened clean and the statement is NOT replayed on it:
	// false, with connectionGeneration() changed. executeQuery would replay it there, leaving
	// a setting meant for the old session on the new one.
	bool executeSessionCommand(std::string_view query);
	// Closes this thread's connection outside a transaction, so the next statement starts on
	// a fresh session with server defaults. For a session left in an unknown state.
	void discardSession();

	// While alive, lock-busy failures on this thread are not logged: the caller
	// expects them (FOR UPDATE NOWAIT probes) and handles them itself.
	class QuietLockBusyScope
	{
	public:
		QuietLockBusyScope();
		~QuietLockBusyScope();
		QuietLockBusyScope(const QuietLockBusyScope&) = delete;
		QuietLockBusyScope& operator=(const QuietLockBusyScope&) = delete;

	private:
		bool previous;
	};

	void beginQueryCapture(std::vector<std::string>* buffer);
	void endQueryCapture();

	/**
	 * Shutdown the database connection and cleanup MySQL library.
	 * Should be called before program termination.
	 */
	static void shutdown();

	// readCommitted: start this transaction in READ COMMITTED when the server allows it
	// (see readCommittedAllowed), so its locking reads and deletes take no gap locks.
	bool beginTransaction(bool readCommitted = false);
	bool rollback();
	bool commit();
	[[nodiscard]] bool isInTransaction() const;
	// READ COMMITTED transactions are only safe for writes when the binary log is off or
	// not in STATEMENT format (MySQL refuses those writes otherwise). binlog_format is a
	// session setting: probed once per connection of the calling thread, again after a reconnect.
	[[nodiscard]] bool readCommittedAllowed();
	// Identifies the calling thread's current connection: changes whenever that thread
	// connects or reconnects (unique across threads), so session settings cached against
	// it can be detected as lost. 0 before the first connection.
	[[nodiscard]] uint64_t connectionGeneration() const;

	struct ConnectionParams
	{
		std::string host;
		std::string user;
		std::string password;
		std::string database;
		std::string socket;
		int port = 0;
	};

private:
	struct ConnectionContext
	{
		ConnectionContext() = default;
		ConnectionContext(const ConnectionContext&) = delete;
		ConnectionContext& operator=(const ConnectionContext&) = delete;
		ConnectionContext(ConnectionContext&&) = delete;
		ConnectionContext& operator=(ConnectionContext&&) = delete;
		~ConnectionContext() = default;

		tfs::detail::Mysql_ptr handle = nullptr;
		uint64_t maxPacketSize = 1048576;
		unsigned int lastErrno = 0;
		bool inTransaction = false;
		// True when the last executeQuery lost the connection after sending a non-retried write.
		bool lastIndeterminate = false;
		// The connection died inside an open transaction: the server rolls it back, so every
		// further statement of that transaction is refused until commit()/rollback() discards it.
		bool connectionBroken = false;
		std::chrono::steady_clock::time_point lastUsed{};
		// See connectionGeneration(); bumped by every successful establishConnection.
		uint64_t generation = 0;
		// readCommittedAllowed() for this connection; reset on reconnect.
		std::optional<bool> readCommittedAllowed;
		// Circuit breaker: no new connection attempt before this instant after a failure.
		std::chrono::steady_clock::time_point nextReconnectAttempt{};
	};

	ConnectionContext& getContext() const;
	// Drops a handle whose connection died so the next statement reconnects immediately
	// instead of failing (and being reported as indeterminate) on the dead socket.
	void resetBrokenConnection(ConnectionContext& ctx) const;
	bool establishConnection(ConnectionContext& ctx, bool retryIfError, bool logConnectionError = true) const;
	void setLastConnectionError(ConnectionError error) const;
	/**
	 * Reconnects the calling thread's database context using saved credentials.
	 * Replaces that thread's handle on success.
	 * @return true on successful reconnect, false on error.
	 */
	bool reconnect(ConnectionContext& ctx) const;
	/** Returns true if ctx has a live handle, re-establishing it (rate limited) when it is null. */
	bool ensureConnected(ConnectionContext& ctx) const;

	mutable std::optional<ConnectionParams> connectionParams;
	mutable std::mutex connectionsMutex;
	// Grows once per thread that ever touches the database and is never pruned, so
	// it reads like a leak. It is bounded because the set of such threads is fixed
	// for the process lifetime: the pool is started once (otserv.cpp:444, and
	// ThreadPool::start() refuses to run twice), the asio io threads and the
	// database task thread are created once at boot, and nothing spawns transient
	// threads that query.
	//
	// If that ever changes — a thread created per request, or a pool that can
	// restart — each such thread would strand a live MySQL connection here, and
	// this needs a thread_local guard that removes its entry on exit.
	mutable std::vector<std::unique_ptr<ConnectionContext>> connections;
	mutable std::mutex connectionErrorMutex;
	mutable ConnectionError lastConnectionError;
	bool libraryInitialized = false;

	friend class DBTransaction;
};

class QueryCaptureScope
{
public:
	explicit QueryCaptureScope(std::vector<std::string>& buffer)
	{
		Database::getInstance().beginQueryCapture(&buffer);
	}

	~QueryCaptureScope()
	{
		Database::getInstance().endQueryCapture();
	}

	QueryCaptureScope(const QueryCaptureScope&) = delete;
	QueryCaptureScope& operator=(const QueryCaptureScope&) = delete;
};

class DBResult
{
public:
	explicit DBResult(tfs::detail::MysqlResult_ptr&& res);

	// non-copyable
	DBResult(const DBResult&) = delete;
	DBResult& operator=(const DBResult&) = delete;

	template <typename T>
	// string_view, matching getString/getStream below. Taking const std::string&
	// forced every call site — all of which pass literals — to materialise a
	// temporary std::string just to probe a map that is already keyed by
	// string_view. Loading one player reads dozens of columns.
	T getNumber(std::string_view s) const
	{
		auto it = listNames.find(s);
		if (it == listNames.end()) {
			LOG_ERROR(fmt::format("[Error - DBResult::getNumber] Column '{}' doesn't exist in the result set", s));
			return {};
		}

		if (row[it->second] == nullptr) {
			return {};
		}

		return pugi::cast<T>(row[it->second]);
	}

	// LIFETIME: the returned view points into the MYSQL_RES row buffer owned by
	// this DBResult. It is invalidated by the next call to next(), and freed when
	// the DBResult is destroyed. Consume it before either happens, or copy it into
	// a std::string. Do not store the view in a member or return it upwards.
	//
	// Returning a view rather than a std::string avoids an allocation per column
	// read, which is why the contract is stated here instead of removed.
	std::string_view getString(std::string_view column) const;
	std::string_view getStream(std::string_view column, unsigned long& size) const;

	bool hasNext() const;
	bool next();

private:
	tfs::detail::MysqlResult_ptr handle;
	MYSQL_ROW row;

	std::map<std::string_view, size_t> listNames;

	friend class Database;
};

/**
 * INSERT statement.
 */
class DBInsert
{
public:
	explicit DBInsert(std::string_view query);
	bool addRow(std::string_view row);
	bool addRow(std::ostringstream& row);
	// Like addRow but never executes a partial INSERT; returns false if the batch would exceed max packet size.
	bool appendRowForBatch(std::string_view row);
	bool execute();
	[[nodiscard]] std::string buildQuery() const;

	void upsert(const std::vector<std::string>& columns);

private:
	std::string query;
	std::string values;
	std::string upsertClause;
	size_t length;
};

class DBTransaction
{
public:
	constexpr DBTransaction() = default;

	~DBTransaction()
	{
		if (state == STATE_START) {
			Database::getInstance().rollback();
		}
	}

	// non-copyable
	DBTransaction(const DBTransaction&) = delete;
	DBTransaction& operator=(const DBTransaction&) = delete;

	bool begin(bool readCommitted = false)
	{
		if (!Database::getInstance().beginTransaction(readCommitted)) {
			state = STATE_NO_START;
			return false;
		}
		state = STATE_START;
		return true;
	}

	bool commit()
	{
		if (state != STATE_START) {
			return false;
		}

		if (!Database::getInstance().commit()) {
			state = STATE_NO_START; // Database::commit closes or rolls back the original context.
			return false;
		}

		state = STATE_COMMIT;
		return true;
	}

	bool rollback()
	{
		if (state != STATE_START) {
			return false;
		}

		state = STATE_NO_START;
		return Database::getInstance().rollback();
	}

	static constexpr uint8_t TRANSACTION_MAX_ATTEMPTS = 3;

	// DBTransaction may run callback up to TRANSACTION_MAX_ATTEMPTS when
	// Database::lastQueryWasDeadlock() reports a deadlock or lock timeout.
	// The callback must be side-effect free or idempotent: only re-applicable DB
	// statements, no external I/O, and no non-DB state mutations.
	template <typename Func>
	static bool executeWithinTransactionRollbackOnFailure(const Func& callback)
	{
		for (uint8_t attempt = 1; attempt <= TRANSACTION_MAX_ATTEMPTS; ++attempt) {
			DBTransaction transaction;
			if (!transaction.begin()) {
				LOG_ERROR("[DBTransaction] Failed to begin transaction.");
				return false;
			}

			try {
				if (!callback()) {
					transaction.rollback();
					if (Database::getInstance().lastQueryWasDeadlock() && attempt < TRANSACTION_MAX_ATTEMPTS) {
						LOG_WARN(fmt::format("[DBTransaction] Transaction deadlock/lock timeout, retrying ({}/{})",
						                     attempt, TRANSACTION_MAX_ATTEMPTS));
						continue;
					}
					return false;
				}

				if (transaction.commit()) {
					return true;
				}

				if (Database::getInstance().lastQueryWasDeadlock() && attempt < TRANSACTION_MAX_ATTEMPTS) {
					LOG_WARN(fmt::format("[DBTransaction] Transaction commit deadlock/lock timeout, retrying ({}/{})",
					                     attempt, TRANSACTION_MAX_ATTEMPTS));
					continue;
				}
				return false;
			} catch (const std::exception& e) {
				transaction.rollback();
				LOG_ERROR(fmt::format("[DBTransaction] Exception during transaction: {}", e.what()));
				return false;
			}
		}

		return false;
	}

private:
	enum TransactionStates_t
	{
		STATE_NO_START,
		STATE_START,
		STATE_COMMIT,
	};

	TransactionStates_t state = STATE_NO_START;
};

#endif

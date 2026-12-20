// Copyright 2026 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "world.h"

#include "configmanager.h"
#include "database.h"
#include "logger.h"
#include "tools.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fmt/format.h>
#include <fstream>
#include <random>

#ifdef _WIN32
#include <process.h>
#include <winsock2.h>
#include <windows.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib") // RegOpenKeyExA (machine id)
#endif
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace {

std::string worldClaimKey(uint16_t worldId) { return fmt::format("world_lock_{:d}", worldId); }

std::string localHostName()
{
	char name[256] = {};
	if (gethostname(name, sizeof(name) - 1) != 0) {
		return "unknown";
	}
	return name;
}

int64_t localProcessId()
{
#ifdef _WIN32
	return _getpid();
#else
	return static_cast<int64_t>(getpid());
#endif
}

// Identifies this boot of the host, so a claim written before a reboot is known to be
// dead. Linux only; empty elsewhere (no reboot detection).
std::string localBootId()
{
#ifdef __linux__
	std::ifstream file("/proc/sys/kernel/random/boot_id");
	std::string id;
	std::getline(file, id);
	return id;
#else
	return {};
#endif
}

// Identifies the machine across reboots: a hostname alone does not (two hosts or
// containers may share one). Empty when unknown, and then no claim is taken over.
std::string localMachineId()
{
#ifdef _WIN32
	HKEY key = nullptr;
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY, &key) !=
	    ERROR_SUCCESS) {
		return {};
	}
	char guid[64] = {};
	DWORD size = sizeof(guid) - 1;
	DWORD type = 0;
	const LONG status =
	    RegQueryValueExA(key, "MachineGuid", nullptr, &type, reinterpret_cast<LPBYTE>(guid), &size);
	RegCloseKey(key);
	if (status != ERROR_SUCCESS || type != REG_SZ) {
		return {};
	}
	return std::string(guid, strnlen(guid, sizeof(guid)));
#else
	for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
		std::ifstream file(path);
		std::string id;
		if (std::getline(file, id) && !id.empty()) {
			return id;
		}
	}
	return {};
#endif
}

// Identifies the pid namespace: a pid means the same process only inside one (two
// containers on one kernel both run a pid 1). Empty when unknown.
std::string localPidNamespace()
{
#ifdef _WIN32
	return "win";
#elif defined(__linux__)
	char link[64] = {};
	const ssize_t length = readlink("/proc/self/ns/pid", link, sizeof(link) - 1);
	return length > 0 ? std::string(link, static_cast<size_t>(length)) : std::string{};
#else
	return {};
#endif
}

// Tells this process's claim from any other, also from one of a process with the same
// host name and pid.
std::string newClaimNonce()
{
	std::random_device device;
	std::mt19937_64 generator(
	    (static_cast<uint64_t>(device()) << 32) ^ device() ^
	    static_cast<uint64_t>(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
	return fmt::format("{:016x}", generator());
}

// Whether no process with this id exists on this host. Only a proven absence counts:
// a process that exists, whatever its name or state (even stalled), and a check that
// fails for another reason (permissions) keep the claim.
bool localProcessGone(int64_t pid)
{
	if (pid <= 0) {
		return false;
	}
#ifdef _WIN32
	HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
	if (!process) {
		return GetLastError() == ERROR_INVALID_PARAMETER; // no process with this id
	}
	const bool exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
	CloseHandle(process);
	return exited;
#else
	return kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH;
#endif
}

// A lock value: host|pid|heartbeat|boot id|machine id|pid namespace|nonce.
struct ClaimValue
{
	std::string host;
	int64_t pid = 0;
	int64_t heartbeat = 0;
	std::string bootId;
	std::string machineId;
	std::string pidNamespace;
	std::string nonce;
	size_t fields = 0;
};

ClaimValue parseClaim(std::string_view value)
{
	ClaimValue claim;
	const auto parts = explodeString(value, "|");
	claim.fields = parts.size();
	auto part = [&](size_t i) { return i < parts.size() ? std::string{parts[i]} : std::string{}; };
	claim.host = part(0);
	claim.pid = std::strtoll(part(1).c_str(), nullptr, 10);
	claim.heartbeat = std::strtoll(part(2).c_str(), nullptr, 10);
	claim.bootId = part(3);
	claim.machineId = part(4);
	claim.pidNamespace = part(5);
	claim.nonce = part(6);
	return claim;
}

} // namespace

std::string GameWorlds::claimValue(int64_t heartbeat) const
{
	return fmt::format("{}|{:d}|{:d}|{}|{}|{}|{}", claimHost, claimPid, heartbeat, localBootId(), claimMachineId,
	                   claimPidNamespace, claimNonce);
}

bool GameWorlds::isOwnClaim(std::string_view value) const
{
	if (claimNonce.empty()) {
		return false;
	}
	const ClaimValue claim = parseClaim(value);
	return claim.fields >= 7 && claim.nonce == claimNonce && claim.host == claimHost && claim.pid == claimPid;
}

bool GameWorlds::claimCurrentWorld(std::string& error)
{
	Database& db = Database::getInstance();
	const std::string key = worldClaimKey(currentWorldId);
	claimHost = localHostName();
	claimPid = localProcessId();
	claimMachineId = localMachineId();
	claimPidNamespace = localPidNamespace();
	claimNonce = newClaimNonce();
	const std::string bootId = localBootId();
	const auto now = static_cast<int64_t>(std::time(nullptr));
	const std::string value = claimValue(now);

	auto current = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
	if (!current && db.getLastErrno() != 0) {
		error = "could not read the world lock";
		claimNonce.clear();
		return false;
	}

	bool claimed = false;
	bool written = false; // the write ran (and was then ignored or not matched)
	if (!current) {
		claimed = (written = db.executeQuery(fmt::format("INSERT IGNORE INTO `server_config` (`config`, `value`) VALUES ({:s}, {:s})",
		                                      db.escapeString(key), db.escapeString(value)))) &&
		          db.getAffectedRows() == 1;
	} else {
		const std::string previous{current->getString("value")};
		const ClaimValue prev = parseClaim(previous);

		// Only a claim whose process is proven gone is taken over: that process can no
		// longer write anything, so no save of it can race this one. Anything that
		// cannot be proven keeps the claim:
		// - a missed heartbeat proves nothing (the process may be stalled, and would
		//   resume writing);
		// - a host name proves nothing (two hosts or containers may share one): the
		//   claim must come from this machine (machine id) and, for its pid to mean
		//   anything, from this pid namespace and this boot;
		// - a claim of another machine, one without these fields or a malformed one
		//   cannot be checked from here: the operator removes it once its process is
		//   known to be gone.
		bool gone = false;
		const bool sameMachine = prev.fields >= 7 && prev.host == claimHost && !claimMachineId.empty() &&
		                         prev.machineId == claimMachineId;
		if (!gone && sameMachine) {
			const bool rebooted = !bootId.empty() && !prev.bootId.empty() && prev.bootId != bootId;
			const bool samePidSpace = !claimPidNamespace.empty() && prev.pidNamespace == claimPidNamespace &&
			                          prev.bootId == bootId;
			gone = rebooted || (samePidSpace && localProcessGone(prev.pid));
		}
		if (!gone) {
			error = fmt::format(
			    "world {0:d} is already running (host {1}, pid {2:d}, last heartbeat {3:d}s ago). Stop that process. "
			    "If it is gone for good, remove its lock: DELETE FROM server_config WHERE config = 'world_lock_{0:d}'",
			    currentWorldId, prev.host, prev.pid, now - prev.heartbeat);
			claimNonce.clear();
			return false;
		}
		// Compare-and-swap: two processes starting together cannot both take it over.
		claimed = (written = db.executeQuery(fmt::format(
		               "UPDATE `server_config` SET `value` = {:s} WHERE `config` = {:s} AND `value` = {:s}",
		               db.escapeString(value), db.escapeString(key), db.escapeString(previous)))) &&
		          db.getAffectedRows() == 1;
	}

	const bool indeterminate = !written && db.lastFailureIndeterminate();
	if (!claimed && indeterminate) {
		// The write may have been applied before the connection dropped: the row tells.
		if (auto check = db.storeQuery(
		        fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)))) {
			claimed = std::string{check->getString("value")} == value;
		}
	}
	if (!claimed && !written) {
		error = indeterminate
		            ? fmt::format("could not confirm the lock of world {:d}: the database connection was lost", currentWorldId)
		            : fmt::format("could not write the lock of world {:d}: database error {:d}", currentWorldId,
		                          db.getLastErrno());
		claimNonce.clear();
		return false;
	}
	if (!claimed) {
		error = fmt::format("another process claimed world {:d} at the same time", currentWorldId);
		claimNonce.clear();
		return false;
	}
	return true;
}

GameWorlds::ClaimState GameWorlds::refreshCurrentWorldClaim()
{
	if (claimNonce.empty()) {
		return ClaimState::Held;
	}
	Database& db = Database::getInstance();
	const std::string key = worldClaimKey(currentWorldId);
	const std::string value = claimValue(static_cast<int64_t>(std::time(nullptr)));

	auto current = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
	if (!current) {
		if (db.getLastErrno() != 0) {
			return ClaimState::Unknown; // database trouble: the next refresh retries
		}
		// Deleted by hand while this process runs: it still owns the world.
		if (!db.executeQuery(fmt::format("INSERT IGNORE INTO `server_config` (`config`, `value`) VALUES ({:s}, {:s})",
		                                 db.escapeString(key), db.escapeString(value)))) {
			return ClaimState::Unknown;
		}
		if (db.getAffectedRows() == 1) {
			return ClaimState::Held;
		}
		// Ignored: another process created the row in between. Find out now, so this
		// process stops writing the world at once instead of at the next refresh.
		auto holder = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
		if (!holder) {
			return ClaimState::Unknown;
		}
		const std::string other{holder->getString("value")};
		if (isOwnClaim(other)) {
			return ClaimState::Held;
		}
		LOG_ERROR("[World] Another process took the lock of world {} ({}).", currentWorldId, other);
		return ClaimState::Lost;
	}

	// The claim is matched by its exact value (nonce included), never by a pattern:
	// another process with the same host name and pid has another nonce.
	const std::string holder{current->getString("value")};
	if (!isOwnClaim(holder)) {
		LOG_ERROR("[World] Another process took the lock of world {} ({}).", currentWorldId, holder);
		return ClaimState::Lost;
	}
	if (holder == value) {
		return ClaimState::Held; // refreshed within the same second
	}
	if (!db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = {:s} WHERE `config` = {:s} AND `value` = {:s}",
	                                 db.escapeString(value), db.escapeString(key), db.escapeString(holder)))) {
		return ClaimState::Unknown;
	}
	// Not updated: the row changed between the read and the write; the next refresh
	// reads it again and tells whether it is still this process's.
	return db.getAffectedRows() == 1 ? ClaimState::Held : ClaimState::Unknown;
}

void GameWorlds::releaseCurrentWorldClaim()
{
	if (claimNonce.empty()) {
		return;
	}
	// The identity is kept until the row is known to be gone or another process's, so a
	// later call (the final cleanup) retries after a database failure.
	Database& db = Database::getInstance();
	const std::string key = worldClaimKey(currentWorldId);
	auto current = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
	if (!current) {
		if (db.getLastErrno() == 0) {
			claimNonce.clear(); // no row: nothing left to release
		}
		return;
	}
	const std::string holder{current->getString("value")};
	if (!isOwnClaim(holder)) {
		claimNonce.clear(); // another process's lock: leave it alone
		return;
	}
	if (db.executeQuery(fmt::format("DELETE FROM `server_config` WHERE `config` = {:s} AND `value` = {:s}",
	                                db.escapeString(key), db.escapeString(holder)))) {
		claimNonce.clear();
	}
}

bool GameWorlds::ensureAccountManager(uint16_t worldId) const
{
	Database& db = Database::getInstance();
	const std::string where = "`account_id` = 1 AND `name` = 'Account Manager'";
	if (db.storeQuery(fmt::format("SELECT `id` FROM `players` WHERE {} AND `world_id` = {:d}", where, worldId))) {
		return true;
	}
	if (db.getLastErrno() != 0) {
		return false;
	}
	// Copy every column of world 1's row (outfit, position, town...) under a new id.
	const bool copied =
	    db.executeQuery("DROP TEMPORARY TABLE IF EXISTS `tmp_account_manager`") &&
	    db.executeQuery(fmt::format("CREATE TEMPORARY TABLE `tmp_account_manager` AS SELECT * FROM `players` WHERE {} "
	                                "AND `world_id` = 1 LIMIT 1",
	                                where)) &&
	    db.executeQuery("ALTER TABLE `tmp_account_manager` MODIFY `id` INT NULL") &&
	    db.executeQuery(fmt::format("UPDATE `tmp_account_manager` SET `id` = NULL, `world_id` = {:d}, `lastlogin` = 0, "
	                                "`lastlogout` = 0, `lastip` = 0",
	                                worldId)) &&
	    db.executeQuery("INSERT INTO `players` SELECT * FROM `tmp_account_manager`");
	db.executeQuery("DROP TEMPORARY TABLE IF EXISTS `tmp_account_manager`");
	if (!copied) {
		return false;
	}
	return db.storeQuery(fmt::format("SELECT `id` FROM `players` WHERE {} AND `world_id` = {:d}", where, worldId)) != nullptr;
}

WorldType_t GameWorlds::parseWorldType(std::string_view value)
{
	const auto type = asLowerCaseString(std::string(value));
	if (type == "no-pvp" || type == "nopvp" || type == "optional") {
		return WORLD_TYPE_NO_PVP;
	}
	if (type == "pvp-enforced" || type == "hardcore" || type == "retro-hardcore") {
		return WORLD_TYPE_PVP_ENFORCED;
	}
	if (type != "pvp" && type != "open" && type != "open-pvp" && type != "retro-pvp") {
		LOG_WARN("[World] Unknown world type '{}', falling back to PVP.", value);
	}
	return WORLD_TYPE_PVP;
}

const char* GameWorlds::getWorldTypeName(WorldType_t type)
{
	switch (type) {
		case WORLD_TYPE_NO_PVP:
			return "no-pvp";
		case WORLD_TYPE_PVP_ENFORCED:
			return "pvp-enforced";
		case WORLD_TYPE_PVP:
		default:
			return "pvp";
	}
}

bool GameWorlds::ensureDefaultWorld()
{
	Database& db = Database::getInstance();
	// Only world 1 is bootstrapped automatically. Any explicitly selected
	// additional world must already exist, avoiding accidental configuration
	// mistakes creating a second server with the wrong endpoint.
	constexpr uint16_t worldId = 1;

	const auto name = db.escapeString(ConfigManager::getString(ConfigManager::WORLD_NAME));
	const auto type = db.escapeString(
	    GameWorlds::getWorldTypeName(GameWorlds::parseWorldType(ConfigManager::getString(ConfigManager::WORLD_TYPE))));
	const auto motd = db.escapeString(ConfigManager::getString(ConfigManager::MOTD));
	const auto location = db.escapeString(ConfigManager::getString(ConfigManager::WORLD_LOCATION));
	const auto ip = db.escapeString(ConfigManager::getString(ConfigManager::WORLD_IP));
	const auto gamePort = ConfigManager::getInteger(ConfigManager::WORLD_GAME_PORT);
	const auto statusPort = ConfigManager::getInteger(ConfigManager::WORLD_STATUS_PORT);

	// The schema and the migration seed world 1 as a placeholder (`creation` = 0) so that
	// existing rows have a world to point at. Fill it from config.lua once; after that the
	// row belongs to the operator and config.lua no longer overrides it.
	if (!db.executeQuery(fmt::format(
	        "UPDATE `worlds` SET `name` = {:s}, `type` = {:s}, `motd` = {:s}, `location` = {:s}, `ip` = {:s}, "
	        "`port` = {:d}, `port_status` = {:d}, `creation` = UNIX_TIMESTAMP() WHERE `id` = {:d} AND `creation` = 0",
	        name, type, motd, location, ip, gamePort, statusPort, worldId))) {
		return false;
	}

	return db.executeQuery(fmt::format(
	    "INSERT IGNORE INTO `worlds` (`id`, `name`, `type`, `motd`, `location`, `ip`, `port`, `port_status`, `creation`) "
	    "VALUES ({:d}, {:s}, {:s}, {:s}, {:s}, {:s}, {:d}, {:d}, UNIX_TIMESTAMP())",
	    worldId, name, type, motd, location, ip, gamePort, statusPort));
}

bool GameWorlds::load()
{
	worlds.clear();

	DBResult_ptr result = Database::getInstance().storeQuery(
	    "SELECT `id`, `name`, `type`, `motd`, `location`, `ip`, `port`, `port_status`, `creation` FROM `worlds` ORDER BY `id` ASC");
	if (!result) {
		return false;
	}

	do {
		WorldInfo world;
		world.id = result->getNumber<uint16_t>("id");
		world.name = result->getString("name");
		world.type = parseWorldType(result->getString("type"));
		world.motd = result->getString("motd");
		world.locationName = result->getString("location");
		world.ip = result->getString("ip");
		world.gamePort = result->getNumber<uint16_t>("port");
		world.statusPort = result->getNumber<uint16_t>("port_status");
		world.creation = result->getNumber<uint32_t>("creation");
		worlds.emplace_back(std::move(world));
	} while (result->next());

	return true;
}

const WorldInfo* GameWorlds::getWorld(uint16_t id) const
{
	const auto it = std::find_if(worlds.begin(), worlds.end(), [id](const WorldInfo& world) {
		return world.id == id;
	});
	return it == worlds.end() ? nullptr : &*it;
}

const WorldInfo* GameWorlds::getCurrentWorld() const
{
	return getWorld(currentWorldId);
}

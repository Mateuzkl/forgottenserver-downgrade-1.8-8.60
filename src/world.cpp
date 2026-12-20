// Copyright 2026 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "world.h"

#include "configmanager.h"
#include "database.h"
#include "logger.h"
#include "tools.h"

#include <algorithm>
#include <ctime>
#include <fmt/format.h>
#include <fstream>

#ifdef _WIN32
#include <process.h>
#include <winsock2.h>
#include <windows.h>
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

} // namespace

bool GameWorlds::claimCurrentWorld(std::string& error)
{
	Database& db = Database::getInstance();
	const std::string key = worldClaimKey(currentWorldId);
	const std::string host = localHostName();
	const int64_t pid = localProcessId();
	const std::string owner = fmt::format("{}|{:d}", host, pid);
	const std::string bootId = localBootId();
	const auto now = static_cast<int64_t>(std::time(nullptr));
	// host|pid|heartbeat|boot id
	const std::string value = fmt::format("{}|{:d}|{}", owner, now, bootId);

	auto current = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
	if (!current && db.getLastErrno() != 0) {
		error = "could not read the world lock";
		return false;
	}

	bool claimed = false;
	if (!current) {
		claimed = db.executeQuery(fmt::format("INSERT IGNORE INTO `server_config` (`config`, `value`) VALUES ({:s}, {:s})",
		                                      db.escapeString(key), db.escapeString(value))) &&
		          db.getAffectedRows() == 1;
	} else {
		const std::string previous{current->getString("value")};
		const auto parts = explodeString(previous, "|");
		const std::string prevHost = parts.size() >= 3 ? std::string{parts[0]} : std::string{};
		const int64_t prevPid = parts.size() >= 3 ? std::strtoll(std::string{parts[1]}.c_str(), nullptr, 10) : 0;
		const int64_t prevTime = parts.size() >= 3 ? std::strtoll(std::string{parts[2]}.c_str(), nullptr, 10) : 0;
		const std::string prevBoot = parts.size() >= 4 ? std::string{parts[3]} : std::string{};

		// Only a claim whose process is proven gone is taken over: that process can no
		// longer write anything, so no save of it can race this one. A missed heartbeat
		// proves nothing (the process may be stalled, and would resume writing), and a
		// process on another host cannot be checked from here: the operator removes
		// that lock once the other host is known to be down.
		bool gone = parts.size() < 3; // not a lock this server wrote
		if (!gone && prevHost == host) {
			gone = prevPid == pid || (!bootId.empty() && !prevBoot.empty() && prevBoot != bootId) ||
			       localProcessGone(prevPid);
		}
		if (!gone) {
			error = fmt::format(
			    "world {0:d} is already running (host {1}, pid {2:d}, last heartbeat {3:d}s ago). Stop that process. "
			    "If it is gone for good (its host is down), remove its lock: DELETE FROM server_config WHERE "
			    "config = 'world_lock_{0:d}'",
			    currentWorldId, prevHost, prevPid, now - prevTime);
			return false;
		}
		// Compare-and-swap: two processes starting together cannot both take it over.
		claimed = db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = {:s} WHERE `config` = {:s} AND `value` = {:s}",
		                                      db.escapeString(value), db.escapeString(key), db.escapeString(previous))) &&
		          db.getAffectedRows() == 1;
	}

	if (!claimed) {
		error = fmt::format("another process claimed world {:d} at the same time", currentWorldId);
		return false;
	}
	claimOwner = owner;
	return true;
}

GameWorlds::ClaimState GameWorlds::refreshCurrentWorldClaim()
{
	if (claimOwner.empty()) {
		return ClaimState::Held;
	}
	Database& db = Database::getInstance();
	const std::string key = worldClaimKey(currentWorldId);
	const auto now = static_cast<int64_t>(std::time(nullptr));
	const std::string value = fmt::format("{}|{:d}|{}", claimOwner, now, localBootId());
	if (!db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = {:s} WHERE `config` = {:s} AND `value` LIKE {:s}",
	                                 db.escapeString(value), db.escapeString(key), db.escapeString(claimOwner + "|%")))) {
		return ClaimState::Unknown; // database trouble: the next refresh retries
	}
	if (db.getAffectedRows() == 1) {
		return ClaimState::Held;
	}
	// Not updated: the row is gone (deleted by hand) or another process holds it.
	auto current = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(key)));
	if (current) {
		const std::string holder{current->getString("value")};
		if (holder.starts_with(claimOwner + "|")) {
			return ClaimState::Held; // same value within one second
		}
		LOG_ERROR("[World] Another process took the lock of world {} ({}).", currentWorldId, holder);
		return ClaimState::Lost;
	}
	if (db.getLastErrno() != 0) {
		return ClaimState::Unknown;
	}
	if (db.executeQuery(fmt::format("INSERT IGNORE INTO `server_config` (`config`, `value`) VALUES ({:s}, {:s})",
	                                db.escapeString(key), db.escapeString(value))) &&
	    db.getAffectedRows() == 1) {
		return ClaimState::Held;
	}
	return ClaimState::Unknown;
}

void GameWorlds::releaseCurrentWorldClaim()
{
	if (claimOwner.empty()) {
		return;
	}
	Database& db = Database::getInstance();
	db.executeQuery(fmt::format("DELETE FROM `server_config` WHERE `config` = {:s} AND `value` LIKE {:s}",
	                            db.escapeString(worldClaimKey(currentWorldId)), db.escapeString(claimOwner + "|%")));
	claimOwner.clear();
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

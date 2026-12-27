// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "databasemanager.h"

#include "configmanager.h"
#include "logger.h"
#include "luascript.h"

#include <fstream>
#include <regex>

bool DatabaseManager::optimizeTables()
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(fmt::format(
	    "SELECT `TABLE_NAME` FROM `information_schema`.`TABLES` WHERE `TABLE_SCHEMA` = {:s} AND `DATA_FREE` > 0",
	    db.escapeString(getString(ConfigManager::MYSQL_DB))));
	if (!result) {
		return false;
	}

	do {
		auto tableName = result->getString("TABLE_NAME");
		LOG_INFO(fmt::format("> Optimizing table {:s}...", tableName));

		if (db.executeQuery(fmt::format("OPTIMIZE TABLE `{:s}`", tableName))) {
			LOG_INFO(" [success]");
		} else {
			LOG_INFO(" [failed]");
		}
	} while (result->next());
	return true;
}

bool DatabaseManager::tableExists(std::string_view tableName)
{
	Database& db = Database::getInstance();
	return db
	           .storeQuery(fmt::format(
	               "SELECT `TABLE_NAME` FROM `information_schema`.`tables` WHERE `TABLE_SCHEMA` = {:s} AND `TABLE_NAME` = {:s} LIMIT 1",
	               db.escapeString(getString(ConfigManager::MYSQL_DB)), db.escapeString(tableName)))
	           .get() != nullptr;
}

bool DatabaseManager::isDatabaseSetup()
{
	Database& db = Database::getInstance();
	return db.storeQuery(
	             fmt::format("SELECT `TABLE_NAME` FROM `information_schema`.`tables` WHERE `TABLE_SCHEMA` = {:s}",
	                         db.escapeString(getString(ConfigManager::MYSQL_DB))))
	           .get() != nullptr;
}

bool DatabaseManager::isMarketSchemaReady()
{
	Database& db = Database::getInstance();
	const auto result = db.storeQuery(
	    "SELECT COUNT(*) AS `count` FROM `information_schema`.`COLUMNS` WHERE `TABLE_SCHEMA` = DATABASE() AND "
	    "((`TABLE_NAME` = 'market_offers' AND `COLUMN_NAME` IN "
	    "('id', 'player_id', 'sale', 'itemtype', 'amount', 'created', 'anonymous', 'price', 'tier', 'attributes', 'delivery_depot_id')) OR "
	    "(`TABLE_NAME` = 'market_delivery_pending' AND `COLUMN_NAME` IN "
	    "('id', 'event_key', 'offer_id', 'player_id', 'depot_id', 'itemtype', 'amount', 'delivered_amount', 'retry_after', "
	    "'attributes', 'bank_credit', 'state', 'created_at', 'applied_at')))");
	return result && result->getNumber<uint32_t>("count") == 25;
}

int32_t DatabaseManager::getDatabaseVersion()
{
	if (!tableExists("server_config")) {
		Database& db = Database::getInstance();
		db.executeQuery(
		    "CREATE TABLE `server_config` (`config` VARCHAR(50) NOT NULL, `value` VARCHAR(256) NOT NULL DEFAULT '', UNIQUE(`config`)) ENGINE = InnoDB");
		db.executeQuery("INSERT INTO `server_config` VALUES ('db_version', 0)");
		return 0;
	}

	int32_t version = 0;
	if (getDatabaseConfig("db_version", version)) {
		return version;
	}
	return -1;
}

bool DatabaseManager::isEndMarker(const std::string& script)
{
	static const std::regex marker(R"(\s*function\s+onUpdateDatabase\s*\(\s*\)\s*return\s+false\s+end\s*)");
	// The marker has about 50 characters; the limit keeps real migrations away from the regex.
	return script.size() <= 256 && std::regex_match(script, marker);
}

int32_t DatabaseManager::getLastMigration(const std::string& directory)
{
	int32_t last = -1;
	std::error_code error;
	for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
		const std::string name = it->path().stem().string();
		int32_t number = -1;
		const auto parsed = std::from_chars(name.data(), name.data() + name.size(), number);
		if (it->path().extension() == ".lua" && parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size()) {
			last = std::max(last, number);
		}
	}
	// A folder that cannot be listed proves nothing about the end of the sequence.
	return error ? std::numeric_limits<int32_t>::max() : last;
}

bool DatabaseManager::updateDatabase()
{
	LuaStatePtr ownedL(luaL_newstate());
	if (!ownedL) {
		return false;
	}

	lua_State* L = ownedL.get();
	luaL_openlibs(L);

	// db table
	luaL_register(L, "db", LuaScriptInterface::luaDatabaseTable);

	// result table
	luaL_register(L, "result", LuaScriptInterface::luaResultTable);

	// migrations logging
	lua_register(L, "logMigration", LuaScriptInterface::luaLogMigration);
	lua_register(L, "logInfo", LuaScriptInterface::luaLogMigration); // alias for backward compatibility

	int32_t version = getDatabaseVersion();
	do {
		const std::string migrationFile = fmt::format("data/migrations/{:d}.lua", version);
		if (!std::filesystem::exists(migrationFile)) {
			g_logger().info("No database migration file found for version {}; database is up to date.", version);
			return true;
		}

		std::ifstream file(migrationFile, std::ios::binary);
		const std::string script{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
		if (!file.is_open() || file.bad()) {
			g_logger().error("Database migration {} cannot be read; the database stays at version {}.", migrationFile,
			                 version);
			break;
		}

		// The last file is empty on purpose and only says where the sequence ends. No other
		// file that returns false is a success.
		if (isEndMarker(script)) {
			if (getLastMigration("data/migrations") > version) {
				g_logger().error("{} ends the migrations but there is one with a higher number; the database stays at version {}.",
				                 migrationFile, version);
				break;
			}
			g_logger().info("Database is up to date at version {}.", version);
			return true;
		}

		// A file without the function must not run the one of the previous migration again.
		lua_pushnil(L);
		lua_setglobal(L, "onUpdateDatabase");
		if (luaL_dofile(L, migrationFile.c_str()) != 0) {
			g_logger().error("{}", lua_tostring(L, -1));
			break;
		}

		if (!LuaScriptInterface::reserveScriptEnv()) {
			break;
		}

		lua_getglobal(L, "onUpdateDatabase");
		if (lua_pcall(L, 0, 1, 0) != 0) {
			LuaScriptInterface::resetScriptEnv();
			g_logger().error("{}", lua_tostring(L, -1));
			break;
		}

		if (!Lua::getBoolean(L, -1, false)) {
			LuaScriptInterface::resetScriptEnv();
			g_logger().error("Database migration {} failed; the database stays at version {}.", migrationFile, version);
			break;
		}

		if (!registerDatabaseConfig("db_version", version + 1)) {
			LuaScriptInterface::resetScriptEnv();
			g_logger().error("Version {} could not be saved; the database stays at version {}.", version + 1, version);
			break;
		}
		version++;
		g_logger().info("Database has been updated to version {}", version);

		LuaScriptInterface::resetScriptEnv();
	} while (true);
	return false;
	// ownedL destructor calls lua_close via LuaStateDeleter
}

bool DatabaseManager::getDatabaseConfig(std::string_view config, int32_t& value)
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(
	    fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}", db.escapeString(config)));
	if (!result) {
		return false;
	}

	value = result->getNumber<int32_t>("value");
	return true;
}

bool DatabaseManager::registerDatabaseConfig(std::string_view config, int32_t value)
{
	Database& db = Database::getInstance();

	int32_t tmp;

	if (!getDatabaseConfig(config, tmp)) {
		return db.executeQuery(
		    fmt::format("INSERT INTO `server_config` VALUES ({:s}, '{:d}')", db.escapeString(config), value));
	}
	return db.executeQuery(fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = {:s}", value,
	                                   db.escapeString(config)));
}

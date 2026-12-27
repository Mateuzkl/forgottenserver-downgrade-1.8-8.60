// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_DATABASEMANAGER_H
#define FS_DATABASEMANAGER_H

#include "database.h"

class DatabaseManager
{
public:
	static bool tableExists(std::string_view tableName);

	static int32_t getDatabaseVersion();
	static bool isDatabaseSetup();
	static bool isMarketSchemaReady();

	static bool optimizeTables();
	// False when a migration failed: the database is left at the last completed version.
	static bool updateDatabase();
	// True only for the empty last file: function onUpdateDatabase() return false end.
	static bool isEndMarker(const std::string& script);
	// Highest N among the N.lua files of the folder, -1 without any.
	static int32_t getLastMigration(const std::string& directory);

	static bool getDatabaseConfig(std::string_view config, int32_t& value);
	static bool registerDatabaseConfig(std::string_view config, int32_t value);
};
#endif

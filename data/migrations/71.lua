-- true/false, or nil when the query fails.
local function primaryKeyHasWorld(tableName)
	local resultId = db.storeQuery(
		"SELECT COUNT(*) AS `count` FROM `information_schema`.`STATISTICS`"
		.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = " .. db.escapeString(tableName)
		.. " AND `INDEX_NAME` = 'PRIMARY' AND `COLUMN_NAME` = 'world_id'"
	)
	if not resultId then
		return nil
	end
	local found = result.getNumber(resultId, "count") == 1
	result.free(resultId)
	return found
end

function onUpdateDatabase()
	logMigration("> Updating database to version 72 (optional multi-world isolation)")

	local function tableExists(tableName)
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`TABLES`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = " .. db.escapeString(tableName)
		)
		if not resultId then
			logMigration("Failed to read schema metadata")
			return nil
		end
		local exists = result.getNumber(resultId, "count") > 0
		result.free(resultId)
		return exists
	end

	local function columnExists(tableName, columnName)
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`COLUMNS`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE()"
			.. " AND `TABLE_NAME` = " .. db.escapeString(tableName)
			.. " AND `COLUMN_NAME` = " .. db.escapeString(columnName)
		)
		if not resultId then
			logMigration("Failed to read schema metadata")
			return nil
		end
		local exists = result.getNumber(resultId, "count") > 0
		result.free(resultId)
		return exists
	end

	local function indexExists(tableName, indexName)
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`STATISTICS`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE()"
			.. " AND `TABLE_NAME` = " .. db.escapeString(tableName)
			.. " AND `INDEX_NAME` = " .. db.escapeString(indexName)
		)
		if not resultId then
			logMigration("Failed to read schema metadata")
			return nil
		end
		local exists = result.getNumber(resultId, "count") > 0
		result.free(resultId)
		return exists
	end

	local function foreignKeyExists(tableName, constraintName)
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`TABLE_CONSTRAINTS`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE()"
			.. " AND `TABLE_NAME` = " .. db.escapeString(tableName)
			.. " AND `CONSTRAINT_NAME` = " .. db.escapeString(constraintName)
			.. " AND `CONSTRAINT_TYPE` = 'FOREIGN KEY'"
		)
		if not resultId then
			logMigration("Failed to read schema metadata")
			return nil
		end
		local exists = result.getNumber(resultId, "count") > 0
		result.free(resultId)
		return exists
	end

	-- The metadata helpers return nil when their query fails: treat that as a failed
	-- step, never as an absent object, or a retry could skip a required change.
	local function ensureColumn(tableName, columnName, definition)
		local hasTable = tableExists(tableName)
		if hasTable == nil then
			return false
		elseif not hasTable then
			return true
		end
		local hasColumn = columnExists(tableName, columnName)
		if hasColumn == nil then
			return false
		elseif hasColumn then
			return true
		end
		if not db.query("ALTER TABLE `" .. tableName .. "` ADD COLUMN `" .. columnName .. "` " .. definition) then
			logMigration("Failed to add `" .. columnName .. "` to `" .. tableName .. "`")
			return false
		end
		return true
	end

	local function ensureIndex(tableName, indexName, definition)
		local hasTable = tableExists(tableName)
		if hasTable == nil then
			return false
		elseif not hasTable then
			return true
		end
		local hasIndex = indexExists(tableName, indexName)
		if hasIndex == nil then
			return false
		elseif hasIndex then
			return true
		end
		if not db.query("ALTER TABLE `" .. tableName .. "` ADD " .. definition) then
			logMigration("Failed to add index `" .. indexName .. "` to `" .. tableName .. "`")
			return false
		end
		return true
	end

	local function ensureWorldForeignKey(tableName, constraintName)
		local hasTable = tableExists(tableName)
		if hasTable == nil then
			return false
		elseif not hasTable then
			return true
		end
		local hasKey = foreignKeyExists(tableName, constraintName)
		if hasKey == nil then
			return false
		elseif hasKey then
			return true
		end
		if not db.query("ALTER TABLE `" .. tableName .. "` ADD CONSTRAINT `" .. constraintName
			.. "` FOREIGN KEY (`world_id`) REFERENCES `worlds` (`id`) ON DELETE RESTRICT ON UPDATE CASCADE") then
			logMigration("Failed to add world foreign key `" .. constraintName .. "` to `" .. tableName .. "`")
			return false
		end
		return true
	end

	local function hasCompositeHousePrimaryKey()
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`STATISTICS`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'houses'"
			.. " AND `INDEX_NAME` = 'PRIMARY' AND `COLUMN_NAME` IN ('id', 'world_id')"
		)
		if not resultId then
			logMigration("Failed to read schema metadata")
			return nil
		end
		local isComposite = result.getNumber(resultId, "count") == 2
		result.free(resultId)
		return isComposite
	end

	local function hasForeignKeysReferencingHouses()
		local resultId = db.storeQuery(
			"SELECT COUNT(*) AS `count` FROM `information_schema`.`KEY_COLUMN_USAGE`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `REFERENCED_TABLE_NAME` = 'houses'"
		)
		if not resultId then
			return nil
		end
		local count = result.getNumber(resultId, "count")
		result.free(resultId)
		return count
	end

	-- Runs step only when the metadata check says the object is missing. Returns false
	-- when the check or the step fails.
	local function whenMissing(isPresent, step)
		if isPresent == nil then
			return false
		end
		if isPresent then
			return true
		end
		return step()
	end

	local function dropForeignKeysReferencingHouses()
		local resultId = db.storeQuery(
			"SELECT DISTINCT `TABLE_NAME`, `CONSTRAINT_NAME` FROM `information_schema`.`KEY_COLUMN_USAGE`"
			.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `REFERENCED_TABLE_NAME` = 'houses'"
		)
		if not resultId then
			-- nil is also an empty result: tell the two apart before trusting it
			if hasForeignKeysReferencingHouses() == 0 then
				return true
			end
			logMigration("Failed to list the foreign keys that reference houses")
			return false
		end

		repeat
			local tableName = result.getString(resultId, "TABLE_NAME")
			local constraintName = result.getString(resultId, "CONSTRAINT_NAME")
			if not db.query("ALTER TABLE `" .. tableName .. "` DROP FOREIGN KEY `" .. constraintName .. "`") then
				result.free(resultId)
				logMigration("Failed to drop old house foreign key `" .. constraintName .. "`")
				return false
			end
		until not result.next(resultId)
		result.free(resultId)
		return true
	end

	if not db.query([[
		CREATE TABLE IF NOT EXISTS `worlds` (
			`id` SMALLINT UNSIGNED NOT NULL AUTO_INCREMENT,
			`name` VARCHAR(80) NOT NULL,
			`type` ENUM('no-pvp', 'pvp', 'pvp-enforced', 'retro-pvp', 'retro-hardcore') NOT NULL DEFAULT 'pvp',
			`motd` VARCHAR(255) NOT NULL DEFAULT '',
			`location` VARCHAR(32) NOT NULL DEFAULT 'South America',
			`ip` VARCHAR(45) NOT NULL DEFAULT '127.0.0.1',
			`port` SMALLINT UNSIGNED NOT NULL DEFAULT 7172,
			`port_status` SMALLINT UNSIGNED NOT NULL DEFAULT 7171,
			`creation` INT UNSIGNED NOT NULL DEFAULT 0,
			PRIMARY KEY (`id`),
			UNIQUE KEY `worlds_name_unique` (`name`)
		) ENGINE=InnoDB DEFAULT CHARSET=utf8
	]]) then
		return false
	end

	-- Existing rows default to world 1. `creation` = 0 marks this row as a placeholder:
	-- the first start with multiWorld = true fills it from config.lua (worldName, worldIp...).
	if not db.query([[INSERT IGNORE INTO `worlds` (`id`, `name`, `type`, `motd`, `location`, `ip`, `port`, `port_status`, `creation`)
		VALUES (1, 'Forgotten', 'pvp', '', 'South America', '127.0.0.1', 7172, 7171, 0)]]) then
		return false
	end

	local worldTables = {
		"players", "players_online", "account_viplist", "guilds", "guild_wars", "guild_war_kills",
		"houses", "house_lists", "house_guests", "tile_store", "market_offers", "market_history", "market_statistics", "player_deaths", "player_deaths_backup"
	}
	for _, tableName in ipairs(worldTables) do
		if not ensureColumn(tableName, "world_id", "SMALLINT UNSIGNED NOT NULL DEFAULT 1") then
			return false
		end
	end

	-- House ids come from the map and can repeat in another world. Replace the
	-- legacy single-column key only after removing its dependent foreign keys.
	local hasHouses = tableExists("houses")
	local hasHouseGuests = tableExists("house_guests")
	local hasHouseLists = tableExists("house_lists")
	local hasTileStore = tableExists("tile_store")
	local hasMarketStatistics = tableExists("market_statistics")
	if hasHouses == nil or hasHouseGuests == nil or hasHouseLists == nil or hasTileStore == nil
		or hasMarketStatistics == nil then
		return false
	end

	if hasHouses and not whenMissing(hasCompositeHousePrimaryKey(), function()
		if not dropForeignKeysReferencingHouses() then
			return false
		end
		if not db.query("ALTER TABLE `houses` DROP PRIMARY KEY, ADD PRIMARY KEY (`id`, `world_id`)") then
			logMigration("Failed to convert houses primary key to (`id`, `world_id`)")
			return false
		end
		return true
	end) then
		return false
	end
	-- Its own step: a retry after a failure here finds the houses key already converted.
	if hasHouseGuests then
		local hasWorldKey = primaryKeyHasWorld("house_guests")
		if hasWorldKey == nil then
			return false
		end
		if not hasWorldKey and not db.query("ALTER TABLE `house_guests` DROP PRIMARY KEY, ADD PRIMARY KEY (`house_id`, `player_id`, `world_id`)") then
			logMigration("Failed to convert house_guests primary key to include world_id")
			return false
		end
	end

	if hasHouseLists and not whenMissing(foreignKeyExists("house_lists", "fk_house_lists_house_world"), function()
		if not db.query("ALTER TABLE `house_lists` ADD CONSTRAINT `fk_house_lists_house_world` FOREIGN KEY (`house_id`, `world_id`) REFERENCES `houses` (`id`, `world_id`) ON DELETE CASCADE") then
			return false
		end
		return true
	end) then
		return false
	end
	-- House items: without the world in the key, a house save in one world would delete
	-- and later load the items of the house with the same id in every other world.
	if hasTileStore and not whenMissing(foreignKeyExists("tile_store", "fk_tile_store_house_world"), function()
		if not db.query("ALTER TABLE `tile_store` ADD CONSTRAINT `fk_tile_store_house_world` FOREIGN KEY (`house_id`, `world_id`) REFERENCES `houses` (`id`, `world_id`) ON DELETE CASCADE") then
			return false
		end
		return true
	end) then
		return false
	end
	if hasHouseGuests and not whenMissing(foreignKeyExists("house_guests", "fk_house_guests_house_world"), function()
		if not db.query("ALTER TABLE `house_guests` ADD CONSTRAINT `fk_house_guests_house_world` FOREIGN KEY (`house_id`, `world_id`) REFERENCES `houses` (`id`, `world_id`) ON DELETE CASCADE") then
			return false
		end
		return true
	end) then
		return false
	end

	-- Market statistics are rebuilt per world from that world's history; the key must
	-- hold the world or the worlds overwrite each other's rows.
	if hasMarketStatistics then
		local hasWorldKey = primaryKeyHasWorld("market_statistics")
		if hasWorldKey == nil then
			return false
		end
		if not hasWorldKey and not db.query("ALTER TABLE `market_statistics` DROP PRIMARY KEY, ADD PRIMARY KEY (`itemtype`, `world_id`, `sale`, `day`)") then
			logMigration("Failed to add world_id to the market_statistics primary key")
			return false
		end
	end

	local indexes = {
		{ "players", "idx_players_world_id", "INDEX `idx_players_world_id` (`world_id`)" },
		{ "players", "idx_players_account_world", "INDEX `idx_players_account_world` (`account_id`, `world_id`)" },
		{ "players_online", "idx_players_online_world_id", "INDEX `idx_players_online_world_id` (`world_id`)" },
		{ "guilds", "idx_guilds_world_id", "INDEX `idx_guilds_world_id` (`world_id`)" },
		{ "houses", "idx_houses_world_id", "INDEX `idx_houses_world_id` (`world_id`)" },
		{ "house_lists", "idx_house_lists_world_id", "INDEX `idx_house_lists_world_id` (`world_id`)" },
		{ "house_guests", "idx_house_guests_world_id", "INDEX `idx_house_guests_world_id` (`world_id`)" },
		{ "account_viplist", "idx_account_viplist_world_id", "INDEX `idx_account_viplist_world_id` (`world_id`)" },
		{ "market_offers", "idx_market_offers_world_itemtype_sale", "INDEX `idx_market_offers_world_itemtype_sale` (`world_id`, `itemtype`, `sale`)" },
		{ "market_offers", "idx_market_offers_world_player", "INDEX `idx_market_offers_world_player` (`world_id`, `player_id`)" },
		{ "market_history", "idx_market_history_world_player", "INDEX `idx_market_history_world_player` (`world_id`, `player_id`, `sale`)" },
		{ "guild_wars", "idx_guild_wars_world_id", "INDEX `idx_guild_wars_world_id` (`world_id`)" },
		{ "guild_war_kills", "idx_guild_war_kills_world_id", "INDEX `idx_guild_war_kills_world_id` (`world_id`)" },
	}
	for _, index in ipairs(indexes) do
		if not ensureIndex(index[1], index[2], index[3]) then
			return false
		end
	end

	local uniqueIndexes = {
		{ "players", "players_name_world_unique", "UNIQUE KEY `players_name_world_unique` (`name`, `world_id`)" },
		{ "guilds", "guilds_name_world_unique", "UNIQUE KEY `guilds_name_world_unique` (`name`, `world_id`)" },
		{ "account_viplist", "account_player_world_unique", "UNIQUE KEY `account_player_world_unique` (`account_id`, `player_id`, `world_id`)" },
	}
	for _, index in ipairs(uniqueIndexes) do
		if not ensureIndex(index[1], index[2], index[3]) then
			return false
		end
	end

	-- Existing installations use these single-column unique keys. They are dropped only
	-- after the per-world keys above exist: account_player_index also backs the
	-- account_id foreign key, and names must stay unique if a later step fails.
	local legacyIndexes = {
		{ "players", "name", "players_name_world_unique" },
		{ "guilds", "name", "guilds_name_world_unique" },
		{ "account_viplist", "account_player_index", "account_player_world_unique" },
	}
	for _, index in ipairs(legacyIndexes) do
		local hasTable = tableExists(index[1])
		if hasTable == nil then
			return false
		end
		if hasTable then
			local hasLegacy = indexExists(index[1], index[2])
			local hasReplacement = indexExists(index[1], index[3])
			if hasLegacy == nil or hasReplacement == nil then
				return false
			end
			if hasLegacy then
				if not hasReplacement then
					logMigration("Not dropping `" .. index[2] .. "` from `" .. index[1] .. "`: `" .. index[3] .. "` is missing")
					return false
				end
				if not db.query("ALTER TABLE `" .. index[1] .. "` DROP INDEX `" .. index[2] .. "`") then
					return false
				end
			end
		end
	end

	-- Do not add a FK to the MEMORY players_online table: MariaDB/MySQL do not support it.
	local foreignKeys = {
		{ "players", "fk_players_world" }, { "account_viplist", "fk_account_viplist_world" },
		{ "guilds", "fk_guilds_world" }, { "guild_wars", "fk_guild_wars_world" },
		{ "guild_war_kills", "fk_guild_war_kills_world" }, { "houses", "fk_houses_world" },
		{ "market_offers", "fk_market_offers_world" }, { "market_history", "fk_market_history_world" },
		{ "player_deaths", "fk_player_deaths_world" }, { "player_deaths_backup", "fk_player_deaths_backup_world" },
	}
	for _, foreignKey in ipairs(foreignKeys) do
		if not ensureWorldForeignKey(foreignKey[1], foreignKey[2]) then
			return false
		end
	end

	return true
end

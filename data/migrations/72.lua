-- Global storages per world: every world saves its storage map by deleting and
-- rewriting the table, so without the world in the key a save of one world would
-- remove the global storages of the others. Existing rows belong to world 1.
function onUpdateDatabase()
	logMigration("> Updating database to version 73 (global storages per world)")

	local function count(query)
		local resultId = db.storeQuery(query)
		if not resultId then
			return nil
		end
		local value = result.getNumber(resultId, "count")
		result.free(resultId)
		return value
	end

	local hasColumn = count("SELECT COUNT(*) AS `count` FROM `information_schema`.`COLUMNS`"
		.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'game_storage' AND `COLUMN_NAME` = 'world_id'")
	if hasColumn == nil then
		return false
	end
	if hasColumn == 0 and not db.query("ALTER TABLE `game_storage` ADD COLUMN `world_id` SMALLINT UNSIGNED NOT NULL DEFAULT 1") then
		return false
	end

	local keyHasWorld = count("SELECT COUNT(*) AS `count` FROM `information_schema`.`STATISTICS`"
		.. " WHERE `TABLE_SCHEMA` = DATABASE() AND `TABLE_NAME` = 'game_storage'"
		.. " AND `INDEX_NAME` = 'PRIMARY' AND `COLUMN_NAME` = 'world_id'")
	if keyHasWorld == nil then
		return false
	end
	if keyHasWorld == 0 and not db.query("ALTER TABLE `game_storage` DROP PRIMARY KEY, ADD PRIMARY KEY (`key`, `world_id`)") then
		return false
	end
	return true
end

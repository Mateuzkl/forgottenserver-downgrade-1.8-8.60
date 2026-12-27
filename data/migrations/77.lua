function onUpdateDatabase()
	logMigration("> Updating database to version 78 (account loyalty points)")
	-- A retry after ALTER succeeded but before db_version was saved must be safe.
	local r = db.storeQuery([[SELECT COUNT(*) AS n,
		COALESCE(SUM(data_type='int' AND column_type LIKE '%unsigned%'
			AND is_nullable='NO' AND column_default='0'), 0) AS valid
		FROM information_schema.columns
		WHERE table_schema=DATABASE() AND table_name='accounts' AND column_name='loyalty_points']])
	if not r then return false end
	local exists, valid = result.getNumber(r, "n") > 0, result.getNumber(r, "valid") > 0
	result.free(r)
	if exists and not valid then
		logMigration("> accounts.loyalty_points exists with another type; it must be INT UNSIGNED NOT NULL DEFAULT 0")
		return false
	end
	return exists or db.query("ALTER TABLE `accounts` ADD COLUMN `loyalty_points` INT UNSIGNED NOT NULL DEFAULT 0")
end

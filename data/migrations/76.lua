function onUpdateDatabase()
	logMigration("> Updating database to version 77 (index for login by email)")
	-- Any index led by email serves the lookup: new databases and some sites already have one.
	local r = db.storeQuery([[SELECT COUNT(*) AS n FROM information_schema.statistics
		WHERE table_schema=DATABASE() AND table_name='accounts'
		  AND column_name='email' AND seq_in_index=1]])
	if not r then return false end
	local ready = result.getNumber(r, "n") > 0
	result.free(r)
	return ready or db.query("ALTER TABLE `accounts` ADD INDEX `idx_accounts_email` (`email`)")
end

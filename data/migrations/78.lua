-- Item ids above 65535 need more than SMALLINT. No stored value changes.
local columns = {
	{"market_history", "itemtype", "NOT NULL"},
	{"market_offers", "itemtype", "NOT NULL"},
	{"market_delivery_pending", "itemtype", "NOT NULL DEFAULT 0"},
	{"market_statistics", "itemtype", "NOT NULL"},
	{"player_items", "itemtype", "NOT NULL"},
	{"player_depotitems", "itemtype", "NOT NULL"},
	{"player_inboxitems", "itemtype", "NOT NULL"},
	{"player_storeinboxitems", "itemtype", "NOT NULL"},
	{"player_supplystash", "itemtype", "NOT NULL"},
	{"player_weapon_proficiency", "item_id", "NOT NULL"},
	{"player_rewarditems", "itemtype", "NOT NULL"},
}

function onUpdateDatabase()
	logMigration("> Updating database to version 79 (32-bit item ids)")
	for _, column in ipairs(columns) do
		local tableName, columnName, rest = column[1], column[2], column[3]
		local r = db.storeQuery(string.format([[SELECT COUNT(*) AS n,
			COALESCE(SUM(data_type='int' AND column_type LIKE '%%unsigned%%'), 0) AS wide
			FROM information_schema.columns
			WHERE table_schema=DATABASE() AND table_name='%s' AND column_name='%s']], tableName, columnName))
		if not r then return false end
		local exists, wide = result.getNumber(r, "n") > 0, result.getNumber(r, "wide") > 0
		result.free(r)
		-- Tables that are not there are created by the server with the new type, and a retry skips what is done.
		if exists and not wide and not db.query(string.format("ALTER TABLE `%s` MODIFY `%s` INT UNSIGNED %s",
			tableName, columnName, rest)) then
			return false
		end
	end
	return true
end

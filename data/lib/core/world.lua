-- Multi-world helpers. With `multiWorld = true` several server processes share one
-- database and rows of per-world tables (players, houses, guilds, market, ...) carry
-- a `world_id`. Ids that come from the map, such as house ids, repeat in every world.
MultiWorld = MultiWorld or {}

function MultiWorld.isEnabled()
	return configManager and configKeys and configKeys.MULTI_WORLD_ENABLED
		and configManager.getBoolean(configKeys.MULTI_WORLD_ENABLED) or false
end

-- Id of the world this process runs; 1 when multi-world is disabled.
function MultiWorld.currentId()
	if not MultiWorld.isEnabled() then
		return 1
	end
	return math.max(1, tonumber(configManager.getNumber(configKeys.WORLD_ID)) or 1)
end

-- " AND `world_id` = N" (or "`alias`.`world_id`"), empty when multi-world is disabled.
-- Callers must already have a WHERE clause.
function MultiWorld.sqlFilter(alias)
	if not MultiWorld.isEnabled() then
		return ""
	end
	if alias and alias ~= "" then
		return " AND `" .. alias .. "`.`world_id` = " .. MultiWorld.currentId()
	end
	return " AND `world_id` = " .. MultiWorld.currentId()
end

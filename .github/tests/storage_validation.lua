-- Run from the repository root. Exercise the real core library and verify
-- that duplicates fail before the storage metatables and later libraries load.
local path = "data/lib/core/storages.lua"
local file = assert(io.open(path, "r"))
local source = file:read("a")
file:close()

local function environment()
	local env = setmetatable({
		Game = {},
		RENTPERIOD_DAILY = 1,
		RENTPERIOD_WEEKLY = 2,
		RENTPERIOD_MONTHLY = 3,
		RENTPERIOD_YEARLY = 4,
		debugPrint = error,
	}, {__index = _G})
	env._G = env
	assert(loadfile("data/lib/core/game.lua", "t", env))()
	return env
end

local env = environment()
assert(load(source, "@" .. path, "t", env))()
assert(env.PlayerStorageKeys.promotion == 30018)
-- Different storage namespaces intentionally use the same numeric IDs.
assert(env.GlobalStorageKeys.boostedCreatureIndex == env.PlayerStorageKeys.oracleVisits)
assert(env.Game.checkDuplicateStorageKeys("PlayerStorageKeys") == false)
assert(env.Game.checkDuplicateStorageKeys("GlobalStorageKeys") == false)
assert(env.Game.checkDuplicateStorageKeys("AccountStorageKeys") == false)

local conflict, replacements = source:gsub("AccountStorageKeys = {}", [[
AccountStorageKeys = { first = 42, second = 42 }
PlayerStorageKeys.duplicatePromotion = 30018
PlayerStorageKeys.Nested = { Third = 30018, Other = 30015 }
GlobalStorageKeys.duplicateWorkbench = 30050
]], 1)
assert(replacements == 1)
local ok, message = pcall(assert(load(conflict, "@" .. path, "t", environment())))
assert(not ok, "duplicate storage IDs must abort loading")
assert(message:find(path, 1, true))
assert(message:find("ID 30015: PlayerStorageKeys.Nested.Other, PlayerStorageKeys.annihilatorReward", 1, true))
assert(message:find("ID 30018: PlayerStorageKeys.Nested.Third, PlayerStorageKeys.duplicatePromotion, PlayerStorageKeys.promotion", 1, true))
assert(message:find("ID 30050: GlobalStorageKeys.duplicateWorkbench, GlobalStorageKeys.workbench", 1, true))
assert(message:find("ID 42: AccountStorageKeys.first, AccountStorageKeys.second", 1, true))

-- The diagnostic API returns unique numeric IDs and every declaring path.
local shared = { leaf = 9 }
env.TestStorageKeys = { root = 9, alias = shared, nested = shared, ["other path"] = 9 }
shared.cycle = env.TestStorageKeys
local ids, details = env.Game.checkDuplicateStorageKeys("TestStorageKeys")
assert(#ids == 1 and ids[1] == 9)
assert(details[1]:find("TestStorageKeys.alias.leaf", 1, true))
assert(details[1]:find('TestStorageKeys["other path"]', 1, true))
assert(details[1]:find("TestStorageKeys.root", 1, true))
assert(not details[1]:find("TestStorageKeys.nested.leaf", 1, true))
assert(env.Game.checkDuplicateStorageKeys("MissingStorageKeys") == false)

print("PASS: valid storage scopes, all duplicate IDs, nested paths, aliases and cycles")

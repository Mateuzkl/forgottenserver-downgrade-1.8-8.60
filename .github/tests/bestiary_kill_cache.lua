local root = arg[1] or "."
local input = assert(io.open(root .. "/data/scripts/network/cyclopedia/ciclopedia.lua", "rb"))
local source = input:read("*a")
input:close()
local first = assert(source:find("local function loadKillMap(", 1, true))
local last = assert(source:find("local function loadCharmMap(", first, true))
local cache, calls, rebuilt, freed = {}, 0, 0, 0
local environment = setmetatable({
    Game = {}, killCache = cache,
    isBestiaryEnabled = function() return true end,
    rebuildEarnedPoints = function(guid, kills)
        assert(guid == 42 and kills[7] == 123)
        rebuilt = rebuilt + 1
    end,
    db = {storeQuery = function()
        calls = calls + 1
        return calls >= 3 and 1 or false
    end},
    result = {
        getDataInt = function(_, column) return column == "raceid" and 7 or 123 end,
        next = function() return false end,
        free = function() freed = freed + 1 end
    }
}, {__index = _G})
local loadKills = assert(load(source:sub(first, last - 1) .. "\nreturn loadKillMap", "kill cache", "t", environment))()
for _ = 1, 2 do
    assert(next(loadKills(42)) == nil)
    assert(cache[42] == nil and rebuilt == 0, "failed/empty query polluted kill or derived caches")
end
assert(loadKills(42)[7] == 123 and calls == 3 and freed == 1 and rebuilt == 1)
assert(loadKills(42) == cache[42] and calls == 3, "successful kills were not cached")
environment.Game.getBestiaryKills = function(guid) assert(guid == 42); return {[7] = 456} end
assert(loadKills(42)[7] == 456 and calls == 3, "native authoritative kills were bypassed")
print("PASS: Bestiary retries failed/empty SQL reads, caches successful reads and preserves native authority")
-- Check that the native credit and Lua fallback never both apply an event.
local death, cached, increment, points
local function yes() return true end
local function one() return 1 end
local function noop() end
local env = setmetatable({
    Game = {
        getEventMultiplier = function(key) return key == "double_bestiary" and 4 or 5 end,
        addBestiaryKill = function(_, _, amount) increment = amount return 0, amount end,
        addBosstiaryPoints = function(_, amount) points = amount end,
    },
    configManager = {getBoolean = yes}, configKeys = {},
    CreatureEvent = function() death = {register = noop} return death end,
    MonsterEvent = function() return {register = noop} end,
    CustomBestiary = {
        isEnabled = yes,
        getMonster = function() return {name = "rat", toKill = 100} end,
        getProgress = one,
        updateKillCache = function(_, _, amount) cached = amount end,
    },
}, {__index = _G})
local player = {isPlayer = yes, getGuid = one, sendTextMessage = noop}
local target = {getMaster = noop, getId = one, getType = function() return {raceId = one} end}
assert(loadfile(root .. "/data/scripts/creaturescripts/others/custom_bestiary.lua", "t", env))()
env.Game.takeBestiaryKill = function() return true, 1, 5, false end
death.onDeath(target, nil, player, player)
assert(cached == 4 and not increment, "native event kill applied twice")
env.Game.takeBestiaryKill = function() return false end
death.onDeath(target, nil, player, player)
assert(cached == 4 and increment == 4, "missing fallback multiplier")
assert(loadfile(root .. "/data/scripts/lib/custom_bosstiary.lua", "t", env))()
env.CustomBosstiary.getMonsterForCreature = function() return {category = 3, name = "boss", raceId = 2} end
env.CustomBosstiary.getBoostedBoss = noop
death.onDeath(target, nil, player, player)
assert(increment == 5 and points == 100, "boss must credit all crossed thresholds once")
env.CustomBosstiary.getBoostedBoss = function() return {raceId = 2} end
death.onDeath(target, nil, player, player)
assert(increment == 15, "boosted boss and event multipliers must combine")
print("PASS: Bestiary and Bosstiary event multipliers")

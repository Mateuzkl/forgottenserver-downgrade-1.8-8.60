-- Exercise the real loot callback with deterministic successful rolls.
local callback
Event = function() return { register = function(self) callback = self.onDropLoot end } end
local rate, eventRolls, boosted, bonus = 1, 1, 1, 0
configKeys = { LOOT_GROUPING_ENABLED = 1 }
configManager = {
	getNumber = function() return rate end,
	getFloat = function() return boosted end,
	getBoolean = function(key) return key == 1 end,
}
Game = {
	getBoostedCreature = function() return "rat" end,
	getEventLootRolls = function() return eventRolls end,
}
local owner = { getDropBonus = function() return bonus end }
Player = function() return owner end
math.random = function(low) return low end
local monsterType = {
	getName = function() return "rat" end,
	raceId = function() return 1 end,
	getLoot = function()
		return { { chance = 100000, id = 1 }, { chance = 50000, id = 2 }, { chance = 100, id = 3 } }
	end,
}
local monster = { getType = function() return monsterType end, getName = monsterType.getName }
dofile("data/scripts/eventcallbacks/monster/default_onDropLoot.lua")
local function expect(a, b, c)
	local counts = { 0, 0, 0 }
	callback(monster, {
		getCorpseOwner = function() return 1 end,
		createLootItem = function(_, item)
			counts[item.id] = counts[item.id] + 1
			return true
		end,
	})
	assert(counts[1] == a and counts[2] == b and counts[3] == c, table.concat(counts, ","))
end
expect(1, 1, 1)
eventRolls = 3
expect(1, 3, 3)
boosted = 2
expect(2, 6, 6)
bonus = 100
expect(2, 2, 6)
bonus, rate = 0, 2
expect(2, 2, 6)
owner = nil
expect(2, 2, 6)
owner = { getDropBonus = function() return 0 end }
PreySystem = { BONUS_LOOT = 1, getBonus = function() return 1, 100 end }
TaskBoard = { getBountyTalismanBonus = function() return 10000 end }
expect(4, 4, 8)
rate = 0
expect(0, 0, 0)
print("PASS: calendar loot rolls")

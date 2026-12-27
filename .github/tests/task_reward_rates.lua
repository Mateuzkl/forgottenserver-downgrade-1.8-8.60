-- Reward rates of the Hunting, Bounty and Weekly Tasks, with the real scripts and a table in place of
-- the database. Run from the repository root.
local floor = math.floor
local loadstring = loadstring or load
local rates, player, rows, sent, messages, week, queries

configKeys = setmetatable({}, { __index = function(_, key) return key end })
configManager = {
	getBoolean = function() return true end,
	-- A C++ float, like the server returns.
	getFloat = function(key)
		local value = rates[key] or 1
		return string.unpack and string.unpack("f", string.pack("f", value)) or value
	end,
}
PlayerStorageKeys, CONST_SLOT_AMMO = {}, 10
MESSAGE_STATUS_DEFAULT, MESSAGE_STATUS_SMALL, MESSAGE_EVENT_ADVANCE = 1, 2, 3
Event = function() return { register = function() end } end
PacketHandler = Event
addEvent, stopEvent = function() end, function() end
ItemType = function(id) return { getClientId = function() return id end } end
NetworkGuard = {}
os.date = (function(date)
	return function(format, ...) return format == "%Y-%m-%d" and week or date(format, ...) end
end)(os.date)

local kills = 100
math.random = function(low, high) return high and kills or low end

NetworkMessage = function()
	local out = {}
	local function add(size, limit)
		return function(_, value)
			assert(value == floor(value) and value >= 0 and value <= limit, "value does not fit: " .. tostring(value))
			out[#out + 1] = { size, value }
		end
	end
	return { addByte = add(1, 0xFF), addU16 = add(2, 0xFFFF), addRawItemId = add(2, 0xFEFE), addU32 = add(4, 0xFFFFFFFF), addU64 = add(8, math.huge),
		addString = function(_, value) out[#out + 1] = { "s", value } end,
		sendToPlayer = function() sent[#sent + 1] = out return true end }
end

-- One row per table, taken from the INSERT that the script writes.
local function splitValues(text)
	local values, i = {}, 1
	while i <= #text do
		if text:sub(i, i) == "'" then
			local j = i + 1
			while text:sub(j, j) ~= "'" do j = j + (text:sub(j, j) == "\\" and 2 or 1) end
			values[#values + 1] = text:sub(i + 1, j - 1):gsub("\\(.)", "%1")
			i = j + 1
		else
			local value = text:match("^[^,]+", i)
			values[#values + 1] = assert(tonumber(value), value)
			i = i + #value
		end
		i = select(2, text:find("^,%s*", i)) or #text
		i = i + 1
	end
	return values
end
db = {
	query = function() return true end,
	escapeString = function(text) return "'" .. text:gsub("[\\']", "\\%0") .. "'" end,
	storeQuery = function(query) return rows[query:match("FROM `([%w_]+)`")] or false end,
	asyncQuery = function(query)
		queries[#queries + 1] = query
		local name, columns, values = query:match("^INSERT INTO `([%w_]+)` %((.-)%) VALUES %((.*)%) ON DUPLICATE")
		local row, i = {}, 0
		values = splitValues(values)
		for column in columns:gmatch("`([%w_]+)`") do
			i = i + 1
			row[column] = assert(values[i])
		end
		assert(i == #values)
		rows[name] = row
		return true
	end,
}
result = { free = function() end, next = function() return false end }
result.getDataInt = function(row, column) return assert(tonumber(row[column]), column) end
result.getDataLong = result.getDataInt
result.getDataString = function(row, column) return assert(row[column], column) end

local modules = { "PROTOCOL", "BOUNTY", "WEEKLY" }
local protocol, bounty, weekly, hunting
local refresh
GlobalEvent = function(name)
	assert(name == "TaskHuntingRewardRefresh")
	refresh = { interval = function(_, ms) assert(ms == 1000) end, register = function() end }
	return refresh
end

local function start(newRates)
	rates = newRates or {}
	for _, name in ipairs(modules) do _G["_TASK_BOARD_" .. name .. "_MODULE"] = nil end
	_TASK_HUNTING_MODULE = nil
	dofile("data/lib/core/task_board.lua")
	protocol = dofile("data/scripts/network/task_board/protocol.lua")
	bounty = dofile("data/scripts/network/task_board/bounty_tasks.lua")
	weekly = dofile("data/scripts/network/task_board/weekly_tasks.lua")
	hunting = dofile("data/scripts/network/task_hunting/task_hunting.lua")
	bounty.setProtocol(protocol)
	weekly.setProtocol(protocol)
	local items = {}
	for i = 1, 9 do items[i] = { itemId = 100 + i, amount = 1 } end
	weekly.setDeliveryItems({ [0] = items, items, items, items })
end

local function newPlayer()
	local balance = { exp = 0, TaskHuntingPoints = 0, BountyPoints = 0, SoulsealsPoints = 0 }
	player = { balance = balance, astra = true }
	for name in pairs(balance) do
		player["get" .. name] = function() return balance[name] end
		player["add" .. name] = function(_, value)
			assert(value == floor(value) and value >= 0)
			balance[name] = balance[name] + value
			return true
		end
	end
	local constants = { getGuid = 1, getId = 1, getLevel = 100, getMoney = 0, getBankBalance = 0, getPreyWildcards = 0,
		getStorageValue = -1, getItemCount = 1000, removeItem = true, hasWeeklyExpansion = false, getName = "Bob" }
	for name, value in pairs(constants) do player[name] = function() return value end end
	player.hasWeeklyExpansion = function() return player.expansion == true end
	player.isUsingAstraClient = function() return player.astra end
	player.addExperience = player.addexp
	player.sendTextMessage = function(_, _, text) messages[#messages + 1] = text end
	rows, sent, messages, queries, week = {}, {}, {}, {}, "2026-12-20"
end

local function setMonsters(experience)
	local monsters = {}
	for raceId = 1, 9 do
		monsters[raceId] = { raceId = raceId, name = "rat", stars = 1, experience = experience, toKill = 1 }
	end
	CustomBestiary = { monstersByRaceId = monsters, getMonster = function(raceId) return monsters[raceId] end }
end
json = nil
dofile("data/lib/core/json.lua")

local function equal(got, expected, what)
	assert(got == expected, ("%s: got %s, expected %s"):format(what, tostring(got), tostring(expected)))
end
local function hasMessage(text)
	for _, message in ipairs(messages) do if message:find(text, 1, true) then return true end end
	return false
end

-- ---------------------------------------------------------------- Bounty
-- A Bounty whose base reward is `base` experience.
local function setBountyBase(base)
	for count = 50, 100 do
		local experience = math.ceil(base / 0.15 / count)
		if floor(experience * count * 0.15) == base then
			kills = count
			return setMonsters(experience)
		end
	end
	error("no monster for " .. base)
end
local function rewardInPacket()
	for i = #sent, 1, -1 do
		local packet = sent[i]
		if packet[1][2] == 0x53 and packet[2][2] == 0 then
			-- state, difficulty, race, name, outfit (6), kills, required, reward, points
			return packet[15][2], packet[16][2]
		end
	end
end
local function playBounty(newRates, relog)
	start(newRates)
	bounty.openBounty(player)
	local offer = json.decode(rows.player_bounty_tasks.creatures_list)[1].reward
	local shown = rewardInPacket()
	if relog then bounty.saveOnLogout(player) start(relog) end
	bounty.selectTask(player, 0)
	equal(rows.player_bounty_tasks.active_reward_exp, offer, "saved Bounty")
	if relog then bounty.saveOnLogout(player) start(relog) end
	assert(not bounty.claimReward(player), "claimed before the kills")
	for _ = 1, kills do bounty.onKill(player, 1) end
	assert(bounty.claimReward(player))
	assert(not bounty.claimReward(player), "claimed twice")
	equal(player.balance.exp, offer, "paid Bounty")
	return offer, shown
end

newPlayer() setBountyBase(20000)
equal(playBounty({}), 20000, "rate 1")
equal(player.balance.BountyPoints, floor(kills / 10), "points at rate 1")
assert(not hasMessage("The window shows"))

newPlayer() setBountyBase(20000)
local offer, shown = playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 5 })
equal(offer, 100000, "20000 x 5") equal(shown, 65535, "packet")
equal(player.balance.BountyPoints, floor(kills / 10), "points do not follow the experience rate")
assert(hasMessage("[Bounty Tasks] rat: the reward is 100000 experience. The window shows at most 65535."))
assert(hasMessage("+100000 exp"))

-- The offer keeps its value after a relog with other rates.
newPlayer() setBountyBase(20000)
equal(playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 5 }, { RATE_BOUNTY_TASK_EXPERIENCE = 2 }), 100000, "relog")

newPlayer() setBountyBase(65535)
offer, shown = playBounty({})
equal(offer, 65535, "65535") equal(shown, 65535, "packet") assert(not hasMessage("The window shows"))
newPlayer() setBountyBase(16384)
offer, shown = playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 4 })
equal(offer, 65536, "65536") equal(shown, 65535, "packet does not wrap") assert(hasMessage("the reward is 65536 experience"))
-- A base above the old limit is still cut before the rate.
newPlayer() setMonsters(1000000) kills = 100
equal(playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 2 }), 131070, "base limit")
newPlayer()
equal(playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 1e30 }), 0xFFFFFFFF, "very high rate")

newPlayer() setBountyBase(20000)
playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 0, RATE_BOUNTY_TASK_POINTS = 2.5 })
equal(player.balance.exp, 0, "rate 0") equal(player.balance.BountyPoints, floor(floor(kills / 10) * 2.5), "points x 2.5")

-- A client without the Task Board gets no packet.
newPlayer() player.astra = false setBountyBase(20000)
equal(playBounty({ RATE_BOUNTY_TASK_EXPERIENCE = 5 }), 100000, "other client") equal(#sent, 0, "packets")
assert(hasMessage("the reward is 100000 experience"))

-- ---------------------------------------------------------------- Weekly
setMonsters(10) kills = 60
local function completeWeekly(killTasks, deliveries)
	for raceId = 1, killTasks do for _ = 1, kills do weekly.onKill(player, raceId) end end
	for index = 0, deliveries - 1 do assert(weekly.deliverTask(player, index)) end
	assert(deliveries == 0 or not weekly.deliverTask(player, 0), "delivered twice")
end
local function closeWeek()
	weekly.saveOnLogout(player)
	week = "2026-12-27"
	weekly.checkRewardsOnLogin(player)
	weekly.checkRewardsOnLogin(player)
end
local function multiplier(count) return count >= 17 and 8 or count >= 13 and 5 or count >= 9 and 3 or count >= 5 and 2 or 1 end

for _, test in ipairs({
	{ rates = {}, kill = 1, delivery = 1, points = 1, seals = 1 },
	{ rates = { RATE_WEEKLY_KILL_TASK_EXPERIENCE = 10, RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE = 2.5 }, kill = 10, delivery = 2.5,
		points = 1, seals = 1 },
	{ rates = { RATE_WEEKLY_TASK_POINTS = 1.5, RATE_WEEKLY_TASK_SOULSEALS = 0 }, kill = 1, delivery = 1, points = 1.5, seals = 0 },
	{ rates = { RATE_WEEKLY_TASK_POINTS = 0, RATE_WEEKLY_TASK_SOULSEALS = 3 }, kill = 1, delivery = 1, points = 0, seals = 3 },
	{ rates = { RATE_WEEKLY_KILL_TASK_EXPERIENCE = 0 }, kill = 0, delivery = 1, points = 1, seals = 1 },
}) do
	for _, count in ipairs({ { 0, 4 }, { 0, 5 }, { 2, 6 }, { 3, 6 }, { 3, 9, true }, { 4, 9, true }, { 7, 9, true }, { 8, 9, true } }) do
		newPlayer() player.expansion = count[3]
		start(test.rates)
		weekly.selectDifficulty(player, 0)
		completeWeekly(count[1], count[2])
		equal(player.balance.exp, count[1] * floor(250 * test.kill) + count[2] * floor(75 * test.delivery), "weekly experience")
		local total = count[1] + count[2]
		closeWeek()
		equal(player.balance.TaskHuntingPoints, floor((count[1] * 25 + count[2] * 75) * multiplier(total) * test.points), "points")
		equal(player.balance.SoulsealsPoints, total * test.seals, "soulseals")
	end
end

-- 1000 experience per kill task (Expert) x 10, and 500 x 2.5.
newPlayer() start({ RATE_WEEKLY_KILL_TASK_EXPERIENCE = 10, RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE = 2.5 })
weekly.selectDifficulty(player, 2)
equal(rows.player_weekly_tasks.kill_task_reward_exp, 10000, "1000 x 10")
equal(TaskBoard.scaleReward(500, "RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE"), 1250, "500 x 2.5")
-- 250 x 5 equals the old total of five tasks, which the loader divides.
for _, rate in ipairs({ 5, 8 }) do
	newPlayer() start({ RATE_WEEKLY_KILL_TASK_EXPERIENCE = rate, RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE = 6 })
	weekly.selectDifficulty(player, 0)
	weekly.saveOnLogout(player)
	equal(weekly.loadWeeklyData(1).killTaskRewardExp, 250 * rate, "relog")
	equal(weekly.loadWeeklyData(1).deliveryTaskRewardExp, 450, "relog")
end
-- A row from before that division is still corrected.
rows.player_weekly_tasks.kill_tasks = rows.player_weekly_tasks.kill_tasks:gsub('"expPerTask":1,?', ""):gsub(",}", "}")
rows.player_weekly_tasks.kill_task_reward_exp = 1250
start() equal(weekly.loadWeeklyData(1).killTaskRewardExp, 250, "old row")

-- A week finished at rate 1 is paid at rate 1.
newPlayer() start() weekly.selectDifficulty(player, 0) completeWeekly(0, 5)
weekly.saveOnLogout(player) start({ RATE_WEEKLY_TASK_POINTS = 10, RATE_WEEKLY_TASK_SOULSEALS = 10 }) closeWeek()
equal(player.balance.TaskHuntingPoints, 750, "pending points") equal(player.balance.SoulsealsPoints, 5, "pending soulseals")

-- Other rates change the pending total only when another task is finished.
newPlayer() start() weekly.selectDifficulty(player, 0) completeWeekly(0, 5)
rates = { RATE_WEEKLY_TASK_POINTS = 10 }
for _ = 1, kills - 1 do weekly.onKill(player, 1) end
weekly.saveOnLogout(player)
equal(rows.player_weekly_tasks.reward_hunting_points, 750, "unfinished task")
weekly.onKill(player, 1)
equal(rows.player_weekly_tasks.reward_hunting_points, 8000, "finished task")

-- The copy of a balance above 32 bits still fits its column.
player.balance.BountyPoints, player.balance.SoulsealsPoints = 2 ^ 33, 2 ^ 33
weekly.saveOnLogout(player) bounty.saveOnLogout(player)
equal(rows.player_weekly_tasks.soulseals_points, 0xFFFFFFFF, "soulseals copy")
equal(rows.player_bounty_tasks.bounty_points, 0xFFFFFFFF, "bounty copy")

-- ---------------------------------------------------------------- Hunting Tasks
local function getUpvalue(fn, name)
	for i = 1, 60 do
		local key, value = debug.getupvalue(fn, i)
		if key == name then return value end
	end
	error("no upvalue " .. name)
end
local onReceive
PacketHandler = function() return setmetatable({ register = function() end }, { __newindex = function(_, _, fn) onReceive = fn end }) end
local function hunt(rate, upgraded, eventRate, onSelected, onCompleted)
	newPlayer() setMonsters(10)
	start({ RATE_HUNTING_TASK_POINTS = rate })
	Game = { getBestiaryKills = function() return { upgraded and 1 or 0 } end }
	hunting.sendBasicData(player)
	player.balance.TaskHuntingPoints = 0
	local function act(action)
		local values = { 0, action, upgraded and 1 or 0 }
		local i = 0
		local function read() i = i + 1 return values[i] end
		onReceive(player, { len = function() return 5 end, tell = function() return 0 end, getByte = read, getU16 = function() return 1 end })
	end
	act(3)
	if onSelected then onSelected() end
	for _ = 1, 100 do hunting.onKill(player, 1) end
	if onCompleted then onCompleted() end
	Game.getEventMultiplier = function(key)
		assert(key == "double_task_points")
		return eventRate or 1
	end
	act(5) act(5)
	return player.balance.TaskHuntingPoints, getUpvalue(hunting.sendBasicData, "REWARD_DATA")
end
local points, normalTable = hunt(1)
equal(points, 10, "normal task") equal(hunt(1, true), 20, "upgraded task")
equal(normalTable[6].firstReward, 40, "base of 40")
local ratedPoints, ratedTable = hunt(1.5)
equal(ratedPoints, 15, "normal x 1.5") equal(hunt(1.5, true), 30, "upgraded x 1.5, once")
equal(ratedTable[6].firstReward, 60, "40 x 1.5") equal(ratedTable[6].secondReward, 120, "80 x 1.5")
for i, option in ipairs(normalTable) do
	equal(ratedTable[i].firstReward, floor(option.firstReward * 1.5), "table")
	equal(ratedTable[i].firstKills, option.firstKills, "kills do not change")
end
equal(hunt(0), 0, "rate 0")
equal(hunt(10000), 100000, "above the packet") assert(hasMessage("the reward is 100000 Task Hunting Points"))

rates = { A = 0.7, B = 1.1, C = 0.29, D = 0.9999999 }
equal(TaskBoard.scaleReward(5, "D"), 4, "0.9999999")
equal(TaskBoard.scaleReward(10, "A"), 7, "0.7") equal(TaskBoard.scaleReward(10, "B"), 11, "1.1")
equal(TaskBoard.scaleReward(100, "C"), 29, "0.29") equal(TaskBoard.scaleReward(3, "A"), 2, "rounds down")

if arg[1] then -- the statements, to run on a real database
	newPlayer() setMonsters(1000000) kills = 100
	start({ RATE_BOUNTY_TASK_EXPERIENCE = 1e30, RATE_WEEKLY_KILL_TASK_EXPERIENCE = 1e30, RATE_WEEKLY_TASK_POINTS = 1e30 })
	bounty.openBounty(player) bounty.selectTask(player, 0) weekly.selectDifficulty(player, 0) completeWeekly(0, 1)
	local file = assert(io.open(arg[1], "w"))
	file:write(table.concat(queries, ";\n"), ";\n")
	file:close()
end
equal(hunt(1.5, true, 3), 90, "event at claim time, upgraded task")
newPlayer() setBountyBase(20000)
equal(playBounty({}), 20000, "event leaves bounty XP alone")
equal(player.balance.BountyPoints, floor(kills / 10) * 3, "event bounty points")
newPlayer() start() weekly.selectDifficulty(player, 0) completeWeekly(0, 5)
weekly.saveOnLogout(player)
equal(rows.player_weekly_tasks.reward_hunting_points, 750, "no temporary rate in database")
closeWeek()
equal(player.balance.TaskHuntingPoints, 2250, "event weekly points")
equal(player.balance.SoulsealsPoints, 5, "no event soulseals")
equal(hunt(1), 10, "normal after event")
-- Stay online across event boundaries. Check the actual 0xBA wire fields.
local rate, scans = 1, 0
Game.getPlayers = function()
	scans = scans + 1
	return { player, { getId = function() return 2 end } }
end
Game.getEventMultiplier = function() return rate end
start()
sent = {}
assert(hunting.sendBasicData(player))
local base = sent[1]
local first = 4 + base[2][2] * 2
local function checkRewards(packet, multiplier)
	equal(packet[1][2], 0xBA, "reward table opcode")
	for i = first, #base - 9, 6 do
		equal(packet[i + 3][2], base[i + 3][2] * multiplier, "normal preview")
		equal(packet[i + 5][2], base[i + 5][2] * multiplier, "upgraded preview")
	end
end
assert(refresh.onThink())
equal(scans, 0, "no player scan at steady rate")
rate = 2
assert(refresh.onThink())
equal(#sent, 2, "refresh online compatible clients only")
checkRewards(sent[2], 2)
rate = 3
assert(hunting.sendSlotData(player, 0))
checkRewards(sent[3], 3)
equal(sent[4][1][2], 0xBB, "table before slot")
assert(refresh.onThink())
equal(#sent, 4, "no duplicate after early slot")
rate = 1
assert(refresh.onThink())
checkRewards(sent[5], 1)
assert(refresh.onThink())
equal(#sent, 5, "no duplicate on idle tick")
-- A completed bounty gets no kill updates. Both boards must still refresh.
newPlayer() setBountyBase(20000)
start()
assert(hunting.sendBasicData(player))
bounty.openBounty(player)
bounty.selectTask(player, 0)
for _ = 1, kills do bounty.onKill(player, 1) end
weekly.selectDifficulty(player, 0)
completeWeekly(0, 5)
local function weeklyPreview()
	for i = #sent, 1, -1 do
		local packet = sent[i]
		if packet[1][2] == 0x53 and packet[2][2] == 1 then return packet[#packet - 6][2] end
	end
end
local _, bountyBase = rewardInPacket()
local weeklyBase = weeklyPreview()
assert(bountyBase > 0 and weeklyBase > 0)
for _, multiplier in ipairs({2, 3, 1}) do
	sent = {}
	rate = multiplier
	assert(refresh.onThink())
	local _, bountyShown = rewardInPacket()
	equal(bountyShown, bountyBase * rate, "completed bounty preview")
	equal(weeklyPreview(), weeklyBase * rate, "weekly preview")
	local count = #sent
	assert(refresh.onThink())
	equal(#sent, count, "no duplicate board previews")
end
assert(bounty.claimReward(player))
equal(player.balance.BountyPoints, bountyBase, "claim after event")
weekly.saveOnLogout(player)
equal(rows.player_weekly_tasks.reward_hunting_points, weeklyBase, "base weekly reward persisted")
-- A 40,000-point selection fits until a calendar bonus starts.
local function changeRate(multiplier, early)
	messages, sent = {}, {}
	Game.getEventMultiplier = function() return multiplier end
	Game.getPlayers = function() return { player } end
	if early then assert(hunting.sendSlotData(player, 0)) end
	assert(refresh.onThink())
	equal(sent[1][1][2], 0xBA, "rate refresh")
	equal(sent[1][first + 3][2], 65535, "U16 preview stays capped")
	assert(hasMessage("the reward is " .. 40000 * multiplier .. " Task Hunting Points"))
	assert(hunting.sendSlotData(player, 0))
	assert(refresh.onThink())
	equal(#messages, 1, "only one exact reward notice per rate change")
end
equal(hunt(4000, false, 3, function() changeRate(2, false) end, function() changeRate(3, true) end),
	120000, "exact claim after periodic and early refreshes")
print("PASS: task reward rates")

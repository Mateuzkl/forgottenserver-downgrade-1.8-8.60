-- The loyalty category of the highscores: packet, "my rank" and nothing new while it is off.
-- With LOYALTY_TEST_MYSQL (a mysql client command for a disposable database that has the
-- schema) the same script also runs its SQL for real.
local root = arg[1] or "."
local loyaltyEnabled, multiWorld = true, false
local handler, answers, queries, packet = nil, {}, {}, nil

configKeys = {MULTI_WORLD_ENABLED = 1, WORLD_ID = 2, SERVER_NAME = 3, LOYALTY_SYSTEM_ENABLED = 4}
configManager = {
	getBoolean = function(key)
		if key == configKeys.LOYALTY_SYSTEM_ENABLED then return loyaltyEnabled end
		return key == configKeys.MULTI_WORLD_ENABLED and multiWorld
	end,
	getNumber = function() return 1 end,
	getString = function() return "Forgotten" end,
}
Game = {
	getWorldName = function() return "Forgotten" end,
	getLoyaltyStatus = function(points) return {title = points >= 100 and "Sentinel" or points >= 50 and "Scout" or ""} end,
}
NetworkGuard = {
	readByte = function(msg) return table.remove(msg, 1) end,
	readU16 = function(msg) return table.remove(msg, 1) end,
	readU32 = function(msg) return table.remove(msg, 1) end,
	readString = function(msg) return table.remove(msg, 1) end,
}
function PacketHandler() handler = {register = function() end}; return handler end
function NetworkMessage()
	packet = {}
	local add = function(_, value) packet[#packet + 1] = value end
	return {addByte = add, addU16 = add, addU32 = add, addU64 = add, addString = add, sendToPlayer = function() return true end}
end

local query = function(sql)
	queries[#queries + 1] = sql
	return table.remove(answers, 1) or false
end
db = {storeQuery = function(sql) return query(sql) end}
result = {
	getDataInt = function(rows, column) return math.floor(tonumber(rows[rows.at or 1][column])) end,
	getDataLong = function(rows, column) return math.floor(tonumber(rows[rows.at or 1][column])) end,
	getDataString = function(rows, column) return rows[rows.at or 1][column] end,
	next = function(rows) rows.at = (rows.at or 1) + 1; return rows[rows.at] ~= nil end,
	free = function() end,
}

assert(loadfile(root .. "/data/scripts/network/highscores.lua"))()

local player = {
	isUsingAstraClient = function() return true end,
	getGuid = function() return 11 end,
	getAccountId = function() return 5 end,
}
local ALL = 0xFFFFFFFF

local function ask(requestType, category, vocation, page, perPage)
	queries, packet = {}, nil
	local msg = {requestType, category, vocation, "", 0, 0}
	if requestType == 0 then msg[#msg + 1] = page end
	msg[#msg + 1] = perPage or 5
	handler.onReceive(player, msg)

	-- Back to fields, in the order the client reads them.
	local at = 0
	local function take() at = at + 1; return packet[at] end
	local out = {categories = {}, rows = {}}
	assert(take() == 0xB1 and take() == 0 and take() == 1)
	take(); take(); take(); take()
	for _ = 1, take() do take(); take() end
	take()
	for _ = 1, take() do local id = take(); out.categories[id] = take() end
	out.category, out.page, out.pages = take(), take(), take()
	for i = 1, take() do
		out.rows[i] = {rank = take(), name = take(), title = take(), vocation = take(), world = take(), level = take(),
			own = take(), points = take()}
	end
	assert(take() == 0xFF)
	out.titleColumn = take()
	take(); take()
	assert(at == #packet, "packet has another size")
	return out
end

-- Every category id and name that existed stays the same.
local old = {[0] = "Experience Points", "Fist Fighting", "Club Fighting", "Sword Fighting", "Axe Fighting",
	"Distance Fighting", "Shielding", "Fishing", "Magic Level"}
local function row(rank, id, account, points)
	return {id = id, name = "P" .. id, level = 50, vocation = 4, points = points, rank = rank, account_id = account}
end

answers = {{{total = 6}}, {{rank = 6}}, {row(6, 10, 5, 100)}}
local shown = ask(1, 9, ALL)
assert(shown.category == 9 and shown.categories[9] == "Loyalty Points" and shown.titleColumn == 1)
for id, name in pairs(old) do assert(shown.categories[id] == name) end
assert(shown.page == 2 and shown.pages == 2 and #shown.rows == 1)
-- The account is highlighted through another of its characters.
assert(shown.rows[1].own == 1 and shown.rows[1].title == "Sentinel" and shown.rows[1].points == 100)

answers = {{{total = 1}}, {row(1, 11, 5, 900)}}
shown = ask(0, 0, ALL, 1)
assert(shown.titleColumn == 0 and shown.rows[1].title == "" and shown.rows[1].own == 1)

loyaltyEnabled = false
answers = {{{total = 1}}, {row(1, 11, 5, 900)}}
shown = ask(0, 9, ALL, 1)
assert(shown.category == 0 and shown.categories[9] == nil and shown.titleColumn == 0)
for _, sql in ipairs(queries) do assert(not sql:find("loyalty")) end
loyaltyEnabled = true

local mysql = os.getenv("LOYALTY_TEST_MYSQL")
if not mysql then
	print("loyalty ranking packet ok (SQL not run: LOYALTY_TEST_MYSQL is not set)")
	return
end

local function execute(sql)
	local name = os.tmpname()
	local file = assert(io.open(name, "w"))
	file:write(sql)
	file:close()
	local pipe = assert(io.popen(mysql .. " --batch < " .. name))
	local rows, columns = {}, nil
	for line in pipe:lines() do
		local values = {}
		for value in (line .. "\t"):gmatch("(.-)\t") do values[#values + 1] = value end
		if not columns then
			columns = values
		else
			local entry = {}
			for i, column in ipairs(columns) do entry[column] = values[i] end
			rows[#rows + 1] = entry
		end
	end
	assert(pipe:close(), "SQL failed: " .. sql)
	os.remove(name)
	return rows
end
query = function(sql)
	local rows = execute(sql)
	return #rows > 0 and rows or false
end

-- account: points; characters: id, vocation, level, experience, world, deletion, group
local accounts = {
	{930001, 500, {{930010, 4, 100, 10, 1, 0, 1}, {930011, 2, 100, 20, 1, 0, 1}, {930012, 1, 300, 0, 2, 0, 1}}},
	{930002, 500, {{930020, 4, 100, 20, 1, 0, 1}, {930021, 8, 200, 0, 1, 1700000000, 1}, {930022, 8, 200, 0, 1, 0, 6}}},
	{930003, 60, {{930030, 4, 80, 0, 1, 0, 1}, {930031, 4, 80, 0, 1, 0, 1}}},
	{930004, 0, {{930040, 4, 900, 0, 1, 0, 1}}},
	{930005, 700, {{930050, 4, 900, 0, 2, 0, 1}}},
	{930006, 40, {{930060, 2, 30, 0, 1, 0, 1}}},
}
local setup = {"DELETE FROM players WHERE id BETWEEN 930000 AND 939999; DELETE FROM accounts WHERE id BETWEEN 930000 AND 939999;",
	"INSERT IGNORE INTO worlds (id, name) VALUES (2, 'Loyalty Ranking');"}
for _, account in ipairs(accounts) do
	setup[#setup + 1] = string.format("INSERT INTO accounts (id, name, password, loyalty_points) VALUES (%d, 'rank %d', '', %d);",
		account[1], account[1], account[2])
	for _, c in ipairs(account[3]) do
		setup[#setup + 1] = string.format("INSERT INTO players (id, name, account_id, vocation, level, experience, world_id, deletion, group_id, town_id) " ..
			"VALUES (%d, 'Rank %d', %d, %d, %d, %d, %d, %d, %d, 1);", c[1], c[1], account[1], c[2], c[3], c[4], c[5], c[6], c[7])
	end
end
execute(table.concat(setup, "\n"))

local function ids(category, vocation, page, perPage)
	local answer = ask(0, category, vocation, page, perPage)
	local list = {}
	for i, entry in ipairs(answer.rows) do list[i] = entry.name:match("%d+") end
	return table.concat(list, " "), answer
end
local ok, failure = pcall(function()
	multiWorld = true
	-- One row per account; equal points go to the higher level, then experience, then lower id.
	-- No character of world 2, deleted or staff.
	local list, answer = ids(9, ALL, 1, 30)
	assert(list == "930011 930020 930030 930060", list)
	assert(answer.pages == 1 and answer.rows[1].rank == 1 and answer.rows[4].rank == 4)
	-- The vocation filter applies before the character is chosen.
	assert(ids(9, 1, 1, 30) == "930020 930010 930030", ids(9, 1, 1, 30))
	assert(ids(9, 4, 1, 30) == "930011 930060", ids(9, 4, 1, 30))
	assert(ids(9, 3, 1, 30) == "")
	-- Pages do not repeat or lose anyone.
	list, answer = ids(9, ALL, 2, 5)
	assert(answer.page == 1 and answer.pages == 1)
	-- My rank with a character that is not the one shown.
	player.getGuid = function() return 930010 end
	player.getAccountId = function() return 930001 end
	answer = ask(1, 9, ALL)
	assert(answer.rows[1].own == 1 and answer.rows[1].name == "Rank 930011" and answer.rows[2].own == 0)
	-- All worlds of a single-world server.
	multiWorld = false
	assert(ids(9, ALL, 1, 30) == "930050 930012 930020 930030 930060", ids(9, ALL, 1, 30))
end)
execute("DELETE FROM players WHERE id BETWEEN 930000 AND 939999; DELETE FROM accounts WHERE id BETWEEN 930000 AND 939999; " ..
	"DELETE FROM worlds WHERE name = 'Loyalty Ranking';")
assert(ok, failure)
print("loyalty ranking packet and SQL ok")

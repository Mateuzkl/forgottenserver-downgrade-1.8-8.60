-- Load test in the city. "/citymonsters 5000" spreads monsters around the temple
-- of your town, "/citymonsters off" removes them, a restart removes them too.
local MAX_MONSTERS, BATCH = 5000, 50
local RINGS, MAX_RADIUS = 1, 250
local NAMES = {"Demon", "Dragon Lord", "Hydra", "Behemoth", "Warlock"}

CityMonsters = CityMonsters or {ids = {}, run = 0}

-- Looks for free ground in rings around the center, a few rings per turn so the
-- game never freezes, and hands the positions to done().
local function findTiles(run, center, wanted, done)
	local found = {}
	local function try(x, y)
		local tile = x > 0 and y > 0 and Tile(x, y, center.z)
		if tile and tile:getGround() and not tile:getHouse() and tile:getCreatureCount() == 0 and
			not tile:hasFlag(TILESTATE_PROTECTIONZONE) and not tile:hasFlag(TILESTATE_FLOORCHANGE) and
			not tile:hasProperty(CONST_PROP_BLOCKSOLID) and not tile:hasProperty(CONST_PROP_BLOCKPATH) then
			found[#found + 1] = Position(x, y, center.z)
		end
	end
	local function search(first)
		if run ~= CityMonsters.run then return end
		local last = math.min(first + RINGS - 1, MAX_RADIUS)
		for radius = first, last do
			for x = center.x - radius, center.x + radius do
				try(x, center.y - radius)
				try(x, center.y + radius)
			end
			for y = center.y - radius + 1, center.y + radius - 1 do
				try(center.x - radius, y)
				try(center.x + radius, y)
			end
		end
		if #found < wanted and last < MAX_RADIUS then
			addEvent(search, 50, last + 1)
		else
			done(found)
		end
	end
	search(1)
end

function CityMonsters.start(wanted, center, report)
	CityMonsters.run = CityMonsters.run + 1
	local run, made, places = CityMonsters.run, 0, {}
	local function batch(first)
		if run ~= CityMonsters.run then return end
		local last = math.min(first + BATCH - 1, #places)
		for i = first, last do
			local monster = Game.createMonster(NAMES[i % #NAMES + 1], places[i], false, false, CONST_ME_NONE)
			if monster then
				monster:setDropLoot(false)
				CityMonsters.ids[#CityMonsters.ids + 1] = monster:getId()
				made = made + 1
			end
		end
		if last < #places then
			addEvent(batch, 100, last + 1)
		else
			report(string.format("[City monsters] %d of %d placed.", made, wanted))
		end
	end
	-- Leave two free tiles for each monster, or none of them could walk.
	findTiles(run, center, wanted * 3, function(tiles)
		local count = math.min(wanted, #tiles)
		for i = 1, count do
			places[i] = tiles[math.floor((i - 1) * #tiles / count) + 1]
		end
		batch(1)
	end)
end

function CityMonsters.stop(report)
	CityMonsters.run = CityMonsters.run + 1
	local ids, removed = CityMonsters.ids, 0
	CityMonsters.ids = {}
	local function batch(first)
		for i = first, math.min(first + BATCH - 1, #ids) do
			local monster = Monster(ids[i])
			if monster then
				monster:remove()
				removed = removed + 1
			end
		end
		if first + BATCH <= #ids then
			addEvent(batch, 100, first + BATCH)
		else
			report(string.format("[City monsters] %d removed.", removed))
		end
	end
	batch(1)
end

local command = TalkAction("/citymonsters")

function command.onSay(player, words, param)
	local playerId = player:getId()
	local function report(text)
		logInfo(text)
		local target = Player(playerId)
		if target then target:sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, text) end
	end

	local wanted = tonumber(param)
	if param == "off" then
		CityMonsters.stop(report)
	elseif #CityMonsters.ids > 0 then
		player:sendCancelMessage("The city monsters are already there. Use /citymonsters off first.")
	elseif wanted and wanted >= 1 and wanted <= MAX_MONSTERS then
		CityMonsters.start(math.floor(wanted), player:getTown():getTemplePosition(), report)
	else
		player:sendCancelMessage("Use /citymonsters 1-" .. MAX_MONSTERS .. " or /citymonsters off.")
	end
	return false
end

command:separator(" ")
command:accountType(6)
command:access(true)
command:register()

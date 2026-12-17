-- Load scenario. run_load.sh copies it into the throwaway run datapack; never install it on a real server.
-- Bots (Loadbot*) are moved to a random walkable non-PZ tile around the temple
-- on login and never die; LOAD_MONSTERS monsters are spawned in the same area,
-- so monsters target, chase and attack the bots.
local MONSTERS = tonumber(os.getenv("LOAD_MONSTERS") or "1000")
local RADIUS = tonumber(os.getenv("LOAD_RADIUS") or "60")
local names = {"Rat", "Cave Rat", "Rotworm", "Troll", "Orc", "Wolf", "Spider", "Bug", "Snake", "Orc Spearman"}
local spots = {}

local function collectSpots()
	local town = Town(1)
	local center = town and town:getTemplePosition() or Position(1000, 1000, 7)
	for dx = -RADIUS, RADIUS do
		for dy = -RADIUS, RADIUS do
			local p = Position(center.x + dx, center.y + dy, center.z)
			local t = Tile(p)
			if t and t:getGround() and not t:hasFlag(TILESTATE_PROTECTIONZONE) and
				not t:hasProperty(CONST_PROP_BLOCKSOLID) and not t:hasProperty(CONST_PROP_BLOCKPATH) then
				spots[#spots + 1] = p
			end
		end
	end
	return center
end

local startup = GlobalEvent("zzLoadTestStartup")
function startup.onStartup()
	math.randomseed(4242)
	local center = collectSpots()
	local made = 0
	for _ = 1, MONSTERS do
		for _ = 1, 20 do
			local m = Game.createMonster(names[math.random(#names)], spots[math.random(#spots)], true, true)
			if m then made = made + 1; break end
		end
	end
	print(string.format(">> [load] center=%d,%d,%d spots=%d monsters=%d", center.x, center.y, center.z, #spots, made))
	return true
end
startup:register()

local login = CreatureEvent("zzLoadTestLogin")
function login.onLogin(player)
	if not player:getName():find("^Loadbot") then return true end
	player:registerEvent("zzLoadTestDeath")
	if #spots > 0 then
		player:teleportTo(spots[math.random(#spots)], true)
	end
	return true
end
login:register()

local death = CreatureEvent("zzLoadTestDeath")
function death.onPrepareDeath(player)
	player:addHealth(player:getMaxHealth())
	return false
end
death:register()

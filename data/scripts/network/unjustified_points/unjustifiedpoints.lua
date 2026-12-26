-- 0x2F is built by the engine, with the same counts that decide the skull.
local OPCODE_UNJUSTIFIED_REQUEST = 0x2E

local ACTION_REFRESH = 1
local REFRESH_INTERVAL = 30000

local handler = PacketHandler(OPCODE_UNJUSTIFIED_REQUEST)

function handler.onReceive(player, msg)
	if not player:isUsingOtClient() then
		return true
	end
	if not NetworkGuard.cooldown(player, "unjustified-points", 1000) then
		return true
	end

	if NetworkGuard.readByte(msg) == ACTION_REFRESH then
		player:sendUnjustifiedPoints()
	end
	return true
end

handler:register()

local updater = GlobalEvent("CustomUnjustifiedPointsUpdater")

function updater.onThink(interval)
	for _, player in ipairs(Game.getPlayers()) do
		player:sendUnjustifiedPoints()
	end
	return true
end

updater:interval(REFRESH_INTERVAL)
updater:register()

CustomUnjustifiedPoints = {
	send = function(player)
		return player:sendUnjustifiedPoints()
	end
}

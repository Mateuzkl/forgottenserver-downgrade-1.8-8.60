local login = CreatureEvent("LoyaltyLogin")

function login.onLogin(player)
	local percent = player:getLoyaltyPercent()
	if percent > 0 then
		player:sendTextMessage(MESSAGE_STATUS_DEFAULT, string.format(
			"Due to your long-term loyalty to %s, you currently benefit from a %d%% bonus on all of your skills.",
			Game.getWorldName(), percent))
	end
	return true
end

login:register()

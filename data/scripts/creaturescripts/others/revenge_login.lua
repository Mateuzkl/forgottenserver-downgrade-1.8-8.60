-- Only the custom client shows the orange skull, so every client gets the list as text.
local revengeLogin = CreatureEvent("RevengeLogin")

function revengeLogin.onLogin(player)
	for _, line in ipairs(UnjustifiedKills.getRevengeLines(player)) do
		player:sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, line)
	end
	return true
end

revengeLogin:register()

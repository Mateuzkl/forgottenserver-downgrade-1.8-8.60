local talkaction = TalkAction("!loyalty")

function talkaction.onSay(player, words, param)
	if not configManager.getBoolean(configKeys.LOYALTY_SYSTEM_ENABLED) then return true end

	local points = player:getLoyaltyPoints()
	local status = Game.getLoyaltyStatus(points)
	local lines = {
		"Loyalty points: " .. points,
		"Title: " .. (status.title ~= "" and status.title or "none"),
		"Skill bonus: " .. status.percent .. "%"
	}
	if status.nextTitle ~= "" then
		lines[#lines + 1] = string.format("Next title: %s in %d points", status.nextTitle, status.nextTitlePoints - points)
	else
		lines[#lines + 1] = "You have the highest title."
	end
	if status.nextPercentPoints > 0 then
		lines[#lines + 1] = string.format("Next bonus: %d%% in %d points", status.nextPercent, status.nextPercentPoints - points)
	elseif status.percent > 0 then
		lines[#lines + 1] = "You have the highest bonus."
	end
	player:sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, table.concat(lines, "\n"))
	return false
end

talkaction:register()

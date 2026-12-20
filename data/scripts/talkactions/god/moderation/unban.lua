local talkaction = TalkAction("/unban")

function talkaction.onSay(player, words, param)
	local resultId = db.storeQuery(
		                 "SELECT `account_id`, `lastip` FROM `players` WHERE `name` = " ..
			                 db.escapeString(param) .. MultiWorld.sqlFilter())
	if resultId == false then return false end

	db.asyncQuery("DELETE FROM `account_bans` WHERE `account_id` = " ..
		              result.getNumber(resultId, "account_id"))
	db.asyncQuery("DELETE FROM `ip_bans` WHERE `ip` = " ..
		              result.getNumber(resultId, "lastip"))
	result.free(resultId)
	player:sendTextMessage(MESSAGE_EVENT_ADVANCE, param .. " has been unbanned.")
	return false
end

talkaction:separator(" ")
talkaction:accountType(6)
talkaction:access(true)
talkaction:register()


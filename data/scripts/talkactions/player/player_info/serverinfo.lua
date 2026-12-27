local talkaction = TalkAction("!serverinfo")

local fmt = string.format

-- The levels added by loyalty do not count for training.
local function skillRate(player, skill)
	return Game.getSkillStage(math.max(0, player:getSkillLevel(skill) - player:getLoyaltySkillBonus(skill)))
end

function talkaction.onSay(player, words, param)

	local desc = {"Server Info:\n"}

	-- Global Rates
	desc[#desc + 1] = fmt("Exp rate: %s", Game.getExperienceStage(player:getLevel()))
	desc[#desc + 1] = fmt("Fist rate: %s", skillRate(player, SKILL_FIST))
	desc[#desc + 1] = fmt("Club rate: %s", skillRate(player, SKILL_CLUB))
	desc[#desc + 1] = fmt("Sword rate: %s", skillRate(player, SKILL_SWORD))
	desc[#desc + 1] = fmt("Axe rate: %s", skillRate(player, SKILL_AXE))
	desc[#desc + 1] = fmt("Distance rate: %s", skillRate(player, SKILL_DISTANCE))
	desc[#desc + 1] = fmt("Shield rate: %s", skillRate(player, SKILL_SHIELD))
	desc[#desc + 1] = fmt("Fishing rate: %s", skillRate(player, SKILL_FISHING))
	desc[#desc + 1] = fmt("Magic rate: %s", Game.getMagicLevelStage(math.max(0, player:getMagicLevel() - player:getLoyaltyMagicBonus())))
	desc[#desc + 1] = fmt("Loot rate: %s", configManager.getNumber(configKeys.RATE_LOOT))
	if Game.getEventMultiplier then
		for _, event in ipairs({
			{"double_xp", "XP"}, {"double_loot", "Loot rolls"}, {"double_skill", "Skills and magic"},
			{"rapid_respawn", "Respawn"}, {"double_bestiary", "Bestiary"}, {"double_bosstiary", "Bosstiary"},
			{"double_weapon_proficiency", "Weapon proficiency"}, {"double_task_points", "Task points"}
		}) do
			local rate = Game.getEventMultiplier(event[1])
			if rate > 1 then
				desc[#desc + 1] = fmt("Event - %s: x%d", event[2], rate)
			end
		end
	end

	-- Player Rates
	desc[#desc + 1] = fmt("XP rate base: %+d%%", player:getExperienceRate(ExperienceRateType.BASE) - 100)
	desc[#desc + 1] = fmt("XP rate low level: %+d%%", player:getExperienceRate(ExperienceRateType.LOW_LEVEL) - 100)
	desc[#desc + 1] = fmt("XP rate bonus: %+d%%", player:getExperienceRate(ExperienceRateType.BONUS) - 100)
	desc[#desc + 1] = fmt("XP rate stamina: %+d%%", player:getExperienceRate(ExperienceRateType.STAMINA) - 100)

	player:popupFYI(table.concat(desc, "\n"))
	return false
end

talkaction:register()


-- Damage bonus while standing within one square of where the spell was cast, by Wheel stage.
-- The position is checked once a second, so the bonus can last up to one second after leaving.
local DAMAGE_BONUS = { 8, 10, 12 }
local DURATION_SECONDS = 5
local CONDITION_SUBID = 268 -- spell id: does not replace other attribute conditions

local function empower(playerId, center, bonus, secondsLeft)
	local player = Player(playerId)
	if not player or secondsLeft <= 0 then
		return
	end

	local position = player:getPosition()
	if position.z == center.z and math.max(math.abs(position.x - center.x), math.abs(position.y - center.y)) <= 1 then
		local condition = Condition(CONDITION_ATTRIBUTES)
		condition:setParameter(CONDITION_PARAM_SUBID, CONDITION_SUBID)
		condition:setParameter(CONDITION_PARAM_TICKS, 1000)
		condition:setParameter(CONDITION_PARAM_BUFF_DAMAGEDEALT, 100 + bonus)
		player:addCondition(condition)
		center:sendMagicEffect(CONST_ME_DIVINE_EMPOWERMENT)
	end
	addEvent(empower, 1000, playerId, center, bonus, secondsLeft - 1)
end

local spell = Spell("instant")

function spell.onCastSpell(creature, var)
	if not creature or not creature:isPlayer() then
		return false
	end

	local grade = creature:revelationStageWOD("Divine Empowerment")
	if grade == 0 then
		creature:sendCancelMessage("You cannot cast this spell")
		creature:getPosition():sendMagicEffect(CONST_ME_POFF)
		return false
	end

	empower(creature:getId(), creature:getPosition(), DAMAGE_BONUS[math.min(grade, #DAMAGE_BONUS)], DURATION_SECONDS)
	return true
end

spell:group("support")
spell:id(268)
spell:name("Divine Empowerment")
spell:words("utevo grav san")
spell:level(300)
spell:mana(500)
spell:isPremium(true)
spell:range(7)
spell:isSelfTarget(true)
spell:isAggressive(false)
spell:cooldown(32 * 1000)
spell:groupCooldown(2 * 1000)

spell:vocation("paladin;true", "royal paladin;true")
spell:register()

-- Soul Prism: upgrades a soul core to a higher difficulty tier's monster.
-- Ported from Crystal Server.

-- Guard: only load if Soulpit system is enabled
if not configManager or not configManager.getBoolean or not configManager.getBoolean(configKeys.SOULPIT_SYSTEM_ENABLED) then
	return
end

if not SoulPit then
	dofile("data/lib/others/soulpit.lua")
end
if not SoulPit then
	return
end

local soulPrism = Action()

local function deliverTransformedCore(player, item, target, newCoreId, message)
	local targetId = target:getId()
	local added = player:addItem(newCoreId, 1)
	if not added then
		player:sendTextMessage(MESSAGE_INFO_DESCR, "You do not have enough room to receive the transformed soul core.")
		return false
	end

	if not target:remove(1) then
		added:remove(1)
		player:sendTextMessage(MESSAGE_INFO_DESCR, "Could not consume the target soul core.")
		return false
	end

	if not item:remove(1) then
		added:remove(1)
		local restored = player:addItem(targetId, 1)
		if not restored then
			local tile = Tile(player:getPosition())
			if tile then
				Game.createItem(targetId, 1, player:getPosition())
			end
			player:sendTextMessage(MESSAGE_INFO_DESCR, "Could not consume the soul prism. The soul core was placed on the ground.")
		else
			player:sendTextMessage(MESSAGE_INFO_DESCR, "Could not consume the soul prism.")
		end
		return false
	end

	player:getPosition():sendMagicEffect(CONST_ME_MAGIC_BLUE)
	player:sendTextMessage(MESSAGE_INFO_DESCR, message)
	return true
end

function soulPrism.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	if not player or not item or not target then
		return false
	end

	-- Item must be soul prism (ID 49164)
	if item:getId() ~= SoulPit.itemIds.soulPrism then
		return false
	end

	-- Target must be a soul core
	local targetName = target:getName()
	local monsterName = SoulPit.getSoulCoreMonster(targetName)
	if not monsterName then
		player:sendTextMessage(MESSAGE_INFO_DESCR, "You can only use the soul prism on a soul core.")
		return false
	end

	-- Get current monster's difficulty
	local monsterType = MonsterType(monsterName)
	if not monsterType then
		player:sendTextMessage(MESSAGE_INFO_DESCR, "This creature does not exist.")
		return false
	end

	local currentStars = SoulPit.getMonsterStars(monsterName)

	-- Get next difficulty level
	local targetStars = currentStars
	if currentStars < 6 then
		targetStars = currentStars + 1
	end

	-- Find the monsters of the target difficulty that have a soul core
	local candidates = {}
	if CustomBestiary and CustomBestiary.monstersByRaceId then
		for raceId, entry in pairs(CustomBestiary.monstersByRaceId) do
			if entry.stars == targetStars and entry.name then
				local coreId = ItemType(entry.name:lower() .. " soul core"):getId()
				if coreId ~= 0 then
					candidates[#candidates + 1] = { name = entry.name, coreId = coreId }
				end
			end
		end
	end

	if #candidates == 0 then
		player:sendTextMessage(MESSAGE_INFO_DESCR, "No creatures found at the next difficulty tier.")
		return false
	end

	-- Rolled only once the upgrade is possible: a refused use costs nothing and could be repeated
	-- Ominous soul core chance (2%)
	if math.random(100) <= SoulPit.SoulCoresConfiguration.chanceToGetOminousSoulCore then
		return deliverTransformedCore(
			player,
			item,
			target,
			SoulPit.itemIds.ominousSoulCore,
			"You have received an Ominous Soul Core!"
		)
	end

	local chosen = candidates[math.random(#candidates)]
	return deliverTransformedCore(
		player,
		item,
		target,
		chosen.coreId,
		"Soul Prism used successfully! The soul core has been transformed into " .. chosen.name .. "."
	)
end

soulPrism:id(SoulPit.itemIds.soulPrism)
soulPrism:register()

-- Custom Cyclopedia PacketHandler
-- Client sends 0x39, 0x3A, 0x3B, 0x3E and 0x3F. Server responds through 0x39 with a response byte.

local function isBestiaryEnabled()
	return configManager and configManager.getBoolean and configKeys
		and configManager.getBoolean(configKeys.BESTIARY_SYSTEM_ENABLED)
end

if not isBestiaryEnabled() or not CustomBestiary then
	return
end

local OPCODE_CYCLOPEDIA_INFO = 0x39
local OPCODE_CYCLOPEDIA_CATEGORY = 0x3A
local OPCODE_CYCLOPEDIA_MONSTER = 0x3B
local OPCODE_CYCLOPEDIA_CHARM = 0x3E
local OPCODE_CYCLOPEDIA_TRACKER = 0x3F
local OPCODE_CYCLOPEDIA_SEND = 0x39

local RESP_MESSAGE = 0x00
local RESP_BESTIARY_DATA = 0x01
local RESP_BESTIARY_OVERVIEW = 0x02
local RESP_BESTIARY_MONSTER = 0x03
local RESP_TRACKER = 0x05
local RESP_BESTIARY_PROGRESS = 0x06

local MAX_TRACKER_SLOTS = 5
local BESTIARY_SEARCH_PREFIX = "__search__:"
local MAX_CYCLOPEDIA_CLASS_LENGTH = 80

local killCache = {}
local charmCache = {}
local trackerCache = {}
local earnedPointsCache = {}
local charmByRaceCache = {}
local finishedCache = {}
local charmPointsCache = {}
local minorResourcesCache = {}
local rebuildEarnedPoints

local function supportsCustomNetwork(player)
	return player and player.isUsingOtClient and player:isUsingOtClient()
end

local function logError(message)
	if logger and logger.error then
		logger.error(message)
	else
		print(message)
	end
end

local function clamp(value, minValue, maxValue)
	value = tonumber(value) or minValue
	if value < minValue then
		return minValue
	end
	if value > maxValue then
		return maxValue
	end
	return value
end

local function trimText(text)
	return tostring(text or ""):gsub("^%s*(.-)%s*$", "%1")
end

-- Compatibility fallback: the authoritative table definitions are now in
-- schema.sql and migration 64. This function is kept for installations that
-- have not yet run the migration. All statements use CREATE TABLE IF NOT
-- EXISTS and are harmless when the tables already exist.
local function ensureTables()
	if not isBestiaryEnabled() then
		return false
	end

	if not db.query([[
		CREATE TABLE IF NOT EXISTS `player_bestiary_kills` (
			`player_id` INT NOT NULL,
			`raceid` SMALLINT UNSIGNED NOT NULL,
			`kills` INT UNSIGNED NOT NULL DEFAULT 0,
			PRIMARY KEY (`player_id`, `raceid`),
			CONSTRAINT `fk_player_bestiary_kills_player`
				FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
		) ENGINE=InnoDB DEFAULT CHARACTER SET=utf8mb4
	]]) then
		return false
	end

	if not db.query([[
		CREATE TABLE IF NOT EXISTS `player_bestiary_charms` (
			`player_id` INT NOT NULL,
			`charm_id` TINYINT UNSIGNED NOT NULL,
			`unlocked` TINYINT UNSIGNED NOT NULL DEFAULT 0,
			`raceid` SMALLINT UNSIGNED NOT NULL DEFAULT 0,
			PRIMARY KEY (`player_id`, `charm_id`),
			KEY `idx_player_bestiary_charms_race` (`player_id`, `raceid`),
			CONSTRAINT `fk_player_bestiary_charms_player`
				FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
		) ENGINE=InnoDB DEFAULT CHARACTER SET=utf8mb4
	]]) then
		return false
	end

	if not db.query([[
		CREATE TABLE IF NOT EXISTS `player_bestiary_resources` (
			`player_id` INT NOT NULL,
			`minor_charm_echoes` INT UNSIGNED NOT NULL DEFAULT 0,
			`max_minor_charm_echoes` INT UNSIGNED NOT NULL DEFAULT 0,
			PRIMARY KEY (`player_id`),
			CONSTRAINT `fk_player_bestiary_resources_player`
				FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
		) ENGINE=InnoDB DEFAULT CHARACTER SET=utf8mb4
	]]) then
		return false
	end

	if not db.query([[
		CREATE TABLE IF NOT EXISTS `player_bestiary_tracker` (
			`player_id` INT NOT NULL,
			`raceid` SMALLINT UNSIGNED NOT NULL,
			`slot` TINYINT UNSIGNED NOT NULL DEFAULT 0,
			PRIMARY KEY (`player_id`, `raceid`),
			KEY `idx_player_bestiary_tracker_slot` (`player_id`, `slot`),
			CONSTRAINT `fk_player_bestiary_tracker_player`
				FOREIGN KEY (`player_id`) REFERENCES `players` (`id`) ON DELETE CASCADE
		) ENGINE=InnoDB DEFAULT CHARACTER SET=utf8mb4
	]]) then
		return false
	end
	return true
end

local schemaReady = ensureTables()
if not schemaReady then
	logError("[CustomBestiary] Database schema is not ready; Cyclopedia handlers are disabled.")
	return
end

local function getPlayerGuid(player)
	return player:getGuid()
end

local function getPlayerCharmPoints(playerGuid)
	if not isBestiaryEnabled() then
		return 0
	end

	if Game.getBestiaryCharmPoints then
		return Game.getBestiaryCharmPoints(playerGuid)
	end

	if charmPointsCache[playerGuid] ~= nil then
		return charmPointsCache[playerGuid]
	end

	local resultId = db.storeQuery("SELECT `charmpoints` FROM `players` WHERE `id` = " .. playerGuid)
	if resultId == false then
		charmPointsCache[playerGuid] = 0
		return 0
	end

	local points = math.max(0, result.getDataInt(resultId, "charmpoints"))
	result.free(resultId)
	charmPointsCache[playerGuid] = points
	return points
end

local function setPlayerCharmPoints(playerGuid, points)
	if not isBestiaryEnabled() then
		return 0
	end

	points = math.max(0, tonumber(points) or 0)
	charmPointsCache[playerGuid] = points
	if Game.setBestiaryCharmPoints then
		Game.setBestiaryCharmPoints(playerGuid, points)
	else
		if Game.isPlayerPersistenceBusy(playerGuid) then
			return nil
		end
		db.query("UPDATE `players` SET `charmpoints` = " .. points .. " WHERE `id` = " .. playerGuid)
	end
	return points
end

local function getPlayerMinorCharmEchoes(playerGuid)
	if not isBestiaryEnabled() then
		return 0, 0
	end

	local cached = minorResourcesCache[playerGuid]
	if cached then
		return cached.echoes, cached.maxEchoes
	end

	local resultId = db.storeQuery("SELECT `minor_charm_echoes`, `max_minor_charm_echoes` FROM `player_bestiary_resources` WHERE `player_id` = " .. playerGuid)
	if resultId == false then
		minorResourcesCache[playerGuid] = {echoes = 0, maxEchoes = 0}
		return 0, 0
	end

	local echoes = math.max(0, result.getDataInt(resultId, "minor_charm_echoes"))
	local maxEchoes = math.max(0, result.getDataInt(resultId, "max_minor_charm_echoes"))
	result.free(resultId)
	minorResourcesCache[playerGuid] = {echoes = echoes, maxEchoes = maxEchoes}
	return echoes, maxEchoes
end

local function setPlayerMinorCharmEchoes(playerGuid, echoes, maxEchoes)
	if not isBestiaryEnabled() then
		return 0, 0
	end

	echoes = math.max(0, tonumber(echoes) or 0)
	maxEchoes = math.max(echoes, tonumber(maxEchoes) or 0)
	minorResourcesCache[playerGuid] = {echoes = echoes, maxEchoes = maxEchoes}
	db.query("INSERT INTO `player_bestiary_resources` (`player_id`, `minor_charm_echoes`, `max_minor_charm_echoes`) VALUES (" ..
		playerGuid .. ", " .. echoes .. ", " .. maxEchoes .. ") ON DUPLICATE KEY UPDATE `minor_charm_echoes` = " ..
		echoes .. ", `max_minor_charm_echoes` = " .. maxEchoes)
	return echoes, maxEchoes
end

local function invalidatePlayer(playerGuid)
	killCache[playerGuid] = nil
	charmCache[playerGuid] = nil
	trackerCache[playerGuid] = nil
	earnedPointsCache[playerGuid] = nil
	charmByRaceCache[playerGuid] = nil
	finishedCache[playerGuid] = nil
	charmPointsCache[playerGuid] = nil
	minorResourcesCache[playerGuid] = nil
end

if CustomBestiary then
	CustomBestiary.invalidatePlayer = invalidatePlayer
end

local function loadKillMap(playerGuid)
	if not isBestiaryEnabled() then
		return {}
	end

	if Game.getBestiaryKills then
		return Game.getBestiaryKills(playerGuid)
	end

	local cached = killCache[playerGuid]
	if cached then
		return cached
	end

	local kills = {}
	local resultId = db.storeQuery("SELECT `raceid`, `kills` FROM `player_bestiary_kills` WHERE `player_id` = " .. playerGuid)
	if resultId == false then
		-- No rows and query failures share this result. Leave both uncached so
		-- a transient database error cannot pin kill progress at zero.
		return kills
	end
	repeat
		kills[result.getDataInt(resultId, "raceid")] = result.getDataInt(resultId, "kills")
	until not result.next(resultId)
	result.free(resultId)

	killCache[playerGuid] = kills
	rebuildEarnedPoints(playerGuid, kills)
	return kills
end

local function loadCharmMap(playerGuid)
	if not isBestiaryEnabled() then
		return {}
	end

	local cached = charmCache[playerGuid]
	if cached then
		return cached
	end

	local charms = {}
	local resultId = db.storeQuery("SELECT `charm_id`, `unlocked`, `raceid` FROM `player_bestiary_charms` WHERE `player_id` = " .. playerGuid)
	if resultId ~= false then
		repeat
			local charmId = result.getDataInt(resultId, "charm_id")
			local tier = clamp(result.getDataInt(resultId, "unlocked"), 0, 3)
			charms[charmId] = {
				tier = tier,
				unlocked = tier > 0,
				raceId = result.getDataInt(resultId, "raceid")
			}
		until not result.next(resultId)
		result.free(resultId)
	end

	charmCache[playerGuid] = charms
	charmByRaceCache[playerGuid] = {}
	for charmId, state in pairs(charms) do
		if state.unlocked and state.raceId > 0 then
			local charm = CustomBestiary.charmById[charmId]
			if charm then
				charmByRaceCache[playerGuid][state.raceId] = charmByRaceCache[playerGuid][state.raceId] or {}
				charmByRaceCache[playerGuid][state.raceId][charm.category or "major"] = charmId
			end
		end
	end
	return charms
end

local function loadTrackerList(playerGuid)
	if not isBestiaryEnabled() then
		return {}
	end

	local cached = trackerCache[playerGuid]
	if cached then
		return cached
	end

	local tracker = {}
	local resultId = db.storeQuery("SELECT `raceid` FROM `player_bestiary_tracker` WHERE `player_id` = " .. playerGuid .. " ORDER BY `slot` ASC, `raceid` ASC")
	if resultId ~= false then
		repeat
			tracker[#tracker + 1] = result.getDataInt(resultId, "raceid")
		until not result.next(resultId)
		result.free(resultId)
	end

	trackerCache[playerGuid] = tracker
	return tracker
end

local function getEarnedCharmPoints(kills)
	local earned = 0
	for raceId, entry in pairs(CustomBestiary.monstersByRaceId) do
		if (kills[raceId] or 0) >= entry.toKill then
			earned = earned + entry.charmPoints
		end
	end
	return earned
end

rebuildEarnedPoints = function(playerGuid, kills)
	earnedPointsCache[playerGuid] = getEarnedCharmPoints(kills)

	local finished = {}
	for raceId, entry in pairs(CustomBestiary.monstersByRaceId) do
		if (kills[raceId] or 0) >= entry.secondUnlock then
			finished[#finished + 1] = raceId
		end
	end
	table.sort(finished)
	finishedCache[playerGuid] = finished
end

local function updateKillCache(playerGuid, raceId, amount, oldKills, newKills)
	if not isBestiaryEnabled() then
		return false
	end

	playerGuid = tonumber(playerGuid) or 0
	raceId = tonumber(raceId) or 0
	amount = tonumber(amount) or 0
	if playerGuid <= 0 or raceId <= 0 or amount == 0 then
		return false
	end
	-- The C++ Player map is authoritative and was already incremented by
	-- Game.addBestiaryKill. Only maintain already-built derived caches here.
	if Game.getBestiaryKills then
		oldKills = math.max(0, tonumber(oldKills) or 0)
		newKills = math.max(oldKills, tonumber(newKills) or (oldKills + amount))
		local entry = CustomBestiary.monstersByRaceId[raceId]
		if entry and earnedPointsCache[playerGuid] and oldKills < entry.toKill and newKills >= entry.toKill then
			earnedPointsCache[playerGuid] = earnedPointsCache[playerGuid] + entry.charmPoints
		end
		if entry and finishedCache[playerGuid] and oldKills < entry.secondUnlock and newKills >= entry.secondUnlock then
			finishedCache[playerGuid][#finishedCache[playerGuid] + 1] = raceId
			table.sort(finishedCache[playerGuid])
		end
		return true
	end

	local kills = killCache[playerGuid]
	if not kills then
		earnedPointsCache[playerGuid] = nil
		finishedCache[playerGuid] = nil
		return false
	end

	kills[raceId] = math.max(0, (kills[raceId] or 0) + amount)
	rebuildEarnedPoints(playerGuid, kills)
	return true
end

local function getKillCount(playerGuid, raceId)
	if not isBestiaryEnabled() then
		return 0
	end

	playerGuid = tonumber(playerGuid) or 0
	raceId = tonumber(raceId) or 0
	if playerGuid <= 0 or raceId <= 0 then
		return 0
	end
	if Game.getBestiaryKillCount then
		return Game.getBestiaryKillCount(playerGuid, raceId)
	end

	local kills = loadKillMap(playerGuid)
	return kills[raceId] or 0
end

local function preloadPlayer(playerGuid)
	if not isBestiaryEnabled() then
		return false
	end

	playerGuid = tonumber(playerGuid) or 0
	if playerGuid <= 0 then
		return false
	end

	if not Game.getBestiaryKills then
		loadKillMap(playerGuid)
	end
	loadCharmMap(playerGuid)
	loadTrackerList(playerGuid)
	getPlayerCharmPoints(playerGuid)
	getPlayerMinorCharmEchoes(playerGuid)
	return true
end

if CustomBestiary then
	CustomBestiary.updateKillCache = updateKillCache
	CustomBestiary.getKillCount = getKillCount
	CustomBestiary.preloadPlayer = preloadPlayer
	CustomBestiary.updateCharmPointCache = function(playerGuid, amount)
		if not isBestiaryEnabled() then
			return false
		end

		playerGuid = tonumber(playerGuid) or 0
		amount = tonumber(amount) or 0
		if playerGuid <= 0 or amount == 0 then
			return false
		end
		charmPointsCache[playerGuid] = math.max(0, getPlayerCharmPoints(playerGuid) + amount)
		return true
	end
end

local function getSpentCharmPoints(charms)
	local spent = 0
	for charmId, state in pairs(charms) do
		local charm = CustomBestiary.charmById[charmId]
		local tier = clamp(state.tier or (state.unlocked and 1 or 0), 0, 3)
		if charm and charm.category == "major" and tier > 0 then
			for index = 1, tier do
				spent = spent + ((charm.prices and charm.prices[index]) or charm.price or 0)
			end
		end
	end
	return spent
end

local function getNextCharmPrice(charm, tier)
	tier = clamp(tier, 0, 3)
	if tier >= 3 then
		return 0
	end
	return (charm.prices and charm.prices[tier + 1]) or charm.price or 0
end

local function getMinorEchoRewardForTier(tier)
	tier = clamp(tier, 0, 2)
	return 25 * tier * tier + 25 * tier + 50
end

local function getCharmSpentByCategory(charms, category)
	local spent = 0
	for charmId, state in pairs(charms) do
		local charm = CustomBestiary.charmById[charmId]
		local tier = clamp(state.tier or (state.unlocked and 1 or 0), 0, 3)
		if charm and charm.category == category and tier > 0 then
			for index = 1, tier do
				spent = spent + ((charm.prices and charm.prices[index]) or charm.price or 0)
			end
		end
	end
	return spent
end

local function getCharmBalance(playerGuid, kills, charms)
	if not earnedPointsCache[playerGuid] then
		rebuildEarnedPoints(playerGuid, kills)
	end
	return math.max(0, (earnedPointsCache[playerGuid] or 0) - getSpentCharmPoints(charms))
end

local function getStoredCharmBalance(playerGuid, kills, charms)
	local points = getPlayerCharmPoints(playerGuid)
	if points > 0 then
		return points
	end

	local legacyBalance = getCharmBalance(playerGuid, kills, charms)
	if legacyBalance > 0 then
		return setPlayerCharmPoints(playerGuid, legacyBalance) or 0
	end
	return 0
end

local function getMaxCharmBalance(playerGuid, charmBalance, charms)
	return math.max(charmBalance, charmBalance + getCharmSpentByCategory(charms, "major"))
end

local function getGoldBalance(player)
	local inventoryMoney = math.max(0, tonumber(player:getMoney()) or 0)
	local bankBalance = math.max(0, tonumber(player:getBankBalance()) or 0)
	return inventoryMoney + bankBalance
end

local function getCharmResetCost(player)
	local level = math.max(0, tonumber(player:getLevel()) or 0)
	return 100000 + (level > 100 and level * 11000 or 0)
end

local function getEmptyCharmSlots(player, charms)
	local assigned = 0
	for charmId, state in pairs(charms) do
		if CustomBestiary.charmById[charmId] and state.unlocked and (state.raceId or 0) > 0 then
			assigned = assigned + 1
		end
	end

	local maxSlots = player:isPremium() and 6 or 2
	return math.max(0, maxSlots - assigned)
end

local function getCharmRemoveCost(player)
	local level = math.max(0, tonumber(player:getLevel()) or 0)
	return level * 100
end

local function getAssignableCharmCreatureIds(playerGuid, kills, charms)
	if not finishedCache[playerGuid] then
		rebuildEarnedPoints(playerGuid, kills)
	end

	local assignedByRace = {}
	for charmId, state in pairs(charms) do
		local charm = CustomBestiary.charmById[charmId]
		local raceId = state.raceId or 0
		local tier = clamp(state.tier or (state.unlocked and 1 or 0), 0, 3)
		if charm and raceId > 0 and tier > 0 then
			assignedByRace[raceId] = assignedByRace[raceId] or {}
			assignedByRace[raceId][charm.category or "major"] = true
		end
	end

	local creatures = {}
	for _, raceId in ipairs(finishedCache[playerGuid] or {}) do
		local assigned = assignedByRace[raceId]
		if not assigned or not (assigned.major and assigned.minor) then
			creatures[#creatures + 1] = raceId
		end
	end
	return creatures
end

local function writeCharmResources(out, player, playerGuid, kills, charms)
	local charmBalance = clamp(getStoredCharmBalance(playerGuid, kills, charms), 0, 0xFFFFFFFF)
	local minorEchoes, maxMinorEchoes = getPlayerMinorCharmEchoes(playerGuid)
	out:addU32(charmBalance)
	out:addU32(clamp(minorEchoes, 0, 0xFFFFFFFF))
	out:addU32(clamp(getMaxCharmBalance(playerGuid, charmBalance, charms), 0, 0xFFFFFFFF))
	out:addU32(clamp(maxMinorEchoes, 0, 0xFFFFFFFF))
	out:addU64(getGoldBalance(player))
end

local function removePlayerGold(player, amount)
	amount = tonumber(amount) or 0
	if amount <= 0 then
		return true
	end

	local inventoryMoney = math.max(0, tonumber(player:getMoney()) or 0)
	local bankBalance = math.max(0, tonumber(player:getBankBalance()) or 0)
	if inventoryMoney + bankBalance < amount then
		return false
	end

	local fromInventory = math.min(inventoryMoney, amount)
	if fromInventory > 0 and not player:removeMoney(fromInventory) then
		return false
	end

	local fromBank = amount - fromInventory
	if fromBank > 0 then
		player:setBankBalance(bankBalance - fromBank)
	end
	return true
end

local function sendMessage(player, message)
	if not supportsCustomNetwork(player) then
		return false
	end

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_MESSAGE)
	out:addString(message)
	return out:sendToPlayer(player)
end

local function writeCreatureInfo(out, entry)
	local outfit = entry and entry.outfit or {}
	out:addString(entry and entry.name or "?")
	out:addU16(clamp(outfit.type or 0, 0, 0xFFFF))
	out:addByte(clamp(outfit.head or 0, 0, 0xFF))
	out:addByte(clamp(outfit.body or 0, 0, 0xFF))
	out:addByte(clamp(outfit.legs or 0, 0, 0xFF))
	out:addByte(clamp(outfit.feet or 0, 0, 0xFF))
	out:addByte(clamp(outfit.addons or 0, 0, 0xFF))
end

local function writeCharms(out, player, kills, charms)
	local playerGuid = getPlayerGuid(player)
	writeCharmResources(out, player, playerGuid, kills, charms)
	out:addByte(math.min(#CustomBestiary.charmRunes, 0xFF))

	for _, charm in ipairs(CustomBestiary.charmRunes) do
		local state = charms[charm.id]
		local tier = clamp(state and (state.tier or (state.unlocked and 1 or 0)) or 0, 0, 3)
		local unlocked = tier > 0
		local assignedRaceId = unlocked and state and state.raceId or 0

		out:addByte(charm.id)
		out:addString(charm.name)
		out:addString(charm.description)
		out:addByte(0)
		out:addU16(clamp(getNextCharmPrice(charm, tier), 0, 0xFFFF))
		out:addByte(tier)
		if unlocked then
			out:addByte(assignedRaceId > 0 and 1 or 0)
			if assignedRaceId > 0 then
				out:addU16(assignedRaceId)
				out:addU32(clamp(getCharmRemoveCost(player), 0, 0xFFFFFFFF))
				writeCreatureInfo(out, CustomBestiary.getMonster(assignedRaceId))
			end
		else
			out:addByte(0)
		end
	end

	out:addU32(clamp(getCharmResetCost(player), 0, 0xFFFFFFFF))
	out:addByte(clamp(getEmptyCharmSlots(player, charms), 0, 0xFF))

	local finished = getAssignableCharmCreatureIds(playerGuid, kills, charms)

	out:addU16(math.min(#finished, 0xFFFF))
	for i = 1, math.min(#finished, 0xFFFF) do
		out:addU16(finished[i])
		writeCreatureInfo(out, CustomBestiary.getMonster(finished[i]))
	end
end

local function sendBestiaryData(player)
	if not supportsCustomNetwork(player) then
		return false
	end

	local playerGuid = getPlayerGuid(player)
	local kills = loadKillMap(playerGuid)
	local charms = loadCharmMap(playerGuid)
	local classOrder, classes = CustomBestiary.getClasses()

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_BESTIARY_DATA)
	out:addU16(math.min(#classOrder, 0xFFFF))

	for i = 1, math.min(#classOrder, 0xFFFF) do
		local className = classOrder[i]
		local entries = classes[className]
		local discovered = 0
		for _, entry in ipairs(entries) do
			if (kills[entry.raceId] or 0) > 0 then
				discovered = discovered + 1
			end
		end

		out:addString(className)
		out:addU16(math.min(#entries, 0xFFFF))
		out:addU16(math.min(discovered, 0xFFFF))
	end

	out:addByte(0)
	writeCharms(out, player, kills, charms)
	return out:sendToPlayer(player)
end

local function sendBestiaryOverviewEntries(player, title, entries)
	if not supportsCustomNetwork(player) then
		return false
	end

	local playerGuid = getPlayerGuid(player)
	local kills = loadKillMap(playerGuid)

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_BESTIARY_OVERVIEW)
	out:addString(title)
	out:addU16(math.min(#entries, 0xFFFF))

	for i = 1, math.min(#entries, 0xFFFF) do
		local entry = entries[i]
		local progress = CustomBestiary.getProgress(entry, kills[entry.raceId] or 0)
		out:addU16(entry.raceId)
		if progress <= 0 then
			-- Astra still paints undiscovered creatures as "?" with the black
			-- outfit shader, but it needs the real creature info cached so a
			-- later unlock/progress event can resolve the race id and reveal it.
			out:addByte(1)
			out:addByte(0)
			writeCreatureInfo(out, entry)
		else
			out:addByte(math.min(progress + 1, 0xFF))
			out:addByte(math.min(progress, 0xFF))
			writeCreatureInfo(out, entry)
		end
	end

	return out:sendToPlayer(player)
end

local function sendBestiaryOverview(player, className)
	return sendBestiaryOverviewEntries(player, className, CustomBestiary.classes[className] or {})
end

local function sendBestiarySearch(player, query)
	if not supportsCustomNetwork(player) then
		return false
	end

	query = trimText(query):lower()
	local entries = {}
	if query ~= "" then
		for _, entry in pairs(CustomBestiary.monstersByRaceId) do
			local name = tostring(entry.name or ""):lower()
			if name:find(query, 1, true) then
				entries[#entries + 1] = entry
			end
		end
	end

	table.sort(entries, function(a, b)
		return tostring(a.name or "") < tostring(b.name or "")
	end)
	return sendBestiaryOverviewEntries(player, "Search", entries)
end

local function sendBestiaryMonster(player, raceId)
	if not supportsCustomNetwork(player) then
		return false
	end

	local entry = CustomBestiary.getMonster(raceId)
	if not entry then
		sendMessage(player, "Creature not found.")
		return false
	end

	local playerGuid = getPlayerGuid(player)
	local kills = loadKillMap(playerGuid)
	loadCharmMap(playerGuid) -- populates charmByRaceCache[playerGuid] as a side effect
	local killCount = kills[entry.raceId] or 0
	local detailLevel = CustomBestiary.getProgress(entry, killCount)

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_BESTIARY_MONSTER)
	out:addU16(entry.raceId)
	out:addString(entry.class)
	writeCreatureInfo(out, entry)
	out:addByte(detailLevel)
	out:addU32(clamp(killCount, 0, 0xFFFFFFFF))
	out:addU16(entry.firstUnlock)
	out:addU16(entry.secondUnlock)
	out:addU16(entry.toKill)
	out:addByte(entry.stars)
	out:addByte(entry.occurrence)

	out:addByte(math.min(#entry.loot, 0xFF))
	for i = 1, math.min(#entry.loot, 0xFF) do
		local loot = entry.loot[i]
		out:addRawItemId(loot.itemId)
		out:addByte(CustomBestiary.getLootTier(loot.chance))
		out:addByte(0)
		out:addString(loot.name)
		out:addByte(loot.maxCount)
	end

	out:addU16(entry.charmPoints)
	out:addByte(0)
	out:addByte(0)
	out:addU32(entry.health)
	out:addU32(entry.experience)
	out:addU16(entry.baseSpeed)
	out:addU16(entry.armor)

	out:addByte(math.min(#entry.elements, 0xFF))
	for i = 1, math.min(#entry.elements, 0xFF) do
		local element = entry.elements[i]
		out:addByte(element.id)
		out:addU16(element.percent)
	end

	out:addU16(math.min(#entry.locations, 0xFFFF))
	for i = 1, math.min(#entry.locations, 0xFFFF) do
		out:addString(entry.locations[i])
	end

	local assignedCharms = charmByRaceCache[playerGuid] and charmByRaceCache[playerGuid][entry.raceId]
	local assignedCharmId = type(assignedCharms) == "table" and (assignedCharms.major or assignedCharms.minor) or assignedCharms
	out:addByte(assignedCharmId and 1 or 0)
	if assignedCharmId then
		out:addByte(assignedCharmId)
		out:addU32(clamp(getCharmRemoveCost(player), 0, 0xFFFFFFFF))
	else
		out:addByte(0)
	end

	return out:sendToPlayer(player)
end

local function sendBestiaryProgress(player, raceId, killCount)
	if not supportsCustomNetwork(player) then
		return false
	end

	local entry = CustomBestiary.getMonster(raceId)
	if not entry then
		return false
	end

	local playerGuid = getPlayerGuid(player)
	local kills = loadKillMap(playerGuid)
	local charms = loadCharmMap(playerGuid)
	killCount = tonumber(killCount) or kills[entry.raceId] or 0
	local progress = CustomBestiary.getProgress(entry, killCount)

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_BESTIARY_PROGRESS)
	out:addU16(entry.raceId)
	out:addByte(clamp(progress, 0, 0xFF))
	out:addU32(clamp(killCount, 0, 0xFFFFFFFF))
	out:addU16(entry.firstUnlock)
	out:addU16(entry.secondUnlock)
	out:addU16(entry.toKill)
	writeCreatureInfo(out, entry)
	writeCharmResources(out, player, playerGuid, kills, charms)
	return out:sendToPlayer(player)
end

local function sendTracker(player)
	if not supportsCustomNetwork(player) then
		return false
	end

	if not CustomBestiary then
		return false
	end

	local playerGuid = getPlayerGuid(player)
	local kills = loadKillMap(playerGuid)
	local tracker = loadTrackerList(playerGuid)

	local out = NetworkMessage(player)
	out:addByte(OPCODE_CYCLOPEDIA_SEND)
	out:addByte(RESP_TRACKER)
	out:addByte(math.min(#tracker, 0xFF))
	for i = 1, math.min(#tracker, 0xFF) do
		local raceId = tracker[i]
		local entry = CustomBestiary.getMonster(raceId)
		if entry then
			local killCount = kills[raceId] or 0
			out:addU16(raceId)
			writeCreatureInfo(out, entry)
			out:addU32(clamp(killCount, 0, 0xFFFFFFFF))
			out:addU16(entry.firstUnlock)
			out:addU16(entry.secondUnlock)
			out:addU16(entry.toKill)
			out:addByte(CustomBestiary.getProgress(entry, killCount))
		else
			out:addU16(raceId)
			writeCreatureInfo(out, nil)
			out:addU32(0)
			out:addU16(1)
			out:addU16(1)
			out:addU16(1)
			out:addByte(0)
		end
	end
	return out:sendToPlayer(player)
end

local function sendTrackerIfTracked(player, raceId)
	if not supportsCustomNetwork(player) then
		return false
	end

	raceId = tonumber(raceId) or 0
	if raceId <= 0 then
		return false
	end

	local tracker = loadTrackerList(getPlayerGuid(player))
	for _, trackedRaceId in ipairs(tracker) do
		if trackedRaceId == raceId then
			return sendTracker(player)
		end
	end

	return false
end

CustomBestiary.sendTracker = sendTracker
CustomBestiary.sendTrackerIfTracked = sendTrackerIfTracked
CustomBestiary.sendProgress = sendBestiaryProgress

local function toggleTracker(player, raceId)
	if not isBestiaryEnabled() then
		return
	end

	local playerGuid = getPlayerGuid(player)
	if raceId <= 0 then
		sendTracker(player)
		return
	end

	local entry = CustomBestiary.getMonster(raceId)
	if not entry then
		sendMessage(player, "Creature not found.")
		return
	end

	local tracker = loadTrackerList(playerGuid)
	for slot, trackedRaceId in ipairs(tracker) do
		if trackedRaceId == raceId then
			db.query("DELETE FROM `player_bestiary_tracker` WHERE `player_id` = " .. playerGuid .. " AND `raceid` = " .. raceId)
			trackerCache[playerGuid] = nil
			sendTracker(player)
			return
		end
	end

	if #tracker >= MAX_TRACKER_SLOTS then
		sendMessage(player, "Your bestiary tracker is full.")
		sendTracker(player)
		return
	end

	db.query("INSERT INTO `player_bestiary_tracker` (`player_id`, `raceid`, `slot`) VALUES (" ..
		playerGuid .. ", " .. raceId .. ", " .. (#tracker + 1) .. ") ON DUPLICATE KEY UPDATE `slot` = VALUES(`slot`)")
	trackerCache[playerGuid] = nil
	sendTracker(player)
end

local function handleCharmAction(player, charmId, action, raceId)
	if not isBestiaryEnabled() then
		return
	end

	local playerGuid = getPlayerGuid(player)
	local charm = CustomBestiary.charmById[charmId]
	if not charm then
		sendMessage(player, "Charm not found.")
		return
	end

	if not Game.handleBestiaryCharmAction then
		sendMessage(player, "Bestiary charm actions are unavailable.")
		return
	end

	local success, message = Game.handleBestiaryCharmAction(player, charmId, action, raceId)
	if message and message ~= "" then
		sendMessage(player, message)
	end
	if success then
		invalidatePlayer(playerGuid)
		if CustomBestiary.refreshPlayerCharms then
			CustomBestiary.refreshPlayerCharms(player)
		end
		sendBestiaryData(player)
	end
end

local infoHandler = PacketHandler(OPCODE_CYCLOPEDIA_INFO)
function infoHandler.onReceive(player, msg)
	if not isBestiaryEnabled() or not CustomBestiary then
		logError("[CustomBestiary] CustomBestiary lib was not loaded.")
		return
	end

	sendBestiaryData(player)
	sendTracker(player)
end
infoHandler:register()

local categoryHandler = PacketHandler(OPCODE_CYCLOPEDIA_CATEGORY)
function categoryHandler.onReceive(player, msg)
	if not isBestiaryEnabled() then
		return
	end

	if msg:len() - msg:tell() < 3 then
		return
	end

	if NetworkGuard.readByte(msg) == nil then
		return
	end

	local className = NetworkGuard.readString(msg, MAX_CYCLOPEDIA_CLASS_LENGTH)
	if not className then
		return
	end

	if className:sub(1, #BESTIARY_SEARCH_PREFIX) == BESTIARY_SEARCH_PREFIX then
		sendBestiarySearch(player, className:sub(#BESTIARY_SEARCH_PREFIX + 1))
	else
		sendBestiaryOverview(player, className)
	end
end
categoryHandler:register()

local monsterHandler = PacketHandler(OPCODE_CYCLOPEDIA_MONSTER)
function monsterHandler.onReceive(player, msg)
	if not isBestiaryEnabled() then
		return
	end

	if msg:len() - msg:tell() < 2 then
		return
	end

	local raceId = NetworkGuard.readU16(msg)
	if not raceId then
		return
	end

	sendBestiaryMonster(player, raceId)
end
monsterHandler:register()

local charmHandler = PacketHandler(OPCODE_CYCLOPEDIA_CHARM)
function charmHandler.onReceive(player, msg)
	if not isBestiaryEnabled() then
		return
	end

	if msg:len() - msg:tell() < 4 then
		return
	end

	local charmId = NetworkGuard.readByte(msg)
	local action = NetworkGuard.readByte(msg)
	local raceId = NetworkGuard.readU16(msg)
	if charmId == nil or action == nil or not raceId then
		return
	end

	handleCharmAction(player, charmId, action, raceId)
end
charmHandler:register()

local trackerHandler = PacketHandler(OPCODE_CYCLOPEDIA_TRACKER)
function trackerHandler.onReceive(player, msg)
	if not isBestiaryEnabled() then
		return
	end

	if msg:len() - msg:tell() < 2 then
		return
	end

	local raceId = NetworkGuard.readU16(msg)
	if not raceId then
		return
	end

	toggleTracker(player, raceId)
end
trackerHandler:register()

local bestiaryLogout = CreatureEvent("CustomBestiaryLogout")
function bestiaryLogout.onLogout(player)
	invalidatePlayer(player:getGuid())
	return true
end
bestiaryLogout:register()

local bestiaryLogin = CreatureEvent("CustomBestiaryLogin")
function bestiaryLogin.onLogin(player)
	if not isBestiaryEnabled() then
		return true
	end

	if CustomBestiary and CustomBestiary.preloadPlayer then
		CustomBestiary.preloadPlayer(player:getGuid())
	end
	player:registerEvent("CustomBestiaryLogout")
	return true
end
bestiaryLogin:register()

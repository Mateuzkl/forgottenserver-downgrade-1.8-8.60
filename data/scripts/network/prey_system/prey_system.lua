--[[
    Developed by: Mateus Roberto (mateuskl)
    Date: 06/05/2026
    Version: v1.0
]]

-- data/scripts/network/prey_system/prey_system.lua

if not configManager.getBoolean(configKeys.PREY_SYSTEM_ENABLED) then
	PreySystem = nil
	return
end

dofile("data/scripts/network/prey_system/prey_monsters.lua")

local PREY_OPCODE_OPEN = 0xE8
local PREY_OPCODE_SELECT = 0xE9
local PREY_OPCODE_LIST_REROLL = 0xEA
local PREY_OPCODE_CLEAR = 0xEC
local PREY_OPCODE_TOGGLE_AUTO = 0xD8
local PREY_OPCODE_TOGGLE_LOCK = 0xD9
local PREY_OPCODE_RESOURCE_BALANCE = 0xEE
-- Fonticak/OTC prey client: server -> client single channel (0xED) with
-- sub-commands (error / full state / single-slot update).
local PREY_OPCODE_SEND = 0xED
local PREY_SEND_ERROR = 0x00
local PREY_SEND_FULL = 0x01
local PREY_SEND_UPDATE = 0x02

-- Astra native prey protocol (server -> client): per-slot data + prices + time.
local PREY_NATIVE_OPCODE_DATA = 0xE8
local PREY_NATIVE_OPCODE_PRICES = 0xE9
local PREY_NATIVE_OPCODE_TIME_LEFT = 0xE7

-- Astra native slot states.
local PREY_NATIVE_STATE_LOCKED = 0
local PREY_NATIVE_STATE_INACTIVE = 1
local PREY_NATIVE_STATE_ACTIVE = 2
local PREY_NATIVE_STATE_SELECTION = 3
local PREY_NATIVE_STATE_WILDCARD = 5
local PREY_NATIVE_STATE_WILDCARD_WITH_MONSTERS = 6
local PREY_NATIVE_UNLOCK_STORE = 1
local PREY_NATIVE_BONUS_NONE = 4

local PREY_NATIVE_OPCODE_REQUEST = 0xED
local PREY_NATIVE_OPCODE_ACTION = 0xEB

local PREY_STATE_EMPTY = 0
local PREY_STATE_LIST_SELECTION = 1
local PREY_STATE_BONUS_SELECTION = 2
local PREY_STATE_ACTIVE = 3
local PREY_STATE_INACTIVE = 4
local PREY_STATE_WILDCARD_SELECTION = 5

local PREY_NATIVE_ACTION_LIST_REROLL = 0
local PREY_NATIVE_ACTION_BONUS_REROLL = 1
local PREY_NATIVE_ACTION_MONSTER_SELECTION = 2
local PREY_NATIVE_ACTION_REQUEST_ALL_MONSTERS = 3
local PREY_NATIVE_ACTION_CHANGE_FROM_ALL = 4
local PREY_NATIVE_ACTION_LOCK_PREY = 5
local PREY_NATIVE_ACTION_UNLOCK_PERMANENT = 6
local PREY_NATIVE_ACTION_CLOSE = 7

local PREY_BONUS_NONE = 0
local PREY_BONUS_DMG_BOOST = 1
local PREY_BONUS_DMG_RED = 2
local PREY_BONUS_XP = 3
local PREY_BONUS_LOOT = 4

local PREY_SLOTS = 3
local PREY_DURATION_SECS = 7200
local PREY_REROLL_CD = 20 * 3600
local PREY_MAX_WILDCARDS = 53
local PREY_LIST_REROLL_COST_PER_LEVEL = 150
local PREY_TICK_INTERVAL = 1000
local PREY_STORAGE_AUTO_BONUS_BASE = 780000
local PREY_STORAGE_LOCK_BASE = 780100
local PREY_STORAGE_PERMANENT_SLOT = 780200
local PREY_PERMANENT_SLOT = 2
local PREY_PERMANENT_SLOT_COST = 900
local PREY_AUTO_BONUS_COST = 1
local PREY_LOCK_COST = 5
local RESOURCE_BANK = 0
local RESOURCE_INVENTORY = 1
local RESOURCE_PREY = 10

local preyCache = {}
-- Wire format is chosen per player from the opcode the client uses to open prey:
-- OTC/Fonticak request prey with 0xED (native Tibia opcodes 0xE8/0xE9/0xE7).
-- Legacy custom prey UI opens with 0xE8 and expects server payloads on 0xED.
local preyNetworkMode = {}

local function setPreyNetworkMode(player, mode)
	preyNetworkMode[player:getId()] = mode
end

local function usesFonticakPreyProtocol(player)
	return preyNetworkMode[player:getId()] == "fonticak"
end

local function usesNativePreyProtocol(player)
	-- Fonticak OTC requests prey with 0xED and expects Tibia prey opcodes (0xE8/0xE9).
	-- The legacy 0xED server->client channel is only used after an explicit 0xE8 open.
	return not usesFonticakPreyProtocol(player)
end

local function isAstraClient(player)
	return player and player.isUsingAstraClient and player:isUsingAstraClient()
end

local function supportsCustomNetwork(player)
	return player and player.isUsingOtClient and player:isUsingOtClient()
end

local function isPreySlotUnlocked(player, slot)
	return slot ~= PREY_PERMANENT_SLOT
		or player:getStorageValue(PREY_STORAGE_PERMANENT_SLOT) == 1
end

PreySystem = PreySystem or {}
PreySystem.BONUS_DAMAGE_BOOST = PREY_BONUS_DMG_BOOST
PreySystem.BONUS_DAMAGE_REDUCTION = PREY_BONUS_DMG_RED
PreySystem.BONUS_XP = PREY_BONUS_XP
PreySystem.BONUS_LOOT = PREY_BONUS_LOOT

local PREY_BONUS_MESSAGES = {
	[PREY_BONUS_DMG_BOOST] = {
		name = "Damage Boost",
		text = "You are dealing %d%% extra damage to %s."
	},
	[PREY_BONUS_DMG_RED] = {
		name = "Damage Reduction",
		text = "You are reducing damage received from %s by %d%%."
	},
	[PREY_BONUS_XP] = {
		name = "Bonus XP",
		text = "You will gain %d%% extra experience when killing %s."
	},
	[PREY_BONUS_LOOT] = {
		name = "Improved Loot",
		text = "You have a %d%% improved loot bonus when killing %s."
	}
}

local function sendActiveBonusMessage(player, slotData)
	if not player or not slotData or (slotData.monster_name or "") == "" then
		return
	end

	local message = PREY_BONUS_MESSAGES[slotData.bonus_type]
	if not message or (slotData.bonus_value or 0) <= 0 then
		return
	end

	local details
	if slotData.bonus_type == PREY_BONUS_DMG_RED then
		details = string.format(message.text, slotData.monster_name, slotData.bonus_value)
	else
		details = string.format(message.text, slotData.bonus_value, slotData.monster_name)
	end
	player:sendTextMessage(MESSAGE_STATUS_DEFAULT, string.format("[Prey] %s active: %s", message.name, details))
end

local function defaultSlot()
	return {
		state = PREY_STATE_LIST_SELECTION,
		monster_name = "",
		bonus_type = PREY_BONUS_NONE,
		bonus_value = 0,
		time_left = 0,
		list_monsters = {},
		reroll_at = 0,
		list_reroll_used = false,
	}
end

local function serializeMonsterList(list)
	return table.concat(list or {}, ";")
end

local function parseMonsterList(rawList)
	local list = {}
	if rawList and rawList ~= "" then
		for name in rawList:gmatch("[^;]+") do
			table.insert(list, name)
		end
	end
	return list
end

local function getPlayerBonusRerolls(player)
	return math.min(player:getPreyWildcards(), PREY_MAX_WILDCARDS)
end

local function setPlayerBonusRerolls(player, rerolls)
	rerolls = math.min(math.max(tonumber(rerolls) or 0, 0), PREY_MAX_WILDCARDS)
	player:setPreyWildcards(rerolls)
	return rerolls
end

local function loadPreyFromDB(playerGuid)
	local data = { wildcards = 0, legacyWildcards = 0, slots = {}, saveTicker = 0 }
	for slot = 0, PREY_SLOTS - 1 do
		data.slots[slot] = defaultSlot()
	end

	local resultId = db.storeQuery("SELECT * FROM `player_prey` WHERE `player_id` = " .. playerGuid)
	if resultId == false then
		return data
	end

	repeat
		local slot = result.getDataInt(resultId, "slot")
		if slot >= 0 and slot < PREY_SLOTS then
			data.slots[slot] = {
				state = result.getDataInt(resultId, "state"),
				monster_name = result.getDataString(resultId, "monster_name") or "",
				bonus_type = result.getDataInt(resultId, "bonus_type"),
				bonus_value = result.getDataInt(resultId, "bonus_value"),
				time_left = result.getDataInt(resultId, "time_left"),
				list_monsters = parseMonsterList(result.getDataString(resultId, "list_monsters")),
				reroll_at = result.getDataLong(resultId, "reroll_at"),
				list_reroll_used = result.getDataInt(resultId, "list_reroll_used") ~= 0,
			}
			if slot == 0 then
				data.legacyWildcards = math.min(result.getDataInt(resultId, "wildcards"), PREY_MAX_WILDCARDS)
			end
		end
	until not result.next(resultId)

	result.free(resultId)

	for slot = 0, PREY_SLOTS - 1 do
		local slotData = data.slots[slot]
		if slotData.state == PREY_STATE_EMPTY then
			slotData.state = PREY_STATE_LIST_SELECTION
		end
		if not slotData.list_reroll_used and slotData.state == PREY_STATE_LIST_SELECTION and (slotData.monster_name or "") == "" then
			slotData.reroll_at = 0
		end
		if slotData.state == PREY_STATE_ACTIVE and ((slotData.monster_name or "") == "" or slotData.time_left <= 0 or slotData.bonus_type == PREY_BONUS_NONE or #(slotData.list_monsters or {}) > 0) then
			slotData.state = PREY_STATE_LIST_SELECTION
			slotData.monster_name = ""
			slotData.bonus_type = PREY_BONUS_NONE
			slotData.bonus_value = 0
			slotData.time_left = 0
		end
	end

	return data
end

local PREY_SLOT_INSERT = "INSERT INTO `player_prey` (`player_id`, `slot`, `state`, `monster_name`, `bonus_type`, `bonus_value`, `time_left`, `list_monsters`, `reroll_at`, `wildcards`, `list_reroll_used`) VALUES "
local PREY_SLOT_UPSERT = " ON DUPLICATE KEY UPDATE `state` = VALUES(`state`), `monster_name` = VALUES(`monster_name`), `bonus_type` = VALUES(`bonus_type`), `bonus_value` = VALUES(`bonus_value`), `time_left` = VALUES(`time_left`), `list_monsters` = VALUES(`list_monsters`), `reroll_at` = VALUES(`reroll_at`), `wildcards` = VALUES(`wildcards`), `list_reroll_used` = VALUES(`list_reroll_used`)"

local function serializeSlotValues(playerGuid, slot, slotData)
	return string.format(
		"(%d, %d, %d, %s, %d, %d, %d, %s, %d, 0, %d)",
		playerGuid,
		slot,
		slotData.state,
		db.escapeString(slotData.monster_name or ""),
		slotData.bonus_type,
		slotData.bonus_value,
		slotData.time_left,
		db.escapeString(serializeMonsterList(slotData.list_monsters)),
		slotData.reroll_at,
		slotData.list_reroll_used and 1 or 0
	)
end

local function saveSlotToDB(playerGuid, slot, slotData)
	db.asyncQuery(PREY_SLOT_INSERT .. serializeSlotValues(playerGuid, slot, slotData) .. PREY_SLOT_UPSERT)
end

local function saveAllSlots(player)
	local prey = preyCache[player:getId()]
	if not prey then
		return
	end

	local guid = player:getGuid()
	local values = {}
	for slot = 0, PREY_SLOTS - 1 do
		values[#values + 1] = serializeSlotValues(guid, slot, prey.slots[slot])
	end
	db.asyncQuery(PREY_SLOT_INSERT .. table.concat(values, ",") .. PREY_SLOT_UPSERT)
end

local function getPlayerPrey(player)
	local playerId = player:getId()
	local firstLoad = not preyCache[playerId]
	if not preyCache[playerId] then
		preyCache[playerId] = loadPreyFromDB(player:getGuid())
	end

	local wildcards = getPlayerBonusRerolls(player)
	if firstLoad and wildcards == 0 and preyCache[playerId].legacyWildcards > 0 then
		setPlayerBonusRerolls(player, preyCache[playerId].legacyWildcards)
		wildcards = preyCache[playerId].legacyWildcards
	end
	preyCache[playerId].wildcards = wildcards
	return preyCache[playerId]
end

local function syncPreyCombatBonuses(player, prey)
	if not player or not player.clearPreyCombatBonuses then
		return
	end

	prey = prey or preyCache[player:getId()]
	if not prey or not prey.slots then
		return
	end

	player:clearPreyCombatBonuses()
	for slot = 0, PREY_SLOTS - 1 do
		local slotData = prey.slots[slot]
		local isActiveCombatPrey = isPreySlotUnlocked(player, slot)
			and slotData
			and slotData.state == PREY_STATE_ACTIVE
			and slotData.time_left > 0
			and (slotData.monster_name or "") ~= ""
			and (slotData.bonus_value or 0) > 0
			and #(slotData.list_monsters or {}) == 0
		if isActiveCombatPrey then
			if slotData.bonus_type == PREY_BONUS_DMG_BOOST then
				player:setPreyDamageBoost(slotData.monster_name, slotData.bonus_value)
			elseif slotData.bonus_type == PREY_BONUS_DMG_RED then
				player:setPreyDamageReduction(slotData.monster_name, slotData.bonus_value)
			end
		end
	end
end

local function rollBonusType(excludedType)
	if excludedType and excludedType >= PREY_BONUS_DMG_BOOST and excludedType <= PREY_BONUS_LOOT then
		local types = {}
		for bonusType = PREY_BONUS_DMG_BOOST, PREY_BONUS_LOOT do
			if bonusType ~= excludedType then
				types[#types + 1] = bonusType
			end
		end
		return types[math.random(#types)]
	end

	return math.random(PREY_BONUS_DMG_BOOST, PREY_BONUS_LOOT)
end

local function rollBonusValue(currentValue)
	currentValue = tonumber(currentValue) or 0
	if currentValue >= 40 then
		return 40
	end

	local minValue = currentValue > 0 and currentValue + 5 or 5
	local value = math.random(minValue, 40)
	value = math.floor((value + 2) / 5) * 5
	return math.min(math.max(value, 5), 40)
end

local function rerollBonus(slotData)
	local currentValue = tonumber(slotData.bonus_value) or 0
	if currentValue >= 40 then
		slotData.bonus_type = rollBonusType(slotData.bonus_type)
		slotData.bonus_value = 40
		return
	end

	slotData.bonus_type = rollBonusType()
	slotData.bonus_value = rollBonusValue(currentValue)
end

local function getStorageFlag(player, baseStorage, slot)
	return player:getStorageValue(baseStorage + slot) == 1
end

local function setStorageFlag(player, baseStorage, slot, enabled)
	player:setStorageValue(baseStorage + slot, enabled and 1 or -1)
end

local function getPreyLockType(player, slot)
	if getStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot) then
		return 1
	end
	if getStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot) then
		return 2
	end
	return 0
end

local function sendResourceBalance(player, resourceType, value)
	if not supportsCustomNetwork(player) then
		return false
	end

	local out = NetworkMessage(player)
	out:addByte(PREY_OPCODE_RESOURCE_BALANCE)
	out:addByte(resourceType)
	out:addU64(value)
	return out:sendToPlayer(player)
end

function Player.sendResource(self, resourceType, value)
	if not supportsCustomNetwork(self) then
		return false
	end

	local typeByte = resourceType
	if resourceType == "bank" then
		typeByte = RESOURCE_BANK
	elseif resourceType == "inventory" then
		typeByte = RESOURCE_INVENTORY
	elseif resourceType == "prey" then
		typeByte = RESOURCE_PREY
	end

	return sendResourceBalance(self, typeByte, value or 0)
end

local function sendPreyBalances(player)
	if not supportsCustomNetwork(player) then
		return false
	end

	local prey = getPlayerPrey(player)
	local bank = player:getBankBalance()
	local inventory = player:getMoney()
	local wildcards = (prey and prey.wildcards) or getPlayerBonusRerolls(player)

	player:sendResource("prey", wildcards)
	player:sendResource("bank", bank)
	player:sendResource("inventory", inventory)

	if PreySystem.cachedBalances then
		PreySystem.cachedBalances[player:getId()] = {
			bank = bank,
			inventory = inventory,
			prey = wildcards,
		}
	end
	return true
end

local function sendError(player, message)
	if supportsCustomNetwork(player) and usesFonticakPreyProtocol(player) then
		local out = NetworkMessage(player)
		out:addByte(PREY_OPCODE_SEND)
		out:addByte(PREY_SEND_ERROR)
		out:addString(message or "")
		out:sendToPlayer(player)
		return false
	end
	player:sendTextMessage(MESSAGE_STATUS_SMALL, message)
	return false
end

local function requirePreySlotUnlocked(player, slot)
	if isPreySlotUnlocked(player, slot) then
		return true
	end

	return sendError(player, "This Prey slot is locked.")
end

local function getMonsterOutfit(name)
	local monsterType = name and name ~= "" and MonsterType(name)
	if not monsterType then
		return {
			lookType = 21,
			lookHead = 0,
			lookBody = 0,
			lookLegs = 0,
			lookFeet = 0,
			lookAddons = 0,
		}
	end

	local outfit = monsterType:outfit()
	return {
		lookType = outfit.lookType or 21,
		lookTypeEx = outfit.lookTypeEx or 0,
		lookHead = outfit.lookHead or 0,
		lookBody = outfit.lookBody or 0,
		lookLegs = outfit.lookLegs or 0,
		lookFeet = outfit.lookFeet or 0,
		lookAddons = outfit.lookAddons or 0,
	}
end

local function getMonsterRaceId(name)
	local monsterType = name and name ~= "" and MonsterType(name)
	if not monsterType then
		return nil
	end

	local raceId = tonumber(monsterType:raceId()) or 0
	if raceId <= 0 or raceId > 0xFFFF then
		return nil
	end
	return raceId
end

local function writeMonster(out, name)
	out:addString(name or "")

	local outfit = getMonsterOutfit(name)
	-- Fonticak client reads outfit as U16 + 5 bytes (head/body/legs/feet/addons).
	out:addU16(outfit.lookType or 0)
	out:addByte(outfit.lookHead or 0)
	out:addByte(outfit.lookBody or 0)
	out:addByte(outfit.lookLegs or 0)
	out:addByte(outfit.lookFeet or 0)
	out:addByte(outfit.lookAddons or 0)
end

local function getListRerollCost(player)
	return player:getLevel() * PREY_LIST_REROLL_COST_PER_LEVEL
end

local function getPlayerTotalGold(player)
	return math.max(0, tonumber(player:getMoney()) or 0) + math.max(0, tonumber(player:getBankBalance()) or 0)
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

local function getTimeUntilFreeReroll(slotData)
	return math.max(0, math.ceil(((slotData.reroll_at or 0) - os.time()) / 60))
end

local function getNativeBonusType(slotData)
	if not slotData or slotData.bonus_type == PREY_BONUS_NONE then
		return PREY_NATIVE_BONUS_NONE
	end
	return math.max(0, slotData.bonus_type - 1)
end

local function getNativeBonusValue(slotData)
	if not slotData or slotData.bonus_type == PREY_BONUS_NONE then
		return 0
	end
	return math.max(0, slotData.bonus_value or 0)
end

local function getNativeBonusGrade(slotData)
	if not slotData or slotData.bonus_type == PREY_BONUS_NONE then
		return 0
	end
	return math.max(1, math.min(10, math.ceil((slotData.bonus_value or 0) / 5)))
end

local function normalizeSlot(slotData)
	if slotData.state == PREY_STATE_EMPTY then
		slotData.state = PREY_STATE_LIST_SELECTION
	end

	-- An inactive slot that never held a creature should offer a fresh list
	-- instead of rendering blank when the window is opened.
	if slotData.state == PREY_STATE_INACTIVE and (slotData.monster_name or "") == "" then
		slotData.state = PREY_STATE_LIST_SELECTION
		slotData.bonus_type = PREY_BONUS_NONE
		slotData.bonus_value = 0
		slotData.time_left = 0
	end

	if slotData.state == PREY_STATE_ACTIVE and ((slotData.monster_name or "") == "" or slotData.time_left <= 0 or slotData.bonus_type == PREY_BONUS_NONE or #(slotData.list_monsters or {}) > 0) then
		slotData.state = PREY_STATE_LIST_SELECTION
		slotData.monster_name = ""
		slotData.bonus_type = PREY_BONUS_NONE
		slotData.bonus_value = 0
		slotData.time_left = 0
	end
end

local getOtherSlotMonsters
local buildWildcardRaceIds
local getPreyMonsterNameByRaceId
local preyMonsterNamesByRaceId

local function ensureSelectionList(player, slot, slotData)
	if slotData.state ~= PREY_STATE_LIST_SELECTION then
		return false
	end

	if #(slotData.list_monsters or {}) > 0 then
		return false
	end

	local prey = getPlayerPrey(player)
	slotData.list_monsters = PreyMonsters.generateList(player:getLevel(), getOtherSlotMonsters(player, prey, slot))
	return true
end

local function writeFonticakSlot(out, player, slot, slotData)
	normalizeSlot(slotData)

	local unlocked = isPreySlotUnlocked(player, slot)
	out:addByte(unlocked and slotData.state or PREY_STATE_EMPTY)
	out:addU32(unlocked and getTimeUntilFreeReroll(slotData) or 0)

	if not unlocked then
		return
	end

	if slotData.state == PREY_STATE_LIST_SELECTION then
		ensureSelectionList(player, slot, slotData)
		local list = slotData.list_monsters or {}
		out:addByte(#list)
		for _, name in ipairs(list) do
			writeMonster(out, name)
		end
	elseif slotData.state == PREY_STATE_BONUS_SELECTION then
		writeMonster(out, slotData.monster_name)
	elseif slotData.state == PREY_STATE_ACTIVE then
		writeMonster(out, slotData.monster_name)
		out:addByte(slotData.bonus_type or PREY_BONUS_NONE)
		out:addByte(math.max(0, math.min(255, slotData.bonus_value or 0)))
		out:addU32(slotData.time_left or 0)
		out:addByte(getPreyLockType(player, slot))
	elseif slotData.state == PREY_STATE_INACTIVE then
		writeMonster(out, slotData.monster_name)
	else
		-- Wildcard selection / unknown states: expose a fresh list so the slot
		-- never renders blank in the Fonticak client.
		slotData.state = PREY_STATE_LIST_SELECTION
		ensureSelectionList(player, slot, slotData)
		local list = slotData.list_monsters or {}
		out:addByte(#list)
		for _, name in ipairs(list) do
			writeMonster(out, name)
		end
	end
end

local function sendFonticakFullPrey(player, sendBalances)
	if not supportsCustomNetwork(player) then
		return false
	end

	local prey = getPlayerPrey(player)
	local out = NetworkMessage(player)
	out:addByte(PREY_OPCODE_SEND)
	out:addByte(PREY_SEND_FULL)
	out:addByte(math.min(getPlayerBonusRerolls(player), PREY_MAX_WILDCARDS))
	out:addU32(getListRerollCost(player))
	for slot = 0, PREY_SLOTS - 1 do
		writeFonticakSlot(out, player, slot, prey.slots[slot])
	end
	out:addU64(player:getBankBalance())
	out:addU64(player:getMoney())
	syncPreyCombatBonuses(player, prey)
	local sent = out:sendToPlayer(player)
	if sendBalances ~= false then
		sendPreyBalances(player)
	end
	return sent
end

local function sendFonticakSlotUpdate(player, slot, save)
	if not supportsCustomNetwork(player) then
		return false
	end

	local prey = getPlayerPrey(player)
	local out = NetworkMessage(player)
	out:addByte(PREY_OPCODE_SEND)
	out:addByte(PREY_SEND_UPDATE)
	out:addByte(math.min(getPlayerBonusRerolls(player), PREY_MAX_WILDCARDS))
	out:addU32(getListRerollCost(player))
	out:addByte(slot)
	writeFonticakSlot(out, player, slot, prey.slots[slot])
	out:addU64(player:getBankBalance())
	out:addU64(player:getMoney())
	syncPreyCombatBonuses(player, prey)
	local sent = out:sendToPlayer(player)
	if save ~= false then
		saveSlotToDB(player:getGuid(), slot, prey.slots[slot])
	end
	return sent
end

-- ================= Astra native protocol =================
-- AstraClient (Tibia-style prey UI) expects one 0xE8 message per slot,
-- 0xE9 for prices and 0xE7 for the per-second time-left ticks. Layout and
-- field widths match AstraClient modules/game_prey/prey.lua.

local function writeAstraMonster(out, name)
	out:addString(name or "")

	local outfit = getMonsterOutfit(name)
	out:addU16(outfit.lookType or 0)
	if (outfit.lookType or 0) == 0 then
		out:addRawItemId(outfit.lookTypeEx or 0)
		return
	end
	out:addByte(outfit.lookHead or 0)
	out:addByte(outfit.lookBody or 0)
	out:addByte(outfit.lookLegs or 0)
	out:addByte(outfit.lookFeet or 0)
	out:addByte(outfit.lookAddons or 0)
end

-- includeAstraExtensions: AstraClient reads an extra lock-type byte after the
-- free-reroll timer (and a price on locked slots), and its wildcard payload
-- carries raceId + monster name/outfit. Other native clients (CrystalOTC)
-- parse the plain Tibia layout on protocol <= 8.60 and would desync if those
-- extra bytes were present.
local function writeAstraSlot(out, player, slot, slotData, includeAstraExtensions)
	out:addByte(slot)
	if not isPreySlotUnlocked(player, slot) then
		out:addByte(PREY_NATIVE_STATE_LOCKED)
		out:addByte(PREY_NATIVE_UNLOCK_STORE)
		out:addU16(0)
		if includeAstraExtensions then
			out:addByte(getPreyLockType(player, slot))
			out:addU32(PREY_PERMANENT_SLOT_COST)
		end
		return
	end

	normalizeSlot(slotData)
	ensureSelectionList(player, slot, slotData)
	if slotData.state == PREY_STATE_LIST_SELECTION then
		out:addByte(PREY_NATIVE_STATE_SELECTION)
		local list = slotData.list_monsters or {}
		out:addByte(#list)
		for _, name in ipairs(list) do
			writeAstraMonster(out, name)
		end
	elseif slotData.state == PREY_STATE_WILDCARD_SELECTION then
		local raceIds = buildWildcardRaceIds(player, getPlayerPrey(player), slot)
		if includeAstraExtensions then
			-- Astra state 6: raceId + monster name + outfit for each entry.
			out:addByte(PREY_NATIVE_STATE_WILDCARD_WITH_MONSTERS)
			out:addU16(#raceIds)
			for _, raceId in ipairs(raceIds) do
				out:addU16(raceId)
				writeAstraMonster(out, getPreyMonsterNameByRaceId(raceId))
			end
		else
			-- CrystalOTC wildcard selection: bonus fields then plain race ids.
			out:addByte(PREY_NATIVE_STATE_WILDCARD_WITH_MONSTERS)
			out:addByte(getNativeBonusType(slotData))
			out:addU16(getNativeBonusValue(slotData))
			out:addByte(getNativeBonusGrade(slotData))
			out:addU16(#raceIds)
			for _, raceId in ipairs(raceIds) do
				out:addU16(raceId)
			end
		end
	elseif slotData.state == PREY_STATE_ACTIVE then
		out:addByte(PREY_NATIVE_STATE_ACTIVE)
		writeAstraMonster(out, slotData.monster_name)
		out:addByte(getNativeBonusType(slotData))
		out:addU16(getNativeBonusValue(slotData))
		out:addByte(getNativeBonusGrade(slotData))
		out:addU16(slotData.time_left)
	else
		out:addByte(PREY_NATIVE_STATE_INACTIVE)
	end
	out:addU16(getTimeUntilFreeReroll(slotData))
	if includeAstraExtensions then
		out:addByte(getPreyLockType(player, slot))
	end
end

local function sendAstraPrices(player)
	local out = NetworkMessage(player)
	out:addByte(PREY_NATIVE_OPCODE_PRICES)
	out:addU32(getListRerollCost(player))
	return out:sendToPlayer(player)
end

local function sendAstraFullPrey(player, sendBalances)
	local prey = getPlayerPrey(player)
	for slot = 0, PREY_SLOTS - 1 do
		local out = NetworkMessage(player)
		out:addByte(PREY_NATIVE_OPCODE_DATA)
		writeAstraSlot(out, player, slot, prey.slots[slot], isAstraClient(player))
		out:sendToPlayer(player)
	end
	syncPreyCombatBonuses(player, prey)
	sendAstraPrices(player)
	if sendBalances ~= false then
		sendPreyBalances(player)
	end
	return true
end

local function sendAstraSlotUpdate(player, slot, save)
	local prey = getPlayerPrey(player)
	local out = NetworkMessage(player)
	out:addByte(PREY_NATIVE_OPCODE_DATA)
	writeAstraSlot(out, player, slot, prey.slots[slot], isAstraClient(player))
	syncPreyCombatBonuses(player, prey)
	local sent = out:sendToPlayer(player)
	if save ~= false then
		saveSlotToDB(player:getGuid(), slot, prey.slots[slot])
	end
	return sent
end

local function sendAstraTimeLeft(player, slot, timeLeft)
	local out = NetworkMessage(player)
	out:addByte(PREY_NATIVE_OPCODE_TIME_LEFT)
	out:addByte(slot)
	out:addU16(math.max(0, math.min(0xFFFF, timeLeft or 0)))
	return out:sendToPlayer(player)
end

-- ================= Dispatch by client =================
local function sendFullPrey(player, sendBalances)
	if not supportsCustomNetwork(player) then
		return false
	end
	if usesFonticakPreyProtocol(player) then
		return sendFonticakFullPrey(player, sendBalances)
	end
	return sendAstraFullPrey(player, sendBalances)
end

local function sendSlotUpdate(player, slot, save)
	if not supportsCustomNetwork(player) then
		return false
	end
	if usesFonticakPreyProtocol(player) then
		return sendFonticakSlotUpdate(player, slot, save)
	end
	return sendAstraSlotUpdate(player, slot, save)
end

getOtherSlotMonsters = function(player, prey, excludedSlot)
	local names = {}
	for slot = 0, PREY_SLOTS - 1 do
		if slot ~= excludedSlot and isPreySlotUnlocked(player, slot) then
			local slotData = prey.slots[slot]
			if slotData.monster_name and slotData.monster_name ~= "" then
				table.insert(names, slotData.monster_name)
			end
			for _, name in ipairs(slotData.list_monsters or {}) do
				table.insert(names, name)
			end
		end
	end
	return names
end

local function isMonsterUsedByOtherSlot(player, prey, excludedSlot, monsterName)
	local lowerName = (monsterName or ""):lower()
	for slot = 0, PREY_SLOTS - 1 do
		if slot ~= excludedSlot and isPreySlotUnlocked(player, slot) then
			local slotData = prey.slots[slot]
			if (slotData.monster_name or ""):lower() == lowerName then
				return true
			end
		end
	end
	return false
end

local function isWildcardRaceAvailable(player, prey, slot, raceId)
	for _, availableRaceId in ipairs(buildWildcardRaceIds(player, prey, slot)) do
		if availableRaceId == raceId then
			return true
		end
	end
	return false
end

getPreyMonsterNameByRaceId = function(raceId)
	raceId = tonumber(raceId) or 0
	if raceId <= 0 then
		return nil
	end

	if not preyMonsterNamesByRaceId then
		preyMonsterNamesByRaceId = {}
		for _, name in ipairs(PreyMonsters.getAllNames()) do
			local monsterRaceId = getMonsterRaceId(name)
			if monsterRaceId then
				preyMonsterNamesByRaceId[monsterRaceId] = name
			end
		end
	end

	return preyMonsterNamesByRaceId[raceId]
end

buildWildcardRaceIds = function(player, prey, slot)
	local raceIds = {}
	local seen = {}
	local names = PreyMonsters.getAllNames(player:getLevel(), getOtherSlotMonsters(player, prey, slot))
	for _, name in ipairs(names) do
		local raceId = getMonsterRaceId(name)
		if raceId and not seen[raceId] then
			seen[raceId] = true
			table.insert(raceIds, raceId)
		end
	end

	table.sort(raceIds)
	return raceIds
end

local function initializeSlot(player, slot)
	if not isPreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	if slotData.state ~= PREY_STATE_EMPTY then
		return false
	end

	slotData.state = PREY_STATE_LIST_SELECTION
	slotData.monster_name = ""
	slotData.bonus_type = PREY_BONUS_NONE
	slotData.bonus_value = 0
	slotData.time_left = 0
	slotData.list_monsters = PreyMonsters.generateList(player:getLevel(), getOtherSlotMonsters(player, prey, slot))
	slotData.reroll_at = 0
	slotData.list_reroll_used = false
	return true
end

local function initializeEmptySlots(player)
	local changed = false
	local prey = getPlayerPrey(player)
	for slot = 0, PREY_SLOTS - 1 do
		if isPreySlotUnlocked(player, slot) and initializeSlot(player, slot) then
			saveSlotToDB(player:getGuid(), slot, prey.slots[slot])
			changed = true
		end
	end
	return changed
end

local openHandler = PacketHandler(PREY_OPCODE_OPEN)
function openHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	PreySystem.openWindows[player:getId()] = true
	initializeEmptySlots(player)
	sendFullPrey(player)
	saveAllSlots(player)
end
openHandler:register()

local selectHandler = PacketHandler(PREY_OPCODE_SELECT)
function selectHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	if msg:len() - msg:tell() < 2 then
		return
	end

	local slot = msg:getByte()
	local listIndex = msg:getByte()
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	if slotData.state ~= PREY_STATE_LIST_SELECTION then
		return sendError(player, "This slot is not in list selection.")
	end

	if listIndex >= #(slotData.list_monsters or {}) then
		return sendError(player, "Invalid list index.")
	end

	slotData.state = PREY_STATE_BONUS_SELECTION
	slotData.monster_name = slotData.list_monsters[listIndex + 1]
	slotData.list_monsters = {}
	sendSlotUpdate(player, slot)

	local playerId = player:getId()
	addEvent(function()
		local delayedPlayer = Player(playerId)
		if not delayedPlayer then
			return
		end

		local delayedPrey = getPlayerPrey(delayedPlayer)
		local delayedSlot = delayedPrey.slots[slot]
		if delayedSlot.state ~= PREY_STATE_BONUS_SELECTION then
			return
		end

		delayedSlot.bonus_type = rollBonusType()
		delayedSlot.bonus_value = rollBonusValue(nil)
		delayedSlot.time_left = PREY_DURATION_SECS
		delayedSlot.state = PREY_STATE_ACTIVE
		sendSlotUpdate(delayedPlayer, slot)
		sendActiveBonusMessage(delayedPlayer, delayedSlot)
	end, 300)
end
selectHandler:register()

local listRerollHandler = PacketHandler(PREY_OPCODE_LIST_REROLL)
function listRerollHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	if msg:len() - msg:tell() < 1 then
		return
	end

	local slot = msg:getByte()
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	local now = os.time()
	local isFree = not slotData.list_reroll_used or now >= slotData.reroll_at

	if isFree then
		slotData.list_reroll_used = true
		slotData.reroll_at = now + PREY_REROLL_CD
	else
		local cost = getListRerollCost(player)
		if getPlayerTotalGold(player) < cost then
			return sendError(player, string.format(
				"You need %d gold in your inventory or bank to reroll the list (next free reroll in %d minutes).",
				cost,
				math.ceil((slotData.reroll_at - now) / 60)
			))
		end

		if not removePlayerGold(player, cost) then
			return sendError(player, "Failed to remove gold.")
		end
	end

	local newList = PreyMonsters.generateList(player:getLevel(), getOtherSlotMonsters(player, prey, slot))
	if #newList < 1 then
		return sendError(player, "Could not generate a monster list.")
	end

	slotData.state = PREY_STATE_LIST_SELECTION
	slotData.monster_name = ""
	slotData.bonus_type = PREY_BONUS_NONE
	slotData.bonus_value = 0
	slotData.time_left = 0
	slotData.list_monsters = newList
	sendSlotUpdate(player, slot)
	sendPreyBalances(player)
end
listRerollHandler:register()

local clearHandler = PacketHandler(PREY_OPCODE_CLEAR)
function clearHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	if msg:len() - msg:tell() < 1 then
		return
	end

	local slot = msg:getByte()
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	prey.slots[slot] = defaultSlot()
	sendSlotUpdate(player, slot)
end
clearHandler:register()

local autoBonusHandler = PacketHandler(PREY_OPCODE_TOGGLE_AUTO)
function autoBonusHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	if msg:len() - msg:tell() < 2 then
		return
	end

	local slot = msg:getByte()
	local enabled = msg:getByte() ~= 0
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	setStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot, enabled)
	if enabled then
		setStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot, false)
	end
	sendSlotUpdate(player, slot)
end
autoBonusHandler:register()

local lockPreyHandler = PacketHandler(PREY_OPCODE_TOGGLE_LOCK)
function lockPreyHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "fonticak")
	if msg:len() - msg:tell() < 2 then
		return
	end

	local slot = msg:getByte()
	local enabled = msg:getByte() ~= 0
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	setStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot, enabled)
	if enabled then
		setStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot, false)
	end
	sendSlotUpdate(player, slot)
end
lockPreyHandler:register()

local function playerIsInCombat(player)
	if player.isInCombat then
		return player:isInCombat()
	end
	return player:getCondition(CONDITION_INFIGHT, CONDITIONID_DEFAULT) or player:getCondition(CONDITION_INFIGHT, CONDITIONID_COMBAT)
end

local preyTickToken = 0

local function preyTick()
	if PreySystem._tickToken ~= preyTickToken then
		return
	end

	for _, player in ipairs(Game.getPlayers()) do
		if playerIsInCombat(player) then
			local prey = getPlayerPrey(player)
			if prey then
				local changed = false
				for slot = 0, PREY_SLOTS - 1 do
					local slotData = prey.slots[slot]
					if isPreySlotUnlocked(player, slot) and slotData.state == PREY_STATE_ACTIVE and slotData.time_left > 0 then
						slotData.time_left = math.max(slotData.time_left - 1, 0)
						changed = true
						if slotData.time_left == 0 then
							local locked = getStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot)
							local autoBonus = getStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot)
							if locked and autoBonus then
								setStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot, false)
								autoBonus = false
							end

							if locked then
								if prey.wildcards >= PREY_LOCK_COST then
									prey.wildcards = setPlayerBonusRerolls(player, prey.wildcards - PREY_LOCK_COST)
									slotData.time_left = PREY_DURATION_SECS
									slotData.state = PREY_STATE_ACTIVE
								else
									setStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot, false)
									slotData.state = PREY_STATE_INACTIVE
								end
							elseif autoBonus then
								if prey.wildcards >= PREY_AUTO_BONUS_COST then
									prey.wildcards = setPlayerBonusRerolls(player, prey.wildcards - PREY_AUTO_BONUS_COST)
									rerollBonus(slotData)
									slotData.time_left = PREY_DURATION_SECS
									slotData.state = PREY_STATE_ACTIVE
									sendActiveBonusMessage(player, slotData)
								else
									setStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot, false)
									slotData.state = PREY_STATE_INACTIVE
								end
							else
								slotData.state = PREY_STATE_INACTIVE
							end
							sendSlotUpdate(player, slot)
						else
							if usesNativePreyProtocol(player) then
								sendAstraTimeLeft(player, slot, slotData.time_left)
							elseif slotData.time_left % 60 == 0 then
								sendSlotUpdate(player, slot, false)
							end
						end
					end
				end

				if changed then
					prey.saveTicker = (prey.saveTicker or 0) + 1
					if prey.saveTicker >= 60 then
						saveAllSlots(player)
						prey.saveTicker = 0
					end
				end
			end
		end
	end

	addEvent(preyTick, PREY_TICK_INTERVAL)
end

PreySystem._tickToken = (PreySystem._tickToken or 0) + 1
preyTickToken = PreySystem._tickToken
addEvent(preyTick, PREY_TICK_INTERVAL)

-- Push the shared resource balances periodically so the prey window
-- refreshes while open without lagging the server.
-- Only sync players who currently have the prey window open, and only
-- when the values have actually changed.
local PREY_BALANCE_SYNC_INTERVAL = 3000
local preyBalanceSyncToken = 0

PreySystem.openWindows = PreySystem.openWindows or {}
PreySystem.cachedBalances = PreySystem.cachedBalances or {}

local function preyBalanceSync()
	if PreySystem._balanceSyncToken ~= preyBalanceSyncToken then
		return
	end

	for playerId, _ in pairs(PreySystem.openWindows) do
		local player = Player(playerId)
		if not player then
			PreySystem.openWindows[playerId] = nil
			PreySystem.cachedBalances[playerId] = nil
		elseif supportsCustomNetwork(player) then
			local cached = PreySystem.cachedBalances[playerId]
			local bank = player:getBankBalance()
			local inventory = player:getMoney()
			local wildcards = getPlayerBonusRerolls(player)

			if not cached then
				player:sendResource("bank", bank)
				player:sendResource("inventory", inventory)
				player:sendResource("prey", wildcards)
				PreySystem.cachedBalances[playerId] = {
					bank = bank,
					inventory = inventory,
					prey = wildcards,
				}
			else
				if cached.bank ~= bank then
					player:sendResource("bank", bank)
					cached.bank = bank
				end
				if cached.inventory ~= inventory then
					player:sendResource("inventory", inventory)
					cached.inventory = inventory
				end
				if cached.prey ~= wildcards then
					player:sendResource("prey", wildcards)
					cached.prey = wildcards
				end
			end
		end
	end

	addEvent(preyBalanceSync, PREY_BALANCE_SYNC_INTERVAL)
end

PreySystem._balanceSyncToken = (PreySystem._balanceSyncToken or 0) + 1
preyBalanceSyncToken = PreySystem._balanceSyncToken
addEvent(preyBalanceSync, PREY_BALANCE_SYNC_INTERVAL)

local loginEvent = CreatureEvent("PreySystemLogin")
function loginEvent.onLogin(player)
	local prey = getPlayerPrey(player)
	syncPreyCombatBonuses(player, prey)
	player:registerEvent("PreySystemLogout")
	if supportsCustomNetwork(player) then
		sendPreyBalances(player)
	end
	return true
end
loginEvent:register()

local logoutEvent = CreatureEvent("PreySystemLogout")
function logoutEvent.onLogout(player)
	local playerId = player:getId()
	PreySystem.openWindows[playerId] = nil
	PreySystem.cachedBalances[playerId] = nil
	saveAllSlots(player)
	if player.clearPreyCombatBonuses then
		player:clearPreyCombatBonuses()
	end
	preyCache[playerId] = nil
	preyNetworkMode[playerId] = nil
	return true
end
logoutEvent:register()

function PreySystem.getActiveNames(player)
	local names = {}
	local prey = preyCache[player:getId()]
	if not prey then return names end
	for slot = 0, PREY_SLOTS - 1 do
		local data = prey.slots[slot]
		if data and data.state == PREY_STATE_ACTIVE and data.time_left > 0 and isPreySlotUnlocked(player, slot) then
			names[slot + 1] = data.monster_name
		end
	end
	return names
end

function PreySystem.getBonus(player, monsterName)
	if not player or not monsterName or monsterName == "" then
		return nil
	end

	local prey = getPlayerPrey(player)
	local targetName = monsterName:lower()
	for slot = 0, PREY_SLOTS - 1 do
		local slotData = prey.slots[slot]
		if isPreySlotUnlocked(player, slot) and slotData.state == PREY_STATE_ACTIVE and slotData.time_left > 0 and (slotData.monster_name or ""):lower() == targetName then
			return slotData.bonus_type, slotData.bonus_value
		end
	end
	return nil
end

function PreySystem.addWildcards(player, amount)
	amount = tonumber(amount) or 0
	if amount <= 0 then
		return false
	end

	local prey = getPlayerPrey(player)
	prey.wildcards = setPlayerBonusRerolls(player, prey.wildcards + amount)
	-- Wildcards are authoritative after setPlayerBonusRerolls. Keep a failed
	-- client refresh from surfacing as failed delivery and refunding the Store.
	local notifyOk, notifyError = pcall(function()
		if PreySystem.openWindows[player:getId()] then
			sendFullPrey(player, false)
		end
		sendPreyBalances(player)
	end)
	if not notifyOk then
		local message = "[PreySystem] Wildcards delivered, but client refresh failed: " .. tostring(notifyError)
		if logger and logger.error then
			logger.error(message)
		else
			print(message)
		end
	end
	return true
end

function PreySystem.initSlot(player, slot)
	if slot < 0 or slot >= PREY_SLOTS then
		return false
	end
	if not isPreySlotUnlocked(player, slot) then
		return false
	end

	if initializeSlot(player, slot) then
		sendSlotUpdate(player, slot)
		return true
	end
	return false
end

local function nativeSelectMonster(player, slot, listIndex)
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	if not slotData or slotData.state ~= PREY_STATE_LIST_SELECTION then
		return sendError(player, "This slot is not in list selection.")
	end
	if listIndex < 0 or listIndex >= #(slotData.list_monsters or {}) then
		return sendError(player, "Invalid list index.")
	end

	slotData.state = PREY_STATE_BONUS_SELECTION
	slotData.monster_name = slotData.list_monsters[listIndex + 1]
	slotData.list_monsters = {}
	sendSlotUpdate(player, slot)

	local playerId = player:getId()
	addEvent(function()
		local delayedPlayer = Player(playerId)
		if not delayedPlayer then
			return
		end
		local delayedPrey = getPlayerPrey(delayedPlayer)
		local delayedSlot = delayedPrey.slots[slot]
		if delayedSlot.state ~= PREY_STATE_BONUS_SELECTION then
			return
		end
		delayedSlot.bonus_type = rollBonusType()
		delayedSlot.bonus_value = rollBonusValue(nil)
		delayedSlot.time_left = PREY_DURATION_SECS
		delayedSlot.state = PREY_STATE_ACTIVE
		sendSlotUpdate(delayedPlayer, slot)
		sendActiveBonusMessage(delayedPlayer, delayedSlot)
	end, 300)
end

local function nativeListReroll(player, slot)
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	local now = os.time()
	local isFree = not slotData.list_reroll_used or now >= slotData.reroll_at
	if isFree then
		slotData.list_reroll_used = true
		slotData.reroll_at = now + PREY_REROLL_CD
	else
		local cost = getListRerollCost(player)
		if not removePlayerGold(player, cost) then
			return sendError(player, "You do not have enough gold to reroll the prey list.")
		end
	end

	slotData.state = PREY_STATE_LIST_SELECTION
	slotData.monster_name = ""
	slotData.bonus_type = PREY_BONUS_NONE
	slotData.bonus_value = 0
	slotData.time_left = 0
	slotData.list_monsters = PreyMonsters.generateList(player:getLevel(), getOtherSlotMonsters(player, prey, slot))
	sendSlotUpdate(player, slot)
	sendPreyBalances(player)
end

local function nativeBonusReroll(player, slot)
	if slot < 0 or slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	if prey.wildcards < 1 then
		return sendError(player, "You do not have enough Prey Wildcards.")
	end

	local slotData = prey.slots[slot]
	if slotData.state ~= PREY_STATE_ACTIVE and slotData.state ~= PREY_STATE_BONUS_SELECTION then
		return sendError(player, "This slot does not have an active bonus to reroll.")
	end

	prey.wildcards = setPlayerBonusRerolls(player, prey.wildcards - 1)
	rerollBonus(slotData)
	slotData.time_left = PREY_DURATION_SECS
	slotData.state = PREY_STATE_ACTIVE
	sendSlotUpdate(player, slot)
	sendActiveBonusMessage(player, slotData)
	sendPreyBalances(player)
end

local function nativeRequestAllMonsters(player, slot)
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	if slotData.state == PREY_STATE_WILDCARD_SELECTION then
		return sendError(player, "You are already selecting a creature from the list.")
	end

	if prey.wildcards < PREY_LOCK_COST then
		return sendError(player, "You do not have enough Prey Wildcards.")
	end

	local raceIds = buildWildcardRaceIds(player, prey, slot)
	if #raceIds == 0 then
		return sendError(player, "Could not build the Prey creature list.")
	end

	prey.wildcards = setPlayerBonusRerolls(player, prey.wildcards - PREY_LOCK_COST)
	slotData.state = PREY_STATE_WILDCARD_SELECTION
	slotData.monster_name = ""
	slotData.list_monsters = {}
	slotData.time_left = 0
	sendSlotUpdate(player, slot)
	sendPreyBalances(player)
end

local function nativeChangeFromAll(player, slot, raceId)
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	local monsterName = getPreyMonsterNameByRaceId(raceId)
	if not monsterName then
		return sendError(player, "Invalid Prey creature.")
	end

	local prey = getPlayerPrey(player)
	local slotData = prey.slots[slot]
	if slotData.state ~= PREY_STATE_WILDCARD_SELECTION then
		return sendError(player, "There is no active Prey creature list for this slot.")
	end
	if not isWildcardRaceAvailable(player, prey, slot, raceId) then
		return sendError(player, "Invalid Prey creature.")
	end
	if isMonsterUsedByOtherSlot(player, prey, slot, monsterName) then
		return sendError(player, "This creature is already used by another Prey slot.")
	end

	slotData.monster_name = monsterName
	slotData.list_monsters = {}
	if slotData.bonus_type == PREY_BONUS_NONE or (slotData.bonus_value or 0) <= 0 then
		rerollBonus(slotData)
	end
	slotData.time_left = PREY_DURATION_SECS
	slotData.state = PREY_STATE_ACTIVE
	sendSlotUpdate(player, slot)
	sendActiveBonusMessage(player, slotData)
	sendPreyBalances(player)
end

local nativeRequestHandler = PacketHandler(PREY_NATIVE_OPCODE_REQUEST)
function nativeRequestHandler.onReceive(player, msg)
	setPreyNetworkMode(player, "native")
	PreySystem.openWindows[player:getId()] = true
	initializeEmptySlots(player)
	sendFullPrey(player)
	saveAllSlots(player)
end
nativeRequestHandler:register()

function PreySystem.grantPermanentSlot(player)
	if isPreySlotUnlocked(player, PREY_PERMANENT_SLOT) then
		return false, "This Prey slot is already unlocked."
	end

	-- A write that reports a failure may still have been applied (lost acknowledgement):
	-- the row tells, and an unknown outcome is never refunded.
	local saved, outcome = CoinPurchase.confirmedWrite(
		string.format(
			"INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES (%d, %d, 1) "
				.. "ON DUPLICATE KEY UPDATE `value` = 1",
			player:getGuid(), PREY_STORAGE_PERMANENT_SLOT
		),
		string.format(
			"SELECT COUNT(*) AS `n` FROM `player_storage` WHERE `player_id` = %d AND `key` = %d AND `value` = 1",
			player:getGuid(), PREY_STORAGE_PERMANENT_SLOT
		)
	)
	if not saved then
		return false, "The Prey slot could not be unlocked.", outcome
	end

	player:setStorageValue(PREY_STORAGE_PERMANENT_SLOT, 1)
	local refreshed, err = pcall(function()
		initializeSlot(player, PREY_PERMANENT_SLOT)
		sendFullPrey(player)
	end)
	if not refreshed and logger and logger.error then
		logger.error("[PreySystem] Failed to refresh the permanent slot after delivery: " .. tostring(err))
	end
	return true
end

local function unlockPermanentPreySlot(player, slot)
	if slot ~= PREY_PERMANENT_SLOT then
		return sendError(player, "This slot cannot be purchased.")
	end
	if isPreySlotUnlocked(player, slot) then
		sendFullPrey(player)
		return sendError(player, "This Prey slot is already unlocked.")
	end
	if player:getTibiaCoins() < PREY_PERMANENT_SLOT_COST then
		return sendError(player, string.format(
			"You need %d Tibia Coins to unlock this Prey slot permanently.",
			PREY_PERMANENT_SLOT_COST
		))
	end
	-- Refunds only a confirmed payment; an unconfirmed one is logged for the staff.
	local ok, err = CoinPurchase.pay(player, PREY_PERMANENT_SLOT_COST, PreySystem.grantPermanentSlot,
	                                 "Permanent Prey slot")
	if not ok then
		return sendError(player, err)
	end

	player:sendTextMessage(MESSAGE_STATUS_DEFAULT, "Your third Prey slot is now permanently unlocked.")
	return true
end

local nativeActionHandler = PacketHandler(PREY_NATIVE_OPCODE_ACTION)
function nativeActionHandler.onReceive(player, msg)
	local remaining = msg:len() - msg:tell()
	-- Legacy OTC clients send 0xEB with only the slot byte for a bonus reroll;
	-- native clients send slot + action. Both are handled here.
	if remaining == 1 then
		setPreyNetworkMode(player, "fonticak")
		return nativeBonusReroll(player, msg:getByte())
	end
	if remaining < 2 then
		return
	end

	local slot = msg:getByte()
	local action = msg:getByte()
	if action == PREY_NATIVE_ACTION_CLOSE then
		PreySystem.openWindows[player:getId()] = nil
		PreySystem.cachedBalances[player:getId()] = nil
		return true
	end

	setPreyNetworkMode(player, "native")
	if slot >= PREY_SLOTS then
		return sendError(player, "Invalid slot.")
	end
	if action == PREY_NATIVE_ACTION_UNLOCK_PERMANENT then
		return unlockPermanentPreySlot(player, slot)
	end
	if not requirePreySlotUnlocked(player, slot) then
		return false
	end

	if action == PREY_NATIVE_ACTION_LIST_REROLL then
		return nativeListReroll(player, slot)
	elseif action == PREY_NATIVE_ACTION_BONUS_REROLL then
		return nativeBonusReroll(player, slot)
	elseif action == PREY_NATIVE_ACTION_MONSTER_SELECTION then
		if msg:len() - msg:tell() < 1 then
			return
		end
		return nativeSelectMonster(player, slot, msg:getByte())
	elseif action == PREY_NATIVE_ACTION_REQUEST_ALL_MONSTERS then
		return nativeRequestAllMonsters(player, slot)
	elseif action == PREY_NATIVE_ACTION_CHANGE_FROM_ALL then
		if msg:len() - msg:tell() < 2 then
			return
		end
		return nativeChangeFromAll(player, slot, msg:getU16())
	elseif action == PREY_NATIVE_ACTION_LOCK_PREY then
		if msg:len() - msg:tell() < 1 then
			return
		end
		local option = msg:getByte()
		setStorageFlag(player, PREY_STORAGE_AUTO_BONUS_BASE, slot, option == 1)
		setStorageFlag(player, PREY_STORAGE_LOCK_BASE, slot, option == 2)
		return sendSlotUpdate(player, slot)
	end

	return sendError(player, "Unsupported prey action.")
end
nativeActionHandler:register()

PreySystem.sendWindow = sendFullPrey
PreySystem.sendSlots = sendFullPrey

local SUPPLY_STASH_ITEM_ID = ITEM_SUPPLY_STASH or 28750

local OPCODE_SUPPLY_STASH_REQUEST = 0x28
local OPCODE_SUPPLY_STASH_SEND = 0x29

local ACTION_OPEN = 1
local ACTION_STOW_ALL = 2
local ACTION_WITHDRAW = 3
local ACTION_STOW_ITEM = 4
local ACTION_STOW_CONTAINER = 5

local SUPPLY_STASH_MAX_UNIQUE_ITEMS = 1000
local SUPPLY_STASH_MAX_WITHDRAW = 100000
local SUPPLY_STASH_MAX_WITHDRAW_NON_STACKABLE = 100
local SUPPLY_STASH_DEPOT_BOX_FIRST = 1
local SUPPLY_STASH_DEPOT_BOX_LAST = 15
local SUPPLY_STASH_DETAILS_MARKER = 0x5354

local CATEGORY_ARMORS = 1
local CATEGORY_AMULETS = 2
local CATEGORY_BOOTS = 3
local CATEGORY_FOOD = 6
local CATEGORY_HELMETS = 7
local CATEGORY_LEGS = 8
local CATEGORY_OTHERS = 9
local CATEGORY_POTIONS = 10
local CATEGORY_RINGS = 11
local CATEGORY_RUNES = 12
local CATEGORY_SHIELDS = 13
local CATEGORY_TOOLS = 14
local CATEGORY_VALUABLES = 15
local CATEGORY_AMMUNITION = 16
local CATEGORY_AXES = 17
local CATEGORY_CLUBS = 18
local CATEGORY_DISTANCE = 19
local CATEGORY_SWORDS = 20
local CATEGORY_WANDS = 21
local CATEGORY_CREATURE_PRODUCTS = 24
local CATEGORY_FISTS = 25

local supplyStashDepotSessions = {}
local lastStowRequest = {}

local blockedItems = {}
for _, itemId in ipairs({
	_G.ITEM_GOLD_COIN,
	_G.ITEM_PLATINUM_COIN,
	_G.ITEM_CRYSTAL_COIN,
	_G.ITEM_GOLD_NUGGET,
	ITEM_MARKET,
	SUPPLY_STASH_ITEM_ID,
	ITEM_INBOX,
	ITEM_STORE_INBOX,
	ITEM_DEPOT
}) do
	if itemId then
		blockedItems[itemId] = true
	end
end

local function supportsCustomNetwork(player)
	return player and player.isUsingOtClient and player:isUsingOtClient()
end

local function tileHasSupplyStashAccess(tile)
	if not tile then
		return false
	end
	if tile:getItemByType(ITEM_TYPE_DEPOT) then
		return true
	end
	return tile.getItemById and tile:getItemById(SUPPLY_STASH_ITEM_ID) ~= nil
end

local function hasCurrentSupplyStashAccess(player)
	if not player then
		return false
	end

	local position = player:getPosition()
	local playerTile = Tile(position)
	if not playerTile or not playerTile:hasFlag(TILESTATE_PROTECTIONZONE) then
		return false
	end
	if tileHasSupplyStashAccess(playerTile) then
		return true
	end

	for x = -1, 1 do
		for y = -1, 1 do
			if x ~= 0 or y ~= 0 then
				local tile = Tile(Position(position.x + x, position.y + y, position.z))
				if tileHasSupplyStashAccess(tile) then
					return true
				end
			end
		end
	end
	return false
end

local function ensureSupplyStashAccess(player)
	if hasCurrentSupplyStashAccess(player) then
		return true
	end
	player:sendCancelMessage("Supply stash closed. You need to be near a depot.")
	return false
end

-- Get the ItemType corresponding to the provided item id or nil when the id is invalid or the item type does not exist.
-- @param itemId Number or string convertible to a number representing the item id.
-- @return The `ItemType` instance for the id, or `nil` if `itemId` is not a positive number or no item type exists for that id.
local function getItemType(itemId)
	itemId = tonumber(itemId) or 0
	if itemId <= 0 then
		return nil
	end

	local itemType = ItemType(itemId)
	if not itemType or itemType:getId() == 0 then
		return nil
	end
	return itemType
end

local function getCategoryFromName(name)
	name = (name or ""):lower()
	if name == "" then
		return CATEGORY_OTHERS
	end

	if name:find("sword", 1, true) or name:find("blade", 1, true) or name:find("sabre", 1, true) or name:find("katana", 1, true) then
		return CATEGORY_SWORDS
	elseif name:find("fist", 1, true) or name:find("claw", 1, true) or name:find("knuckle", 1, true) then
		return CATEGORY_FISTS
	elseif name:find("axe", 1, true) or name:find("hatchet", 1, true) then
		return CATEGORY_AXES
	elseif name:find("club", 1, true) or name:find("mace", 1, true) or name:find("hammer", 1, true) then
		return CATEGORY_CLUBS
	elseif name:find("bow", 1, true) or name:find("crossbow", 1, true) or name:find("spear", 1, true) then
		return CATEGORY_DISTANCE
	elseif name:find("wand", 1, true) or name:find("rod", 1, true) then
		return CATEGORY_WANDS
	elseif name:find("arrow", 1, true) or name:find("bolt", 1, true) then
		return CATEGORY_AMMUNITION
	elseif name:find("helmet", 1, true) or name:find("hat", 1, true) then
		return CATEGORY_HELMETS
	elseif name:find("armor", 1, true) or name:find("mail", 1, true) or name:find("plate", 1, true) then
		return CATEGORY_ARMORS
	elseif name:find("legs", 1, true) then
		return CATEGORY_LEGS
	elseif name:find("boots", 1, true) then
		return CATEGORY_BOOTS
	elseif name:find("shield", 1, true) then
		return CATEGORY_SHIELDS
	elseif name:find("amulet", 1, true) or name:find("necklace", 1, true) then
		return CATEGORY_AMULETS
	elseif name:find("potion", 1, true) or name:find("fluid", 1, true) then
		return CATEGORY_POTIONS
	elseif name:find("rune", 1, true) then
		return CATEGORY_RUNES
	elseif name:find("ring", 1, true) then
		return CATEGORY_RINGS
	elseif name:find("food", 1, true) or name:find("ham", 1, true) or name:find("meat", 1, true) or name:find("fish", 1, true) or name:find("bread", 1, true) then
		return CATEGORY_FOOD
	elseif name:find("rope", 1, true) or name:find("shovel", 1, true) or name:find("pick", 1, true) or name:find("machete", 1, true) then
		return CATEGORY_TOOLS
	elseif name:find("gem", 1, true) or name:find("crystal", 1, true) or name:find("pearl", 1, true) then
		return CATEGORY_VALUABLES
	end
	return CATEGORY_OTHERS
end

local function getSupplyItemCategory(itemType)
	local weaponType = itemType:getWeaponType()
	if weaponType == WEAPON_SWORD then
		return CATEGORY_SWORDS
	elseif weaponType == WEAPON_CLUB then
		return CATEGORY_CLUBS
	elseif weaponType == WEAPON_AXE then
		return CATEGORY_AXES
	elseif weaponType == WEAPON_DISTANCE then
		return CATEGORY_DISTANCE
	elseif weaponType == WEAPON_WAND then
		return CATEGORY_WANDS
	elseif weaponType == WEAPON_AMMO then
		return CATEGORY_AMMUNITION
	elseif weaponType == WEAPON_FIST then
		return CATEGORY_FISTS
	elseif weaponType == WEAPON_SHIELD then
		return CATEGORY_SHIELDS
	end

	if itemType:isRune() then
		return CATEGORY_RUNES
	elseif itemType:isHelmet() then
		return CATEGORY_HELMETS
	elseif itemType:isArmor() then
		return CATEGORY_ARMORS
	elseif itemType:isLegs() then
		return CATEGORY_LEGS
	elseif itemType:isBoots() then
		return CATEGORY_BOOTS
	elseif itemType:isNecklace() then
		return CATEGORY_AMULETS
	elseif itemType:isRing() then
		return CATEGORY_RINGS
	elseif (itemType.getDefaultPrice and itemType:getDefaultPrice() > 0) or itemType:getWorth() > 0 then
		return CATEGORY_VALUABLES
	end

	return getCategoryFromName(itemType:getName())
end

local function isSupplyItem(itemId)
	itemId = tonumber(itemId) or 0
	if itemId <= 0 or itemId > 0xFFFFFFFF or blockedItems[itemId] then
		return false
	end

	local itemType = getItemType(itemId)
	if not itemType then
		return false
	end

	local name = itemType:getName()
	if not name or name == "" then
		return false
	end

	if itemType:isCorpse() or itemType:isDoor() or itemType:isContainer() or itemType:isFluidContainer()
		or itemType:isMagicField() or itemType:isGroundTile() then
		return false
	end

	if CustomMarket and CustomMarket.isMarketCatalogItem then
		return CustomMarket.isMarketCatalogItem(itemId)
	end

	return itemType:isMovable() and itemType:isPickupable()
end

local function hasAnyAttribute(item, attributes)
	for _, attribute in ipairs(attributes) do
		if attribute and item:hasAttribute(attribute) then
			return true
		end
	end
	return false
end

local restrictedInstanceAttributes = {
	ITEM_ATTRIBUTE_ACTIONID,
	ITEM_ATTRIBUTE_UNIQUEID,
	ITEM_ATTRIBUTE_DESCRIPTION,
	ITEM_ATTRIBUTE_TEXT,
	ITEM_ATTRIBUTE_DATE,
	ITEM_ATTRIBUTE_WRITER,
	ITEM_ATTRIBUTE_NAME,
	ITEM_ATTRIBUTE_ARTICLE,
	ITEM_ATTRIBUTE_PLURALNAME,
	ITEM_ATTRIBUTE_WEIGHT,
	ITEM_ATTRIBUTE_ATTACK,
	ITEM_ATTRIBUTE_DEFENSE,
	ITEM_ATTRIBUTE_EXTRADEFENSE,
	ITEM_ATTRIBUTE_ARMOR,
	ITEM_ATTRIBUTE_HITCHANCE,
	ITEM_ATTRIBUTE_SHOOTRANGE,
	ITEM_ATTRIBUTE_OWNER,
	ITEM_ATTRIBUTE_CORPSEOWNER,
	ITEM_ATTRIBUTE_FLUIDTYPE,
	ITEM_ATTRIBUTE_DOORID,
	ITEM_ATTRIBUTE_WRAPID,
	ITEM_ATTRIBUTE_STOREITEM,
	ITEM_ATTRIBUTE_ATTACK_SPEED,
	ITEM_ATTRIBUTE_REWARDID
}

-- Returns the item's tier clamped to the range 0 through 10.
-- If `item` is nil or does not expose `getTier`, returns 0.
-- @param item The item instance (may be nil) which may implement `getTier`.
-- @return number The tier as an integer between 0 and 10 inclusive.
local function getItemTier(item)
	if item and item.getTier then
		return math.max(0, math.min(10, tonumber(item:getTier()) or 0))
	end
	return 0
end

-- Determines whether an item instance is eligible to be stored in the supply stash.
-- The check excludes containers, blocked or non-supply items, store/imbuement items, instances with restricted attributes,
-- items with decay/timestamp attributes, and items with duration or charges that are present but not at their item-type maximums.
-- @param item The item instance to evaluate.
-- @return `true` if the item meets all eligibility requirements for stowing in the supply stash, `false` otherwise.
local function isPristineSupplyItem(item)
	if not item or item:isContainer() then
		return false
	end

	local itemId = item:getId()
	if blockedItems[itemId] then
		return false
	end

	local itemType = getItemType(itemId)
	if not itemType or not isSupplyItem(itemId) then
		return false
	end

	if item.isStoreItem and item:isStoreItem() then
		return false
	end

	if item.hasImbuements and item:hasImbuements() then
		return false
	end

	if hasAnyAttribute(item, restrictedInstanceAttributes) then
		return false
	end

	if item:hasAttribute(ITEM_ATTRIBUTE_DURATION_TIMESTAMP) or item:hasAttribute(ITEM_ATTRIBUTE_DECAYSTATE) then
		return false
	end

	if item:hasAttribute(ITEM_ATTRIBUTE_DURATION) then
		local duration = tonumber(item:getAttribute(ITEM_ATTRIBUTE_DURATION)) or 0
		local maxDuration = math.max(tonumber(itemType:getDurationMin()) or 0, tonumber(itemType:getDurationMax()) or 0)
		if maxDuration <= 0 or duration < maxDuration then
			return false
		end
	end

	if item:hasAttribute(ITEM_ATTRIBUTE_CHARGES) then
		local charges = tonumber(item:getCharges()) or 0
		local maxCharges = tonumber(itemType:getCharges()) or 0
		if maxCharges <= 0 or charges < maxCharges then
			return false
		end
	end

	return true
end

local function normalizeDepotId(depotId)
	depotId = tonumber(depotId) or 0
	if depotId < 0 then
		return 0
	end
	if depotId > 0xFFFF then
		return 0xFFFF
	end
	return depotId
end

-- Obtains the player's last used depot ID and normalizes it to the range 0..0xFFFF.
-- @param player The player object to query.
-- @return The normalized depot ID (number between 0 and 65535). Returns 0 if the value is unavailable or an error occurs.
local function getPlayerLastDepotId(player)
	if player.getLastDepotId then
		local ok, depotId = pcall(function()
			return player:getLastDepotId()
		end)
		if ok then
			return normalizeDepotId(depotId)
		end
	end
	return 0
end

-- Set the active depot ID used for the player's supply stash session.
-- @param player The player whose supply stash session will be updated.
-- @param depotId The depot identifier to associate with the player; it will be normalized to the valid depot range.
local function setSupplyStashDepotId(player, depotId)
	supplyStashDepotSessions[player:getId()] = normalizeDepotId(depotId)
end

-- Get the active supply stash depot id for a player.
-- Returns the session depot id set for the player if present; otherwise returns the player's last depot id.
-- @param player The player object.
-- @return number The depot id (normalized to 0..65535).
local function getSupplyStashDepotId(player)
	local depotId = supplyStashDepotSessions[player:getId()]
	if depotId ~= nil then
		return depotId
	end
	return getPlayerLastDepotId(player)
end

-- Collects the player's depot box instances for the currently selected depot session.
-- @param player The player whose depot boxes will be retrieved.
-- @return An array of depot box objects for indices 1..15 that exist for the player's selected depot (may be empty).
local function getDepotBoxes(player)
	local boxes = {}
	local depotId = getSupplyStashDepotId(player)
	for boxIndex = SUPPLY_STASH_DEPOT_BOX_FIRST, SUPPLY_STASH_DEPOT_BOX_LAST do
		local box = player:getDepotBox(depotId, boxIndex)
		if box then
			boxes[#boxes + 1] = box
		end
	end
	return boxes
end

-- Retrieves stored supply stash rows for the given player, excluding entries with non-positive amounts and items that are not valid supply items.
-- @param player The player whose stash rows to fetch.
-- @return An array of tables { itemId = <number>, tier = <number>, amount = <number> } for each stored entry; `amount` is clamped to at most 0xFFFFFFFF.
local function getRows(player)
	local rows = {}
	for _, row in ipairs(Game.getSupplyStashRows(player:getGuid()) or {}) do
		if isSupplyItem(row.itemId) and row.amount > 0 then
			rows[#rows + 1] = row
		end
	end
	return rows
end

-- Serialize and send the player's supply stash (including per-item tier and metadata) to the client.
-- If the player does not support the custom network protocol, no message is sent.
-- @param player The player to receive the stash payload.
-- @return `true` if the stash message was sent to the player, `false` otherwise.
local function sendStash(player, refreshOnly)
	if not supportsCustomNetwork(player) then
		return false
	end

	local rows = getRows(player)
	local freeSlots = math.max(0, SUPPLY_STASH_MAX_UNIQUE_ITEMS - #rows)

	local msg = NetworkMessage(player)
	msg:addByte(OPCODE_SUPPLY_STASH_SEND)
	msg:addU16(math.min(#rows, 0xFFFF))
	local rowCount = math.min(#rows, 0xFFFF)
	for i = 1, rowCount do
		msg:addRawItemId(rows[i].itemId)
		msg:addU32(rows[i].amount)
		msg:addByte(rows[i].tier or 0)
	end
	-- Stow replies refresh an existing window, never reopen one that was closed.
	msg:addU16(math.min(freeSlots, 0x7FFF) + (refreshOnly and 0x8000 or 0))
	msg:addU16(SUPPLY_STASH_DETAILS_MARKER)
	msg:addU16(rowCount)
	for i = 1, rowCount do
		local itemType = getItemType(rows[i].itemId)
		msg:addRawItemId(rows[i].itemId)
		msg:addString(itemType and itemType:getName() or "")
		msg:addU16(itemType and getSupplyItemCategory(itemType) or CATEGORY_OTHERS)
		msg:addByte(itemType and itemType:isStackable() and 1 or 0)
		msg:addU32(itemType and itemType.getDefaultPrice and itemType:getDefaultPrice() or 0)
	end
	return msg:sendToPlayer(player)
end

local function collectSupplyItems(container, list)
	for _, item in ipairs(container:getItems(false)) do
		if item:isContainer() then
			collectSupplyItems(item, list)
		elseif isPristineSupplyItem(item) then
			list[#list + 1] = item
		end
	end
end

local function collectPlayerInventory(player, list)
	for slot = CONST_SLOT_HEAD, CONST_SLOT_AMMO do
		local item = player:getSlotItem(slot)
		if item then
			if item:isContainer() then
				collectSupplyItems(item, list)
			elseif isPristineSupplyItem(item) then
				local itemType = getItemType(item:getId())
				if itemType and itemType:isStackable() then
					list[#list + 1] = item
				end
			end
		end
	end
end

local function collectDepotItems(player, list)
	for _, box in ipairs(getDepotBoxes(player)) do
		collectSupplyItems(box, list)
	end
end

-- Determines whether the stash can accommodate the given additional unique item types without exceeding the maximum unique-item limit.
-- @param amounts Table whose keys are strings in the form "itemId:tier" representing types to add; values are ignored.
-- @return `true` if adding the unique keys in `amounts` to the player's current stored types stays within SUPPLY_STASH_MAX_UNIQUE_ITEMS, `false` otherwise.
local function canAddUniqueTypes(player, amounts)
	local rows = getRows(player)
	local storedTypes = {}
	for _, row in ipairs(rows) do
		storedTypes[row.itemId .. ":" .. (row.tier or 0)] = true
	end

	local newTypes = 0
	for key in pairs(amounts) do
		if not storedTypes[key] then
			newTypes = newTypes + 1
		end
	end
	return #rows + newTypes <= SUPPLY_STASH_MAX_UNIQUE_ITEMS
end

local function stowBatch(player, items, emptyMessage)
	if #items == 0 then
		player:sendCancelMessage(emptyMessage)
		return
	end

	local amounts = {}
	for _, item in ipairs(items) do
		local itemId = item:getId()
		local tier = getItemTier(item)
		local key = itemId .. ":" .. tier
		amounts[key] = true
	end

	if not canAddUniqueTypes(player, amounts) then
		player:sendCancelMessage("Your supply stash does not have enough free slots.")
		return
	end

	if Game.stowSupplyStash(player:getGuid(), items) ~= RETURNVALUE_NOERROR then
		player:sendCancelMessage("Could not store these items in your supply stash.")
		return
	end

	player:sendTextMessage(MESSAGE_STATUS_SMALL, "Supplies stowed.")
end

local function stowAll(player)
	local items = {}
	collectDepotItems(player, items)
	collectPlayerInventory(player, items)
	stowBatch(player, items, "Put stashable items in your backpack or Depot Locker boxes 1 to 15.")
	sendStash(player, true)
end

-- Checks whether the player has enough free capacity to carry the specified amount of an item type.
-- @param player The player whose free capacity is checked.
-- @param itemType The ItemType of the item being carried.
-- @param amount The quantity of the item to carry.
-- @return `true` if the player's free capacity is greater than or equal to the weight of the specified amount, `false` otherwise.
local function canCarry(player, itemType, amount)
	local weight = itemType:getWeight(amount)
	return player:getFreeCapacity() >= weight
end

-- Withdraws a specified quantity of an item (optionally a tier) from the player's supply stash and delivers it to the player.
-- @param player The player performing the withdrawal.
-- @param itemId The item type id to withdraw.
-- @param amount The number of items to withdraw (must be > 0 and ≤ SUPPLY_STASH_MAX_WITHDRAW).
-- @param tier The item tier to withdraw (integer clamped to 0..10).
-- @return `true` if the request was handled (success or user-facing failure), otherwise `false`.
local function withdraw(player, itemId, amount, tier)
	itemId = tonumber(itemId) or 0
	amount = math.floor(tonumber(amount) or 0)
	tier = math.max(0, math.min(10, tonumber(tier) or 0))

	if amount <= 0 or amount > SUPPLY_STASH_MAX_WITHDRAW then
		player:sendCancelMessage("Invalid amount.")
		sendStash(player)
		return true
	end
	if not isSupplyItem(itemId) then
		player:sendCancelMessage("This item cannot be withdrawn from the supply stash.")
		sendStash(player)
		return true
	end

	local itemType = getItemType(itemId)
	if itemType and not itemType:isStackable() and amount > SUPPLY_STASH_MAX_WITHDRAW_NON_STACKABLE then
		player:sendCancelMessage("You can withdraw at most 100 of this item at once.")
		sendStash(player)
		return true
	end

	if not canCarry(player, itemType, amount) then
		player:sendCancelMessage("You do not have enough capacity.")
		sendStash(player)
		return true
	end

	local result = Game.withdrawSupplyStash(player:getGuid(), itemId, amount, tier)
	if result == RETURNVALUE_NOTENOUGHROOM or result == RETURNVALUE_CONTAINERNOTENOUGHROOM then
		player:sendCancelMessage("You do not have enough room.")
	elseif result ~= RETURNVALUE_NOERROR then
		player:sendCancelMessage("Could not complete the supply stash withdrawal.")
	end
	sendStash(player)
	return true
end

-- Resolve the actual source on the server. Never credit a client-supplied amount.
local function stowFromPosition(player, msg, action)
	if not ensureSupplyStashAccess(player) or not NetworkGuard.canRead(msg, 8) then
		return
	end
	local source = NetworkGuard.readByte(msg)
	local slot = NetworkGuard.readByte(msg)
	local id = NetworkGuard.readItemId(msg)
	if not id or not NetworkGuard.canRead(msg, 4) then return end
	local tier = NetworkGuard.readByte(msg)
	local count = NetworkGuard.readU16(msg)
	local refresh = NetworkGuard.readByte(msg)
	local requestId = NetworkGuard.readU32(msg)
	if not requestId then
		player:sendCancelMessage("Update your client to stow items safely.")
		return
	end
	-- A successful removal can shift an identical stack into the same slot.
	-- Consume each sequence number once, before looking up the current occupant.
	local playerId = player:getId()
	if requestId <= (lastStowRequest[playerId] or 0) then return end
	lastStowRequest[playerId] = requestId

	local item
	if action == ACTION_STOW_CONTAINER and source == 0 then
		-- The header identifies the open container by its window id.
		item = player:getContainerById(slot)
	elseif source >= 64 and source < 80 then
		local cid = source - 64
		local container = player:getContainerById(cid)
		if container then
			item = container:getItem(player:getContainerIndex(cid) + slot)
		end
	elseif source >= CONST_SLOT_HEAD and source <= CONST_SLOT_AMMO then
		item = player:getSlotItem(source)
		if item and action == ACTION_STOW_ITEM and not ItemType(item:getId()):isStackable() then
			player:sendCancelMessage("Move equipped gear into a backpack before stowing it.")
			return
		end
	end
	if not item or item:getId() ~= id or getItemTier(item) ~= tier then
		player:sendCancelMessage("The item changed. Please try again.")
		return
	end
	if ItemType(id):isStackable() and item:getCount() ~= count then
		player:sendCancelMessage("Only whole stacks can be stowed. Check the stack and try again.")
		return
	end
	if action == ACTION_STOW_CONTAINER then
		local itemType = getItemType(id)
		if not item:isContainer() or not itemType or not itemType:isMovable() or not itemType:isPickupable() then
			player:sendCancelMessage("Select a portable container.")
			return
		end
		local items = {}
		collectSupplyItems(item, items)
		stowBatch(player, items, "This container has no stashable items.")
		if refresh == 1 then sendStash(player, true) end
		return
	end
	if not isPristineSupplyItem(item) then
		player:sendCancelMessage("This item cannot be stored in the supply stash.")
		return
	end
	if not canAddUniqueTypes(player, {[id .. ":" .. tier] = true}) then
		player:sendCancelMessage("Your supply stash does not have enough free slots.")
		return
	end
	-- Stash::stow checks ownership and saves the source removal and stash together.
	if Game.stowSupplyStash(player:getGuid(), {item}) ~= RETURNVALUE_NOERROR then
		player:sendCancelMessage("Could not stow this item. Check your backpack or depot.")
		return
	end
	player:sendTextMessage(MESSAGE_STATUS_SMALL, "Item stowed.")
	if refresh == 1 then sendStash(player, true) end
end

local handler = PacketHandler(OPCODE_SUPPLY_STASH_REQUEST)

-- Handles incoming supply stash request packets and dispatches open, stow-all, and withdraw actions.
-- Verifies the custom client and nearby depot access before changing stash contents.
-- @param player The player who sent the packet.
-- @param msg The incoming network message containing the action and any parameters.
-- @return `true` to indicate the packet was handled.
function handler.onReceive(player, msg)
	if not supportsCustomNetwork(player) then
		player:sendCancelMessage("The supply stash is only available on OTClient.")
		return true
	end

	local action = NetworkGuard.readByte(msg)
	if not action then
		return true
	end

	local cooldown = 300
	if action == ACTION_STOW_ALL or action == ACTION_STOW_CONTAINER then
		cooldown = 1000
	elseif action == ACTION_WITHDRAW then
		cooldown = 500
	end
	if not NetworkGuard.cooldown(player, "supply-stash:" .. action, cooldown) then
		if action == ACTION_STOW_ITEM or action == ACTION_STOW_CONTAINER then
			player:sendCancelMessage("Please wait before stowing another item.")
		end
		return true
	end

	if action == ACTION_OPEN then
		if not hasCurrentSupplyStashAccess(player) then
			player:sendCancelMessage("You need to be near a depot to open the supply stash.")
			return true
		end
		setSupplyStashDepotId(player, getPlayerLastDepotId(player))
		sendStash(player)
	elseif action == ACTION_STOW_ITEM or action == ACTION_STOW_CONTAINER then
		stowFromPosition(player, msg, action)
	elseif action == ACTION_STOW_ALL then
		if ensureSupplyStashAccess(player) then
			stowAll(player)
		end
	elseif action == ACTION_WITHDRAW then
		if not ensureSupplyStashAccess(player) then
			return true
		end
		if not NetworkGuard.canRead(msg, 6) then
			return true
		end

		local itemId = NetworkGuard.readItemId(msg)
		local amount = NetworkGuard.readU32(msg)
		if not itemId or not amount then
			return true
		end

		local tier = 0
		if NetworkGuard.canRead(msg, 1) then
			tier = NetworkGuard.readByte(msg) or 0
		end
		withdraw(player, itemId, amount, tier)
	else
		player:sendCancelMessage("Invalid supply stash action.")
	end
	return true
end

handler:register()

local supplyStashSessionCleanup = CreatureEvent("CustomSupplyStashSessionCleanup")
function supplyStashSessionCleanup.onLogout(player)
	supplyStashDepotSessions[player:getId()] = nil
	lastStowRequest[player:getId()] = nil
	return true
end
supplyStashSessionCleanup:register()

local supplyStashSessionInit = CreatureEvent("CustomSupplyStashSessionInit")
function supplyStashSessionInit.onLogin(player)
	lastStowRequest[player:getId()] = nil
	player:registerEvent("CustomSupplyStashSessionCleanup")
	return true
end
supplyStashSessionInit:register()

CustomSupplyStash = {
	open = function(player, depotId)
		if not supportsCustomNetwork(player) then
			return false
		end

		if not hasCurrentSupplyStashAccess(player) then
			player:sendCancelMessage("You need to be near a depot to open the supply stash.")
			return false
		end
		setSupplyStashDepotId(player, depotId or getPlayerLastDepotId(player))
		return sendStash(player)
	end
}

-- Shared by the door commands and the Cyclopedia. Only the server computes the charge.
HousePurchase = {}

local function guildReceipt(player, guild, house, price)
    local currentTime = os.time()
    local receipt = Game.createItem(ITEM_RECEIPT_SUCCESS, 1)
    if not receipt then
        return nil
    end

    local purchaseDate = os.date("%d %B %Y, %H:%M:%S", currentTime)

    local town = house:getTown()
    local townName = town and town:getName() or "Unknown"

    local receiptText = string.format(
        "Guild Bank Receipt\n\n" ..
        "Date: %s\n" ..
        "Type: Guildhall Purchase\n" ..
        "Category: House Rent\n\n" ..
        "Property: %s\n" ..
        "City: %s\n" ..
        "Amount Paid: %d gold\n\n" ..
        "Guild: %s\n" ..
        "Purchased by: %s\n\n" ..
        "This receipt is required to leave the guildhall.\n" ..
        "Keep it safe!",
        purchaseDate,
        house:getName(),
        townName,
        price,
        guild:getName(),
        player:getName()
    )

    receipt:setAttribute(ITEM_ATTRIBUTE_TEXT, receiptText)
    receipt:setAttribute(ITEM_ATTRIBUTE_DESCRIPTION,
        "Guild: " .. guild:getName() ..
        " | Property: " .. house:getName() ..
        " | City: " .. townName ..
        " | Purchased: " .. purchaseDate
    )

    receipt:setCustomAttribute("guildhall_receipt", 1)
    receipt:setCustomAttribute("guild_id", guild:getId())
    receipt:setCustomAttribute("house_id", house:getId())
    receipt:setCustomAttribute("town_id", town and town:getId() or 0)
    receipt:setCustomAttribute("purchase_time", currentTime)
    receipt:setCustomAttribute("buyer_guid", player:getGuid())

    return receipt
end

function HousePurchase.price(size)
    local rate = configManager.getNumber(configKeys.HOUSE_PRICE)
    if rate < 0 then return nil end
    return size * rate
end

function HousePurchase.isOccupied(house, guildhall)
    local ownerId = guildhall and house:getOwnerGuild() or house:getOwnerGuid()
    return ownerId > 0
end

-- Include expired auctions until startup settlement clears them. The native
-- purchase transaction rechecks the locked row before changing ownership.
local auctionCondition = "(`bid_end` <> 0 OR `highest_bidder` <> 0 OR `bid` <> 0 OR `last_bid` <> 0)"

function HousePurchase.loadPendingAuctions(callback)
    -- The marker distinguishes an empty set from a failed query.
    local query = "SELECT `id`, 1 AS `pending` FROM `houses` WHERE " .. auctionCondition .. MultiWorld.sqlFilter() ..
        " UNION ALL SELECT 0, 0"
    db.asyncStoreQuery(query, function(rows)
        if not rows then return callback(nil) end
        local auctions = {}
        repeat
            if result.getDataInt(rows, "pending") == 1 then
                auctions[result.getDataInt(rows, "id")] = true
            end
        until not result.next(rows)
        result.free(rows)
        callback(auctions)
    end)
end

local function hasPendingAuction(houseId)
    -- The aggregate returns one row even without a houses row, so nil means a failed query.
    local row = db.storeQuery("SELECT COALESCE(MAX(" .. auctionCondition .. "), 0) AS `pending` FROM `houses` WHERE `id` = " .. houseId .. MultiWorld.sqlFilter())
    if not row then return nil end
    local pending = result.getDataInt(row, "pending") == 1
    result.free(row)
    return pending
end

function HousePurchase.buy(player, house, guildhall, expectedPrice)
    if not house or house:getType() ~= (guildhall and HOUSE_TYPE_GUILDHALL or HOUSE_TYPE_NORMAL) then
        return false, "Invalid property. Refresh the house list."
    end
    local price = HousePurchase.price(house:getTileCount())
    if not price then return false, "House purchases are disabled." end
    if expectedPrice and price ~= expectedPrice then
        -- The client replaces the listing even after a rejected purchase.
        local blocked = hasPendingAuction(house:getId()) ~= false
        return false, "The price changed. Refresh the house list and confirm the new price.", blocked
    end
    local level = configManager.getNumber(configKeys.HOUSE_LEVEL)
    if player:getLevel() < level then
        return false, "You need level " .. level .. " or higher to buy this property."
    end
    if not player:isPremium() then return false, "You need a premium account." end

    if HousePurchase.isOccupied(house, guildhall) then
        return false, guildhall and "This guildhall already has an owner." or "This house already has an owner."
    end
    local pending = hasPendingAuction(house:getId())
    if pending == nil then
        return false, "Could not verify auction status. Please try again later.", true
    end
    if pending then
        return false, "This property is reserved for auction.", true
    end

    local result
    if guildhall then
        local guild = player:getGuild()
        if not guild then return false, "You are not in a guild." end
        if not (player:isGuildLeader() or player:isGuildVice()) then
            return false, "Only a guild leader or vice-leader can buy a guildhall."
        end
        local receipt = guildReceipt(player, guild, house, price)
        if not receipt then return false, "Could not create the required purchase receipt." end
        result = house:purchaseGuildhall(player, price, receipt)
    else
        if player:getHouse() then return false, "You are already the owner of a house." end
        if player:getMoney() + player:getBankBalance() < price then
            return false, "Not enough gold in your inventory and bank. Price: " .. price .. " gold."
        end
        result = house:purchaseHouse(player, price)
    end

    if result == "pending confirmation" then
        return false, "The purchase could not be confirmed. Contact an administrator before trying again."
    elseif result == "insufficient funds" then
        return false, guildhall and "Neither the guild bank nor you can cover the price." or "Not enough gold."
    elseif not result then
        return false, "Could not complete the purchase."
    end
    local message = "You bought " .. house:getName() .. " for " .. price .. " gold."
    if guildhall then
        message = message .. " Payment: " .. result .. ". Keep the receipt in your backpack or inbox."
    end
    return true, message
end

function HousePurchase.atDoor(player, guildhall)
    if configManager.getNumber(configKeys.HOUSE_PRICE) < 0 then return true end
    local position = player:getPosition()
    position:getNextPosition(player:getDirection())
    local tile = Tile(position)
    local house = tile and tile:getHouse()
    if not house then
        player:sendCancelMessage("Face the door of the property you want to buy.")
    elseif (house:getType() == HOUSE_TYPE_GUILDHALL) ~= guildhall then
        player:sendCancelMessage(guildhall and "This is a normal house. Use !buyhouse." or "This is a guildhall. Use !buygh.")
    else
        local success, message = HousePurchase.buy(player, house, guildhall)
        if success then
            player:sendTextMessage(MESSAGE_INFO_DESCR, message)
        else
            player:sendCancelMessage(message)
        end
    end
    return false
end

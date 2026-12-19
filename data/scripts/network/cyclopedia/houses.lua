-- OTC 8.60 Houses. Keep each list fragment below the network message limit.
-- Actions 1 and 2 used U32 prices. Only reply to clients requesting the U64 format.
local OPCODE, LIST, BUY, ERROR = 0x4D, 4, 5, 3
local BATCH = 64
local handler = PacketHandler(OPCODE)

local function response(player, action)
    local out = NetworkMessage(player)
    out:addByte(OPCODE)
    out:addByte(action)
    return out
end

local function reject(player, reason)
    local out = response(player, ERROR)
    out:addString(reason)
    out:sendToPlayer(player)
end

local function writeHouse(out, house, purchaseBlocked)
    local town = house:getTown()
    local guildhall = house:getType() == HOUSE_TYPE_GUILDHALL
    local size = house:getTileCount()
    local price = not purchaseBlocked and HousePurchase.price(size) or nil
    out:addU32(house:getId())
    out:addString(house:getName())
    out:addString(town and town:getName() or "Unknown")
    out:addByte(guildhall and 1 or 0)
    out:addByte(HousePurchase.isOccupied(house, guildhall) and 1 or 0)
    out:addString(house:getOwnerName() or "")
    out:addU16(size)
    out:addU16(house:getBedCount())
    out:addByte(price ~= nil and 1 or 0)
    if price ~= nil then out:addU64(price) end
    out:addPosition(house:getExitPosition())
end

local function sendList(player)
    local houses = Game.getHouses()
    local auctions = HousePurchase.pendingAuctions()
    for first = 1, math.max(1, #houses), BATCH do
        local last = math.min(first + BATCH - 1, #houses)
        local out = response(player, LIST)
        out:addByte(last == #houses and 1 or 0)
        out:addByte(last - first + 1)
        for i = first, last do
            local house = houses[i]
            writeHouse(out, house, not auctions or auctions[house:getId()])
        end
        out:sendToPlayer(player)
    end
end

function handler.onReceive(player, msg)
    if not player:isUsingOtClient() or player:isAccountManager() then return end
    local action = NetworkGuard.readByte(msg)
    if action == LIST then
        if not NetworkGuard.cooldown(player, "houseList", 1500) then
            return reject(player, "Please wait a moment before refreshing.")
        end
        return sendList(player)
    end
    -- House ID (U32), property kind (U8), confirmed price (U64).
    if action ~= BUY or not NetworkGuard.canRead(msg, 13) then return end
    if not NetworkGuard.cooldown(player, "housePurchase", 1000) then
        return reject(player, "Please wait before trying again.")
    end
    local house = House(msg:getU32())
    local kind = msg:getByte()
    local expectedPrice = msg:getU64()
    if not house or kind > 1 then
        return reject(player, "Invalid property. Refresh the list.")
    end
    local success, message, purchaseBlocked = HousePurchase.buy(player, house, kind == 1, expectedPrice)
    local out = response(player, BUY)
    out:addByte(success and 1 or 0)
    out:addString(message)
    writeHouse(out, house, purchaseBlocked)
    out:sendToPlayer(player)
end

handler:register()

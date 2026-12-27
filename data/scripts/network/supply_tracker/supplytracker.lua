local function getClientItemId(item)
	local itemId = item and item:getId()
	if not itemId then return 0 end
	local itemType = ItemType(itemId)
	return itemType and itemType:getClientId() or 0
end

function sendSupplyTracker(player, item)
    if not player or not item then return end
    player:recordPartySupply(item:getId())
    if not player:isUsingOtClient() then return end
    
    local out = NetworkMessage(player)
    out:addByte(0xCE) -- OPCODE_SUPPLY_TRACKER
    out:addRawItemId(getClientItemId(item))
    out:sendToPlayer(player)
end

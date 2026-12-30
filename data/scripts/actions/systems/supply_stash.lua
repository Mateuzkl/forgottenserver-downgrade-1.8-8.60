local SUPPLY_STASH_ITEM_ID = ITEM_SUPPLY_STASH or 28750

local action = Action()
-- Handles the supply stash item use: verifies client and stash availability, resolves the player's depot ID if available, and attempts to open the supply stash for that player.
-- @param player The player who used the item.
-- @return `true` if the action was handled (interaction processed or cancelled).
function action.onUse(player, item, fromPosition, target, toPosition, isHotkey)
    if not player:isUsingOtClient() then
        player:sendCancelMessage("The supply stash is only available on OTClient.")
        return true
    end

    if not CustomSupplyStash or not CustomSupplyStash.open then
        player:sendCancelMessage("The supply stash is not available.")
        return true
    end

    -- Older clients could put items inside the physical icon, outside the stash ledger.
    -- Let the owner take those items back without copying or converting them.
    local legacy = item:getContainer()
    if legacy and legacy:getSize() > 0 then
        if player:openContainer(legacy) then
            player:sendTextMessage(MESSAGE_STATUS_SMALL, "Move the items back to your backpack, then reopen the stash.")
        else
            player:sendCancelMessage("Close another container and reopen the stash to recover your items.")
        end
        return true
    end

    local depotId = 0
    if player.getLastDepotId then
        local ok, value = pcall(function()
            return player:getLastDepotId()
        end)
        depotId = tonumber(ok and value or nil) or 0
    end

    local ok = pcall(function()
        CustomSupplyStash.open(player, depotId)
    end)

    if not ok then
        player:sendCancelMessage("Error opening supply stash.")
        return true
    end

    return true
end
action:id(SUPPLY_STASH_ITEM_ID)
action:register()

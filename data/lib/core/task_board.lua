TaskBoard = TaskBoard or {}

TaskBoard.Resources = {
    TASK_HUNTING = 0x32,
    BOUNTY_POINTS = 0x56,
    SOULSEALS_POINTS = 0x57,
}

TaskBoard.Storage = {
    BOUNTY_KILL_BOOST_UNTIL = PlayerStorageKeys.taskBoardBountyKillBoostUntil,
    WEEKLY_KILL_BOOST_UNTIL = PlayerStorageKeys.taskBoardWeeklyKillBoostUntil,
    WEEKLY_REDUCED_ITEMS_UNTIL = PlayerStorageKeys.taskBoardWeeklyReducedItemsUntil,
}

local function supportsTaskBoardNetwork(player)
    if not player then
        return false
    end
    if player.isUsingAstraClient and player:isUsingAstraClient() then
        return true
    end
    return player.isUsingFonticakClient and player:isUsingFonticakClient()
end

local function clamp(value, maxValue)
    value = tonumber(value) or 0
    if value < 0 then
        return 0
    end
    return math.min(value, maxValue)
end

-- Columns and packets of the rewards hold 32 bits.
local MAX_REWARD = 0xFFFFFFFF
local MAX_WINDOW_REWARD = 0xFFFF

-- The task tables keep a copy of the balance in 32 bits. The real one is in `players`.
function TaskBoard.clampSavedBalance(balance)
    return math.min(balance, MAX_REWARD)
end

-- The base reward already has grade, difficulty and natural bonuses. Call it once per reward.
function TaskBoard.scaleReward(base, rateKey)
    -- The config keeps a float, so 0.7 arrives as 0.69999999. Seven digits give 0.7 back.
    local rate = tonumber(string.format("%.7g", configManager.getFloat(rateKey))) or 1
    -- The last factor covers products like 0.29 * 100, which is 28.999999999999996.
    return math.floor(math.min(base * rate * (1 + 1e-12), MAX_REWARD))
end

-- Saved task rewards already include the configured base rate. Apply the live
-- event only to previews and payouts, never to the persisted amount.
function TaskBoard.eventMultiplier()
    return Game and Game.getEventMultiplier and Game.getEventMultiplier("double_task_points") or 1
end

function TaskBoard.eventPoints(points)
    local multiplier = TaskBoard.eventMultiplier()
    return math.min((points or 0) * multiplier, MAX_REWARD)
end

-- Some windows have 16 bits for a reward. The player reads the exact value in the Server Log tab.
function TaskBoard.sendRewardAboveWindow(player, task, amount, unit)
    if amount > MAX_WINDOW_REWARD then
        player:sendTextMessage(MESSAGE_STATUS_DEFAULT, string.format(
            "%s: the reward is %d %s. The window shows at most %d.", task, amount, unit, MAX_WINDOW_REWARD))
    end
end

function TaskBoard.getResourceBalance(player, resourceType)
    if not player then
        return 0
    end

    if resourceType == TaskBoard.Resources.TASK_HUNTING then
        return player:getTaskHuntingPoints()
    elseif resourceType == TaskBoard.Resources.BOUNTY_POINTS then
        return player:getBountyPoints()
    elseif resourceType == TaskBoard.Resources.SOULSEALS_POINTS then
        return player:getSoulsealsPoints()
    end

    return 0
end

function TaskBoard.sendResourceBalance(player, resourceType, amount)
    if not supportsTaskBoardNetwork(player) then
        return false
    end

    amount = amount == nil and TaskBoard.getResourceBalance(player, resourceType) or amount

    local out = NetworkMessage(player)
    out:addByte(0xEE)
    out:addByte(clamp(resourceType, 0xFF))
    if resourceType == TaskBoard.Resources.BOUNTY_POINTS or
        resourceType == TaskBoard.Resources.SOULSEALS_POINTS then
        out:addU32(clamp(amount, 0xFFFFFFFF))
    else
        out:addU64(math.max(tonumber(amount) or 0, 0))
    end
    return out:sendToPlayer(player)
end

function TaskBoard.sendAll(player)
    if not supportsTaskBoardNetwork(player) then
        return false
    end

    TaskBoard.sendResourceBalance(player, TaskBoard.Resources.TASK_HUNTING)
    TaskBoard.sendResourceBalance(player, TaskBoard.Resources.BOUNTY_POINTS)
    TaskBoard.sendResourceBalance(player, TaskBoard.Resources.SOULSEALS_POINTS)
    return true
end

function TaskBoard.getTimedBoostRemaining(player, storageKey)
    if not player or not storageKey then
        return 0
    end

    local expiresAt = tonumber(player:getStorageValue(storageKey)) or 0
    return math.max(0, expiresAt - os.time())
end

function TaskBoard.activateTimedBoost(player, storageKey, duration)
    duration = tonumber(duration) or 0
    if not player or not storageKey or duration <= 0 then
        return false
    end

    local currentExpiry = tonumber(player:getStorageValue(storageKey)) or 0
    player:setStorageValue(storageKey, math.max(os.time(), currentExpiry) + duration)
    return true
end

function TaskBoard.getBountyKillMultiplier(player)
    return TaskBoard.getTimedBoostRemaining(player, TaskBoard.Storage.BOUNTY_KILL_BOOST_UNTIL) > 0 and 2 or 1
end

function TaskBoard.getWeeklyKillMultiplier(player)
    return TaskBoard.getTimedBoostRemaining(player, TaskBoard.Storage.WEEKLY_KILL_BOOST_UNTIL) > 0 and 2 or 1
end

function TaskBoard.hasWeeklyReducedItems(player)
    return TaskBoard.getTimedBoostRemaining(player, TaskBoard.Storage.WEEKLY_REDUCED_ITEMS_UNTIL) > 0
end

function TaskBoard.getBountyTalismanBonus(player, raceId, pathIndex)
    local bounty = _TASK_BOARD_BOUNTY_MODULE
    if not bounty or not bounty.getTalismanBonus then
        return 0
    end
    return bounty.getTalismanBonus(player, raceId, pathIndex)
end

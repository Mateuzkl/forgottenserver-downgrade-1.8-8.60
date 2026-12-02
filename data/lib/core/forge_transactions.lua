ForgeTransactions = ForgeTransactions or {}

local FORGE_ITEM_IDS = {
	dust = 37160,
	sliver = 37109,
	exaltedCore = 37110,
}

local FORGE_STORAGE = {
	dust = PlayerStorageKeys.forgeDust,
	dustLimit = PlayerStorageKeys.forgeDustLimit,
}

local DUST_TO_SLIVERS = 60
local SLIVERS_GENERATED = 3
local SLIVERS_TO_CORE = 50
local DEFAULT_DUST_LIMIT = 100
local MAX_DUST_LIMIT = 325

local playerLocks = {}

ForgeTransactions.ITEM_IDS = FORGE_ITEM_IDS
ForgeTransactions.STORAGE = FORGE_STORAGE
ForgeTransactions.DUST_TO_SLIVERS = DUST_TO_SLIVERS
ForgeTransactions.SLIVERS_GENERATED = SLIVERS_GENERATED
ForgeTransactions.SLIVERS_TO_CORE = SLIVERS_TO_CORE
ForgeTransactions.DEFAULT_DUST_LIMIT = DEFAULT_DUST_LIMIT
ForgeTransactions.MAX_DUST_LIMIT = MAX_DUST_LIMIT

local function logError(message)
	if logger and logger.error then
		logger.error(message)
	else
		print(message)
	end
end

local function isForgeEnabled()
	if not configManager or not configKeys then
		return true
	end
	return configManager.getBoolean(configKeys.FORGE_SYSTEM_ENABLED)
end

local function isPersistenceQuarantined(player)
	return player and player.isPersistenceQuarantined and player:isPersistenceQuarantined() or false
end

local function quarantinePlayer(player, stage, commitUnknown)
	if not player then
		return false
	end
	if player.quarantinePersistence then
		local ok, res = pcall(player.quarantinePersistence, player, stage, commitUnknown == true)
		if ok and res == true then
			return true
		end
	end
	local guid = player.getGuid and player:getGuid() or 0
	if guid ~= 0 and Game and Game.quarantinePlayer then
		local ok, res = pcall(Game.quarantinePlayer, guid, stage, commitUnknown == true)
		if ok and res == true then
			return true
		end
	end
	return false
end

local function getPlayerGuid(player)
	return player and player.getGuid and player:getGuid() or 0
end

local function isPositiveInteger(value)
	return type(value) == "number" and value >= 1 and value % 1 == 0 and value < math.huge
end

function ForgeTransactions.isEnabled()
	return isForgeEnabled()
end

function ForgeTransactions.getDust(player)
	if not player or not isForgeEnabled() then
		return 0
	end
	local value = player:getStorageValue(FORGE_STORAGE.dust)
	if type(value) ~= "number" or value < 0 then
		return 0
	end
	return value
end

function ForgeTransactions.getDustLimit(player)
	if not player or not isForgeEnabled() then
		return 0
	end
	local value = player:getStorageValue(FORGE_STORAGE.dustLimit)
	if type(value) ~= "number" or value <= 0 then
		if player:setStorageValue(FORGE_STORAGE.dustLimit, DEFAULT_DUST_LIMIT) == true then
			return DEFAULT_DUST_LIMIT
		end
		return DEFAULT_DUST_LIMIT
	end
	return value
end

function ForgeTransactions.getDustLimitIncreaseCost(player)
	return ForgeTransactions.getDustLimit(player) - 75
end

function ForgeTransactions.notifyBalance(player, skipRefresh)
	if not player then
		return false
	end
	if CustomForge and CustomForge.sendBalance then
		CustomForge.sendBalance(player)
	end
	if CustomForge and CustomForge.invalidateCache then
		CustomForge.invalidateCache(player)
	end
	if not skipRefresh and CustomForge and CustomForge.isOpen and CustomForge.isOpen(player) and CustomForge.refresh then
		CustomForge.refresh(player)
	end
	return true
end

function ForgeTransactions.clearPlayerLock(player)
	local guid = getPlayerGuid(player)
	if guid ~= 0 then
		playerLocks[guid] = nil
	end
end

function ForgeTransactions.isLocked(player)
	local guid = getPlayerGuid(player)
	return guid ~= 0 and playerLocks[guid] == true
end

function ForgeTransactions.withPlayerLock(player, callback, onLocked)
	local guid = getPlayerGuid(player)
	if guid == 0 then
		return false, "invalid_player"
	end
	if playerLocks[guid] then
		if onLocked then
			onLocked(player)
		end
		return false, "locked"
	end

	playerLocks[guid] = true
	local ok, r1, r2, r3 = pcall(callback)
	playerLocks[guid] = nil

	if not ok then
		logError("[ForgeTransactions] Unhandled error during locked Forge operation for player " ..
			tostring(guid) .. ": " .. tostring(r1))
		return false, "internal_error", r1
	end
	return r1, r2, r3
end

local function persistConversion(player)
	if not player or not player.saveAsync then
		return true, false
	end
	local saved = player:saveAsync()
	if saved == true then
		return true, false
	end
	return false, isPersistenceQuarantined(player)
end

local function addItemsIntegral(player, itemId, count)
	if player.addItemExact then
		local ok, ret = player:addItemExact(itemId, count)
		return ok == true, ret
	end

	-- Fallback for minimal test harnesses that do not bind C++ addItemExact.
	local before = player:getItemCount(itemId)
	local added = player:addItem(itemId, count, false)
	local after = player:getItemCount(itemId)
	if not added or after ~= before + count then
		local delta = after - before
		if delta > 0 then
			player:removeItem(itemId, delta)
		end
		return false, RETURNVALUE_NOTENOUGHROOM
	end
	return true, RETURNVALUE_NOERROR
end

local function exchangeItemsIntegral(player, removeItemId, removeCount, addItemId, addCount)
	if player.exchangeItemsExact then
		local ok, ret = player:exchangeItemsExact(removeItemId, removeCount, addItemId, addCount)
		return ok == true, ret
	end

	-- Fallback for minimal test harnesses that do not bind C++ exchangeItemsExact.
	local beforeRemove = player:getItemCount(removeItemId)
	local beforeAdd = player:getItemCount(addItemId)
	if beforeRemove < removeCount then
		return false, RETURNVALUE_NOTPOSSIBLE
	end
	if not player:removeItem(removeItemId, removeCount) then
		return false, RETURNVALUE_NOTPOSSIBLE
	end
	local addOk, addRet = addItemsIntegral(player, addItemId, addCount)
	if not addOk then
		addItemsIntegral(player, removeItemId, removeCount)
		return false, addRet
	end
	if player:getItemCount(removeItemId) ~= beforeRemove - removeCount or
		player:getItemCount(addItemId) ~= beforeAdd + addCount then
		return false, RETURNVALUE_NOTPOSSIBLE
	end
	return true, RETURNVALUE_NOERROR
end

function ForgeTransactions.convertDustToSlivers(player, batches, opts)
	if not player or not isForgeEnabled() then
		return false, "disabled"
	end
	if isPersistenceQuarantined(player) then
		return false, "quarantined"
	end
	if not isPositiveInteger(batches) then
		return false, "invalid_amount"
	end

	local skipRefresh = opts and opts.skipRefresh == true
	return ForgeTransactions.withPlayerLock(player, function()
		if isPersistenceQuarantined(player) then
			return false, "quarantined"
		end

		local dustUsed = batches * DUST_TO_SLIVERS
		local sliversGained = batches * SLIVERS_GENERATED
		local currentDust = ForgeTransactions.getDust(player)
		if currentDust < dustUsed then
			return false, "not_enough_dust", { required = dustUsed, available = currentDust }
		end

		local beforeSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
		local deliveryRet = RETURNVALUE_NOERROR

		local ok, stepErr = pcall(function()
			if player:setStorageValue(FORGE_STORAGE.dust, currentDust - dustUsed) ~= true then
				error("storage_failed")
			end

			local added, ret = addItemsIntegral(player, FORGE_ITEM_IDS.sliver, sliversGained)
			deliveryRet = ret
			if not added then
				error(ret == RETURNVALUE_NOTENOUGHCAPACITY and "not_enough_capacity" or "not_enough_room")
			end

			if player:getItemCount(FORGE_ITEM_IDS.sliver) ~= beforeSlivers + sliversGained or
				ForgeTransactions.getDust(player) ~= currentDust - dustUsed then
				error("postcondition_failed")
			end
		end)

		if not ok then
			local rollbackOk = true
			local excess = player:getItemCount(FORGE_ITEM_IDS.sliver) - beforeSlivers
			if excess > 0 then
				local remCallOk, remRes = pcall(player.removeItem, player, FORGE_ITEM_IDS.sliver, excess)
				if not remCallOk or remRes ~= true then
					rollbackOk = false
				end
			end
			if ForgeTransactions.getDust(player) ~= currentDust then
				local setCallOk, setRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dust, currentDust)
				if not setCallOk or setRes ~= true then
					rollbackOk = false
				end
			end
			local finalSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
			local finalDust = ForgeTransactions.getDust(player)
			if finalSlivers ~= beforeSlivers or finalDust ~= currentDust then
				rollbackOk = false
			end
			if not rollbackOk or isPersistenceQuarantined(player) then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: incomplete Dust->Sliver rollback for player %d (err=%s dust=%d/%d slivers=%d/%d)",
					getPlayerGuid(player), tostring(stepErr), finalDust, currentDust, finalSlivers, beforeSlivers))
				quarantinePlayer(player, "forge-dust-to-sliver-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true, returnValue = deliveryRet }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)

			local reason = tostring(stepErr)
			if reason:find("not_enough_capacity", 1, true) then
				reason = "not_enough_capacity"
			elseif reason:find("not_enough_room", 1, true) then
				reason = "not_enough_room"
			elseif reason:find("storage_failed", 1, true) then
				reason = "storage_failed"
			else
				reason = "conversion_failed"
			end
			return false, reason, { rollbackOk = true, returnValue = deliveryRet }
		end

		local persisted, quarantined = persistConversion(player)
		if not persisted then
			if quarantined then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: Dust->Sliver save quarantined player %d",
					getPlayerGuid(player)))
				return false, "quarantined", { rollbackOk = false, quarantined = true }
			end

			local rollbackOk = true
			local remCallOk, remRes = pcall(player.removeItem, player, FORGE_ITEM_IDS.sliver, sliversGained)
			if not remCallOk or remRes ~= true then
				rollbackOk = false
			end
			local setCallOk, setRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dust, currentDust)
			if not setCallOk or setRes ~= true then
				rollbackOk = false
			end
			local finalSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
			local finalDust = ForgeTransactions.getDust(player)
			if finalSlivers ~= beforeSlivers or finalDust ~= currentDust then
				rollbackOk = false
			end
			if not rollbackOk then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: failed to rollback unpersisted Dust->Sliver conversion for player %d (dust=%d/%d slivers=%d/%d)",
					getPlayerGuid(player), finalDust, currentDust, finalSlivers, beforeSlivers))
				quarantinePlayer(player, "forge-dust-to-sliver-persist-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)
			return false, "persistence_failed", { rollbackOk = true }
		end

		ForgeTransactions.notifyBalance(player, skipRefresh)
		return true, "ok", { dustUsed = dustUsed, sliversGained = sliversGained }
	end)
end

function ForgeTransactions.convertSliversToCores(player, cores, opts)
	if not player or not isForgeEnabled() then
		return false, "disabled"
	end
	if isPersistenceQuarantined(player) then
		return false, "quarantined"
	end
	if not isPositiveInteger(cores) then
		return false, "invalid_amount"
	end

	local skipRefresh = opts and opts.skipRefresh == true
	return ForgeTransactions.withPlayerLock(player, function()
		if isPersistenceQuarantined(player) then
			return false, "quarantined"
		end

		local sliversUsed = cores * SLIVERS_TO_CORE
		local beforeSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
		if beforeSlivers < sliversUsed then
			return false, "not_enough_slivers", { required = sliversUsed, available = beforeSlivers }
		end

		local beforeCores = player:getItemCount(FORGE_ITEM_IDS.exaltedCore)
		local callOk, exchanged, ret = pcall(
			exchangeItemsIntegral,
			player, FORGE_ITEM_IDS.sliver, sliversUsed, FORGE_ITEM_IDS.exaltedCore, cores)

		if not callOk or not exchanged then
			local finalSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
			local finalCores = player:getItemCount(FORGE_ITEM_IDS.exaltedCore)
			if isPersistenceQuarantined(player) or finalSlivers ~= beforeSlivers or finalCores ~= beforeCores then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: incomplete Sliver->Core rollback for player %d (callOk=%s err=%s slivers=%d/%d cores=%d/%d)",
					getPlayerGuid(player), tostring(callOk), tostring(exchanged), finalSlivers, beforeSlivers, finalCores, beforeCores))
				quarantinePlayer(player, "forge-sliver-to-core-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true, returnValue = ret }
			end
			local reason = ret == RETURNVALUE_NOTENOUGHCAPACITY and "not_enough_capacity" or "not_enough_room"
			if ret == RETURNVALUE_NOTPOSSIBLE then
				reason = "debit_failed"
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)
			return false, reason, { rollbackOk = true, returnValue = ret }
		end

		local afterSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
		local afterCores = player:getItemCount(FORGE_ITEM_IDS.exaltedCore)
		if afterSlivers ~= beforeSlivers - sliversUsed or afterCores ~= beforeCores + cores then
			local rollbackOk = true
			local extraCores = afterCores - beforeCores
			local missingSlivers = beforeSlivers - afterSlivers
			if extraCores > 0 and missingSlivers > 0 then
				local revCallOk, revOk = pcall(
					exchangeItemsIntegral,
					player, FORGE_ITEM_IDS.exaltedCore, extraCores, FORGE_ITEM_IDS.sliver, missingSlivers)
				rollbackOk = revCallOk and revOk == true
			else
				if extraCores > 0 then
					local remOk, remRes = pcall(player.removeItem, player, FORGE_ITEM_IDS.exaltedCore, extraCores)
					if not remOk or remRes ~= true then rollbackOk = false end
				end
				if missingSlivers > 0 then
					local addOk, addRes = pcall(addItemsIntegral, player, FORGE_ITEM_IDS.sliver, missingSlivers)
					if not addOk or addRes ~= true then rollbackOk = false end
				end
			end
			local finalSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
			local finalCores = player:getItemCount(FORGE_ITEM_IDS.exaltedCore)
			if not rollbackOk or finalSlivers ~= beforeSlivers or finalCores ~= beforeCores then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: unrecoverable Sliver->Core postcondition mismatch for player %d (slivers %d->%d->%d, cores %d->%d->%d)",
					getPlayerGuid(player), beforeSlivers, afterSlivers, finalSlivers, beforeCores, afterCores, finalCores))
				quarantinePlayer(player, "forge-sliver-to-core-postcondition", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)
			return false, "conversion_failed", { rollbackOk = true }
		end

		local persisted, quarantined = persistConversion(player)
		if not persisted then
			if quarantined then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: Sliver->Core save quarantined player %d",
					getPlayerGuid(player)))
				return false, "quarantined", { rollbackOk = false, quarantined = true }
			end

			local revCallOk, reversed = pcall(
				exchangeItemsIntegral,
				player, FORGE_ITEM_IDS.exaltedCore, cores, FORGE_ITEM_IDS.sliver, sliversUsed)
			local finalSlivers = player:getItemCount(FORGE_ITEM_IDS.sliver)
			local finalCores = player:getItemCount(FORGE_ITEM_IDS.exaltedCore)
			local rollbackOk = revCallOk and reversed == true and finalSlivers == beforeSlivers and finalCores == beforeCores
			if not rollbackOk then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: failed to rollback unpersisted Sliver->Core conversion for player %d (slivers=%d/%d cores=%d/%d)",
					getPlayerGuid(player), finalSlivers, beforeSlivers, finalCores, beforeCores))
				quarantinePlayer(player, "forge-sliver-to-core-persist-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)
			return false, "persistence_failed", { rollbackOk = true }
		end

		ForgeTransactions.notifyBalance(player, skipRefresh)
		return true, "ok", { sliversUsed = sliversUsed, coresGained = cores }
	end)
end

function ForgeTransactions.increaseDustLimit(player, opts)
	if not player or not isForgeEnabled() then
		return false, "disabled"
	end
	if isPersistenceQuarantined(player) then
		return false, "quarantined"
	end

	local skipRefresh = opts and opts.skipRefresh == true
	return ForgeTransactions.withPlayerLock(player, function()
		if isPersistenceQuarantined(player) then
			return false, "quarantined"
		end

		local rawLimit = player:getStorageValue(FORGE_STORAGE.dustLimit)
		local currentLimit = rawLimit
		if type(currentLimit) ~= "number" or currentLimit <= 0 then
			currentLimit = DEFAULT_DUST_LIMIT
			if player:setStorageValue(FORGE_STORAGE.dustLimit, currentLimit) ~= true then
				return false, "limit_storage_failed", { rollbackOk = true }
			end
		end

		if currentLimit >= MAX_DUST_LIMIT then
			return false, "max_limit", { limit = currentLimit }
		end

		local cost = currentLimit - 75
		local currentDust = ForgeTransactions.getDust(player)
		if cost <= 0 or currentDust < cost then
			return false, "not_enough_dust", { required = cost, available = currentDust }
		end

		local newLimit = currentLimit + 1

		local ok, stepErr = pcall(function()
			if player:setStorageValue(FORGE_STORAGE.dust, currentDust - cost) ~= true then
				error("dust_storage_failed")
			end

			if player:setStorageValue(FORGE_STORAGE.dustLimit, newLimit) ~= true then
				error("limit_storage_failed")
			end
		end)

		if not ok then
			local rollbackOk = true
			if player:getStorageValue(FORGE_STORAGE.dustLimit) ~= currentLimit then
				local setLimitOk, setLimitRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dustLimit, currentLimit)
				if not setLimitOk or setLimitRes ~= true then
					rollbackOk = false
				end
			end
			if ForgeTransactions.getDust(player) ~= currentDust then
				local setDustOk, setDustRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dust, currentDust)
				if not setDustOk or setDustRes ~= true then
					rollbackOk = false
				end
			end
			local finalLimit = player:getStorageValue(FORGE_STORAGE.dustLimit)
			local finalDust = ForgeTransactions.getDust(player)
			if finalLimit ~= currentLimit or finalDust ~= currentDust then
				rollbackOk = false
			end
			if not rollbackOk or isPersistenceQuarantined(player) then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: incomplete Dust limit rollback for player %d (err=%s dust=%d/%d limit=%s/%d)",
					getPlayerGuid(player), tostring(stepErr), finalDust, currentDust, tostring(finalLimit), currentLimit))
				quarantinePlayer(player, "forge-dust-limit-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)

			local reason = tostring(stepErr):find("limit_storage_failed", 1, true)
				and "limit_storage_failed" or "storage_failed"
			return false, reason, { rollbackOk = true }
		end

		local persisted, quarantined = persistConversion(player)
		if not persisted then
			if quarantined then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: Dust limit save quarantined player %d",
					getPlayerGuid(player)))
				return false, "quarantined", { rollbackOk = false, quarantined = true }
			end

			local rollbackOk = true
			local setLimitOk, setLimitRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dustLimit, currentLimit)
			if not setLimitOk or setLimitRes ~= true then
				rollbackOk = false
			end
			local setDustOk, setDustRes = pcall(player.setStorageValue, player, FORGE_STORAGE.dust, currentDust)
			if not setDustOk or setDustRes ~= true then
				rollbackOk = false
			end
			local finalLimit = player:getStorageValue(FORGE_STORAGE.dustLimit)
			local finalDust = ForgeTransactions.getDust(player)
			if finalLimit ~= currentLimit or finalDust ~= currentDust then
				rollbackOk = false
			end
			if not rollbackOk then
				logError(string.format(
					"[ForgeTransactions] CRITICAL: failed to rollback unpersisted Dust limit increase for player %d (dust=%d/%d limit=%s/%d)",
					getPlayerGuid(player), finalDust, currentDust, tostring(finalLimit), currentLimit))
				quarantinePlayer(player, "forge-dust-limit-persist-rollback", false)
				return false, "rollback_failed", { rollbackOk = false, quarantined = true }
			end
			ForgeTransactions.notifyBalance(player, skipRefresh)
			return false, "persistence_failed", { rollbackOk = true }
		end

		ForgeTransactions.notifyBalance(player, skipRefresh)
		return true, "ok", { oldLimit = currentLimit, newLimit = newLimit, dustUsed = cost }
	end)
end

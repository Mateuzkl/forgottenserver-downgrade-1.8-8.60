-- Run with: lua .github/tests/forge_proficiency_transactions.lua [repository root]
local root = arg[1] or "."

if not string.trim then
	function string.trim(s)
		return s:match("^%s*(.-)%s*$")
	end
end

local function readFile(path)
	local file = assert(io.open(root .. "/" .. path, "rb"))
	local content = file:read("*a")
	file:close()
	return content
end

local function makeBaseEnv()
	local env = setmetatable({}, { __index = _G })
	env.DATA_DIRECTORY = root .. "/data"
	env.PlayerStorageKeys = {
		forgeDust = 10000,
		forgeDustLimit = 10001,
		influencedSpawnTime = 10050,
		lunarAscensionOrbs = 90760,
	}
	env.configKeys = setmetatable({}, { __index = function(_, key) return key end })
	env.configManager = {
		getBoolean = function() return true end,
		getFloat = function() return 0.01 end,
		getNumber = function() return 0 end,
	}
	env.RETURNVALUE_NOERROR = 0
	env.RETURNVALUE_NOTPOSSIBLE = 1
	env.RETURNVALUE_NOTENOUGHROOM = 2
	env.RETURNVALUE_NOTENOUGHCAPACITY = 3
	env.MESSAGE_INFO_DESCR = 1
	env.MESSAGE_STATUS_SMALL = 2
	env.MESSAGE_STATUS_WARNING = 3
	env.MESSAGE_STATUS_CONSOLE_RED = 4
	env.MESSAGE_EVENT_ORANGE = 5
	env.MESSAGE_EXPERIENCE = 6
	env.CONST_ME_POFF = 1
	env.CONST_ME_MAGIC_BLUE = 2
	env.CONST_ME_MAGIC_GREEN = 3
	env.CONST_ME_AVATAR_APPEAR = 4
	env.CONST_ME_WATER_DROP = 5
	env.CONST_ME_AGONY = 6
	env.TILESTATE_PROTECTIONZONE = 1
	env.TILESTATE_BLOCKSOLID = 2
	env.CONST_SLOT_HEAD = 1
	env.CONST_SLOT_LEFT = 5
	env.CONST_SLOT_RIGHT = 6
	env.CONST_SLOT_AMMO = 10
	env.WEAPON_NONE = 0
	env.WEAPON_SWORD = 1
	env.WEAPON_AXE = 2
	env.WEAPON_CLUB = 3
	env.WEAPON_DISTANCE = 4
	env.WEAPON_AMMO = 5
	env.WEAPON_WAND = 6
	env.COMBAT_NONE = 0
	env.COMBAT_PHYSICALDAMAGE = 1
	env.COMBAT_FIREDAMAGE = 2
	env.COMBAT_EARTHDAMAGE = 4
	env.COMBAT_ENERGYDAMAGE = 8
	env.COMBAT_ICEDAMAGE = 16
	env.COMBAT_HOLYDAMAGE = 32
	env.COMBAT_DEATHDAMAGE = 64
	env.COMBAT_HEALING = 128
	env.COMBAT_DROWNDAMAGE = 256
	env.COMBAT_LIFEDRAIN = 512
	env.COMBAT_MANADRAIN = 1024
	env.COMBAT_AGONYDAMAGE = 2048
	env.SKILL_FIST = 0
	env.SKILL_CLUB = 1
	env.SKILL_SWORD = 2
	env.SKILL_AXE = 3
	env.SKILL_DISTANCE = 4
	env.SKILL_SHIELD = 5
	env.SKILL_FISHING = 6
	env.SKILL_MAGLEVEL = 7
	env.os = setmetatable({
		mtime = function() return 100000 end,
		time = function() return 1700000000 end,
	}, { __index = os })
	env.Position = function(x, y, z)
		return { x = x, y = y, z = z, sendMagicEffect = function() end }
	end
	env.Tile = function() return nil end
	env.string = setmetatable({
		trim = function(s) return s:match("^%s*(.-)%s*$") end,
	}, { __index = string })
	return env
end

local function makeMockPlayer(opts)
	opts = opts or {}
	local storage = {}
	for k, v in pairs(opts.storage or {}) do storage[k] = v end
	local items = {}
	for k, v in pairs(opts.items or {}) do items[k] = v end

	local p = {
		guid = opts.guid or 42,
		id = opts.id or 1001,
		name = opts.name or "TestPlayer",
		storage = storage,
		items = items,
		popups = {},
		messages = {},
		saves = 0,
		quarantined = opts.quarantined or false,
		quarantineStages = {},
		failStorageKeys = opts.failStorageKeys or {},
		failRemoveItems = opts.failRemoveItems or {},
		throwOnStorageKey = opts.throwOnStorageKey or nil,
		reenterOnStorage = opts.reenterOnStorage or nil,
		addExactHook = opts.addExactHook or nil,
		exchangeExactHook = opts.exchangeExactHook or nil,
		saveAsyncHook = opts.saveAsyncHook or nil,
		consumeOrbHook = opts.consumeOrbHook or nil,
		inPz = opts.inPz ~= false,
		sentPackets = {},
	}

	function p:getGuid() return self.guid end
	function p:getId() return self.id end
	function p:getName() return self.name end
	function p:isPlayer() return true end
	function p:getPlayer() return self end
	function p:isUsingOtClient() return true end
	function p:isUsingAstraClient() return true end
	function p:isPersistenceQuarantined() return self.quarantined end
	function p:quarantinePersistence(stage, commitUnknown)
		self.quarantined = true
		self.quarantineStages[#self.quarantineStages + 1] = { stage = stage, commitUnknown = commitUnknown == true }
		return true
	end
	function p:getPosition() return { sendMagicEffect = function() end } end
	function p:getTile()
		return { hasFlag = function(_, flag) return flag == 1 and self.inPz end }
	end
	function p:getMoney() return 0 end
	function p:getBankBalance() return 0 end
	function p:getSlotItem() return nil end
	function p:getContainerById() return nil end
	function p:registerEvent() end
	function p:sendCancelMessage(msg) self.messages[#self.messages + 1] = tostring(msg) end
	function p:sendTextMessage(_, msg) self.messages[#self.messages + 1] = msg end
	function p:popupFYI(msg) self.popups[#self.popups + 1] = msg end
	function p:getStorageValue(key) return self.storage[key] or -1 end
	function p:setStorageValue(key, val)
		if self.failStorageKeys[key] then
			return false
		end
		self.storage[key] = val
		if self.reenterOnStorage then
			local cb = self.reenterOnStorage
			self.reenterOnStorage = nil
			cb()
		end
		if self.throwOnStorageKey == key then
			self.throwOnStorageKey = nil
			error("reentrant storage callback error")
		end
		return true
	end
	function p:getItemCount(itemId) return self.items[itemId] or 0 end
	function p:removeItem(itemId, count)
		if self.failRemoveItems[itemId] then return false end
		local cur = self.items[itemId] or 0
		if cur < count then return false end
		self.items[itemId] = cur - count
		return true
	end
	function p:addItemExact(itemId, count)
		if self.addExactHook then
			return self.addExactHook(self, itemId, count)
		end
		self.items[itemId] = (self.items[itemId] or 0) + count
		return true, 0
	end
	function p:exchangeItemsExact(remId, remCount, addId, addCount)
		if self.exchangeExactHook then
			return self.exchangeExactHook(self, remId, remCount, addId, addCount)
		end
		if (self.items[remId] or 0) < remCount then
			return false, 1
		end
		self.items[remId] = (self.items[remId] or 0) - remCount
		self.items[addId] = (self.items[addId] or 0) + addCount
		return true, 0
	end
	function p:saveAsync()
		self.saves = self.saves + 1
		if self.saveAsyncHook then
			return self.saveAsyncHook(self)
		end
		return true
	end
	function p:consumeLunarAscensionOrbForProficiency(itemId, exp, perks, mods)
		if self.consumeOrbHook then
			return self.consumeOrbHook(self, itemId, exp, perks, mods)
		end
		local bal = self.storage[90760] or 0
		if bal < 1 then
			return false, bal, "insufficient_orbs"
		end
		self.storage[90760] = bal - 1
		return true, bal - 1, "ok"
	end
	function p:getVocation()
		return { getId = function() return 4 end, getDemotion = function() return nil end }
	end
	return p
end

local function makeNetMsg(bytes)
	local pos = 1
	local msg = {
		bytes = bytes or {},
		sent = false,
		out = {},
	}
	function msg:len() return #self.bytes end
	function msg:tell() return pos - 1 end
	function msg:getByte()
		local v = self.bytes[pos]
		pos = pos + 1
		return v
	end
	function msg:getItemId() return self:getU16() end
	function msg:getU16()
		local lo = self:getByte()
		local hi = self:getByte()
		return lo + hi * 256
	end
	function msg:addByte(v) self.out[#self.out + 1] = { "u8", v } end
	function msg:addU16(v) self.out[#self.out + 1] = { "u16", v } end
	function msg:addRawItemId(v) self.out[#self.out + 1] = { "u16", v } end
	function msg:addU32(v) self.out[#self.out + 1] = { "u32", v } end
	function msg:addU64(v) self.out[#self.out + 1] = { "u64", v } end
	function msg:addString(v) self.out[#self.out + 1] = { "str", v } end
	function msg:sendToPlayer(player)
		self.sent = true
		if player and player.sentPackets then
			player.sentPackets[#player.sentPackets + 1] = self.out
		end
		return true
	end
	return msg
end

-- ============================================================================
-- 1. Forge shared transactions + /forge TalkAction + Network Forge protocol
-- ============================================================================
do
	local env = makeBaseEnv()
	local talkAction, packetHandler
	env.Player = {}
	env.Action = function()
		return { aid = function() end, id = function() end, register = function() end }
	end
	env.TalkAction = function()
		talkAction = { separator = function() end, register = function() end }
		return talkAction
	end
	env.GlobalEvent = function()
		return { interval = function() end, register = function() end }
	end
	env.CreatureEvent = function()
		return { register = function() end }
	end
	env.PacketHandler = function()
		packetHandler = { register = function() end }
		return packetHandler
	end
	env.NetworkMessage = function() return makeNetMsg() end
	env.addEvent = function() return 1 end
	env.db = {
		query = function() return true end,
		storeQuery = function() return false end,
		escapeString = function(s) return "'" .. tostring(s) .. "'" end,
	}

	assert(load(readFile("data/lib/core/forge_transactions.lua"), "forge_transactions", "t", env))()
	assert(load(readFile("data/scripts/network/forge/forge.lua"), "network_forge", "t", env))()
	assert(load(readFile("data/scripts/actions/systems/forge.lua"), "actions_forge", "t", env))()

	-- Helper to attach Player methods registered by actions/systems/forge.lua
	local function bindPlayerMethods(p)
		for k, v in pairs(env.Player) do
			p[k] = v
		end
		return p
	end

	-- 1a. Dust -> Slivers via /forge dust: full success + unified saveAsync
	local p1 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 180, [10001] = 200 },
		items = { [37109] = 5 },
	}))
	talkAction.onSay(p1, "/forge", "dust")
	assert(p1.storage[10000] == 0, "Expected 180 dust debited")
	assert(p1.items[37109] == 14, "Expected 9 slivers added (5 + 9 = 14)")
	assert(p1.saves == 1, "Expected unified saveAsync after Dust->Sliver conversion")

	-- 1b. Dust -> Slivers full inventory failure: Dust must be rolled back completely!
	local p2 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 120, [10001] = 200 },
		items = { [37109] = 98 },
		addExactHook = function() return false, env.RETURNVALUE_NOTENOUGHROOM end,
	}))
	talkAction.onSay(p2, "/forge", "dust")
	assert(p2.storage[10000] == 120, "Dust must be restored when inventory full")
	assert(p2.items[37109] == 98, "Slivers must remain unchanged on partial/full inventory rejection")
	assert(p2.saves == 0, "Failed conversion must not save")

	-- 1c. Dust -> Slivers capacity failure via network protocol (action 2)
	local p3 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 120, [10001] = 200 },
		addExactHook = function() return false, env.RETURNVALUE_NOTENOUGHCAPACITY end,
	}))
	packetHandler.onReceive(p3, makeNetMsg({ 5, 2 }))
	assert(p3.storage[10000] == 120, "Dust must be restored on capacity failure")
	assert(p3.items[37109] == nil or p3.items[37109] == 0)

	-- 1d. Re-entrant callback attempt during Dust debit must be blocked by shared lock,
	--     and an exception thrown mid-callback must roll back Dust cleanly!
	local reenterResult
	local p4 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 120, [10001] = 200 },
		throwOnStorageKey = 10000,
	}))
	p4.reenterOnStorage = function()
		reenterResult = { env.ForgeTransactions.convertDustToSlivers(p4, 1) }
	end
	local ok4, reason4 = env.ForgeTransactions.convertDustToSlivers(p4, 1)
	assert(reenterResult and reenterResult[1] == false and reenterResult[2] == "locked",
		"Re-entrant Forge conversion must be blocked by shared per-player lock")
	assert(ok4 == false and reason4 == "conversion_failed")
	assert(p4.storage[10000] == 120, "Exception during storage callback must roll back Dust")
	assert(not env.ForgeTransactions.isLocked(p4), "Lock must always be released after rollback")

	-- 1e. Persistence failure (non-quarantined) rolls back BOTH slivers and Dust!
	local p5 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 120, [10001] = 200 },
		items = { [37109] = 10 },
		saveAsyncHook = function() return false end,
	}))
	local ok5, reason5 = env.ForgeTransactions.convertDustToSlivers(p5, 1)
	assert(ok5 == false and reason5 == "persistence_failed")
	assert(p5.storage[10000] == 120, "Dust must roll back when persistence rejects")
	assert(p5.items[37109] == 10, "Slivers must roll back when persistence rejects")

	-- 1f. Quarantined player is rejected BEFORE mutating anything!
	local pQuar = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 120, [10001] = 200 },
		items = { [37109] = 100 },
		quarantined = true,
	}))
	assert(env.ForgeTransactions.convertDustToSlivers(pQuar, 1) == false)
	assert(env.ForgeTransactions.convertSliversToCores(pQuar, 1) == false)
	assert(env.ForgeTransactions.increaseDustLimit(pQuar) == false)
	assert(pQuar.storage[10000] == 120 and pQuar.items[37109] == 100 and pQuar.storage[10001] == 200)

	-- 1g. Slivers -> Exalted Cores via /forge sliver AND network action 3
	local p6 = bindPlayerMethods(makeMockPlayer({
		items = { [37109] = 125, [37110] = 0 },
	}))
	talkAction.onSay(p6, "/forge", "sliver")
	assert(p6.items[37109] == 25 and p6.items[37110] == 2, "Expected 100 slivers -> 2 cores")
	local p7 = bindPlayerMethods(makeMockPlayer({
		items = { [37109] = 60, [37110] = 0 },
		exchangeExactHook = function() return false, env.RETURNVALUE_NOTENOUGHROOM end,
	}))
	packetHandler.onReceive(p7, makeNetMsg({ 5, 3 }))
	assert(p7.items[37109] == 60 and p7.items[37110] == 0, "Slivers must remain intact when exchange fails")

	-- 1h. Dust limit increase (action 4): success sends UPDATED limit (101) to UI,
	--     respects 325 cap, and rolls back Dust if dustLimit storage write fails!
	local p8 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 50, [10001] = 100 },
	}))
	packetHandler.onReceive(p8, makeNetMsg({ 5, 4 }))
	assert(p8.storage[10000] == 25, "Cost for 100->101 must be 25 Dust")
	assert(p8.storage[10001] == 101, "Dust limit must advance to 101")
	local sawUpdatedLimitPacket = false
	for _, pkt in ipairs(p8.sentPackets) do
		if pkt[1] and pkt[1][2] == 0xEE and pkt[2] and pkt[2][2] == 88 and pkt[3] and pkt[3][2] == 101 then
			sawUpdatedLimitPacket = true
		end
	end
	assert(sawUpdatedLimitPacket, "Client UI must receive updated Dust limit 101 (0xEE / 88)")

	-- Storage failure on dustLimit update -> MUST restore Dust to exact original value!
	local p9 = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 100, [10001] = 100 },
		failStorageKeys = { [10001] = true },
	}))
	packetHandler.onReceive(p9, makeNetMsg({ 5, 4 }))
	assert(p9.storage[10000] == 100, "Dust MUST be refunded when dustLimit storage update fails")
	assert(p9.storage[10001] == 100, "Dust limit must remain 100 on storage failure")

	-- Cap enforcement at 325 Dust
	local pCap = bindPlayerMethods(makeMockPlayer({
		storage = { [10000] = 325, [10001] = 325 },
	}))
	local okCap, reasonCap = env.ForgeTransactions.increaseDustLimit(pCap)
	assert(okCap == false and reasonCap == "max_limit")
	assert(pCap.storage[10000] == 325 and pCap.storage[10001] == 325)

	-- 1i. Incomplete Dust->Sliver rollback MUST quarantine the player and refuse further operations!
	local pRollbackFail = bindPlayerMethods(makeMockPlayer({
		guid = 140,
		storage = { [10000] = 120, [10001] = 200 },
		items = { [37109] = 0 },
		addExactHook = function(self)
			-- Simulate Dust storage failing to restore after delivery failure.
			self.failStorageKeys[10000] = true
			return false, env.RETURNVALUE_NOTENOUGHROOM
		end,
	}))
	packetHandler.onReceive(pRollbackFail, makeNetMsg({ 5, 2 }))
	assert(pRollbackFail.quarantined == true,
		"Incomplete Dust->Sliver rollback MUST quarantine the player via SaveManager")
	assert(#pRollbackFail.quarantineStages >= 1)
	local lastMsg = pRollbackFail.messages[#pRollbackFail.messages] or ""
	assert(not lastMsg:find("Your inventory is full", 1, true),
		"Incomplete rollback must NOT report a clean inventory-full cancellation")
	-- Subsequent conversions must be blocked because the player is quarantined.
	local okAfterQuar, reasonAfterQuar = env.ForgeTransactions.convertDustToSlivers(pRollbackFail, 1)
	assert(okAfterQuar == false and reasonAfterQuar == "quarantined")

	-- 1j. Incomplete persistence-failure rollback on Dust->Sliver MUST quarantine the player!
	local pPersistRbFail = bindPlayerMethods(makeMockPlayer({
		guid = 141,
		storage = { [10000] = 120, [10001] = 200 },
		items = { [37109] = 10 },
		saveAsyncHook = function(self)
			self.failRemoveItems[37109] = true
			return false
		end,
	}))
	local okPRB, reasonPRB, detailsPRB = env.ForgeTransactions.convertDustToSlivers(pPersistRbFail, 1)
	assert(okPRB == false and reasonPRB == "rollback_failed",
		"Failed persistence rollback must report rollback_failed, got: " .. tostring(reasonPRB))
	assert(detailsPRB and detailsPRB.rollbackOk == false and detailsPRB.quarantined == true)
	assert(pPersistRbFail.quarantined == true,
		"Incomplete persistence rollback MUST quarantine the player")

	-- 1k. Incomplete Dust-limit rollback MUST quarantine and NOT claim Dust was restored!
	local pLimitRbFail = bindPlayerMethods(makeMockPlayer({
		guid = 142,
		storage = { [10000] = 100, [10001] = 100 },
		failStorageKeys = { [10001] = true },
	}))
	local origSet = pLimitRbFail.setStorageValue
	function pLimitRbFail:setStorageValue(key, val)
		local res = origSet(self, key, val)
		if key == 10000 and res == true then
			-- After Dust debit succeeds, make restoring Dust fail too!
			self.failStorageKeys[10000] = true
		end
		return res
	end
	packetHandler.onReceive(pLimitRbFail, makeNetMsg({ 5, 4 }))
	assert(pLimitRbFail.quarantined == true, "Incomplete Dust-limit rollback MUST quarantine player")
	local lastLimitMsg = pLimitRbFail.messages[#pLimitRbFail.messages] or ""
	assert(not lastLimitMsg:find("your Dust was restored", 1, true),
		"Must NOT claim Dust was restored when rollback failed")

	-- 1l. Sliver->Core postcondition mismatch: recoverable restores exact slivers;
	--     unrecoverable rollback MUST trigger rollback_failed AND quarantine the player!
	local pCoreRecov = bindPlayerMethods(makeMockPlayer({
		guid = 143,
		items = { [37109] = 50, [37110] = 0 },
		exchangeExactHook = function(self)
			self.items[37109] = 0
			return true, env.RETURNVALUE_NOERROR
		end,
	}))
	local okCR, reasonCR = env.ForgeTransactions.convertSliversToCores(pCoreRecov, 1)
	assert(okCR == false and reasonCR == "conversion_failed" and pCoreRecov.items[37109] == 50 and pCoreRecov.items[37110] == 0,
		"Recoverable Sliver->Core postcondition mismatch must restore all slivers cleanly")

	local pCoreMismatch = bindPlayerMethods(makeMockPlayer({
		guid = 144,
		items = { [37109] = 50, [37110] = 0 },
		exchangeExactHook = function(self)
			self.items[37109] = 0
			return true, env.RETURNVALUE_NOERROR
		end,
		addExactHook = function() return false, env.RETURNVALUE_NOTENOUGHROOM end,
	}))
	local okCM, reasonCM = env.ForgeTransactions.convertSliversToCores(pCoreMismatch, 1)
	assert(okCM == false and reasonCM == "rollback_failed",
		"Unrecoverable Sliver->Core postcondition must trigger rollback_failed, got: " .. tostring(reasonCM))
	assert(pCoreMismatch.quarantined == true, "Unrecoverable Sliver->Core mismatch MUST quarantine player")
end

-- ============================================================================
-- 2. Weapon Proficiency: Lunar Orb atomic consume, async race guard & pricing
-- ============================================================================
do
	local env = makeBaseEnv()
	local requestHandler, loginEvent, logoutEvent, saveEvent, shutdownEvent
	local scheduledEvents = {}
	local nextEventId = 1
	local asyncQueue = {}
	local syncQueries = {}
	local dbRows = {}
	local acceptAsync = true
	local failSyncQueries = false
	local flushAsyncCalls = 0
	local nowMs = 100000
	local quarantinedGuids = {}

	env.os = setmetatable({
		mtime = function() return nowMs end,
		time = function() return 1700000000 end,
	}, { __index = os })
	env.Game = {
		quarantinePlayer = function(guid, stage, commitUnknown)
			quarantinedGuids[guid] = { stage = stage, commitUnknown = commitUnknown == true }
			return true
		end,
		isPlayerQuarantined = function(guid)
			return quarantinedGuids[guid] ~= nil
		end,
	}
	env.json = { decode = function() return {} end }
	env.ItemType = function(id)
		return {
			getId = function() return id end,
			getClientId = function() return id end,
			getWeaponType = function() return env.WEAPON_SWORD end,
			getName = function() return "magic sword" end,
			isTwoHanded = function() return false end,
		}
	end
	env.NetworkMessage = function() return makeNetMsg() end
	env.PacketHandler = function()
		requestHandler = { register = function() end }
		return requestHandler
	end
	env.GlobalEvent = function(name)
		local ev = { register = function() end }
		if name == "WeaponProficiencySave" then saveEvent = ev end
		if name == "WeaponProficiencyShutdown" then shutdownEvent = ev end
		return ev
	end
	env.CreatureEvent = function(name)
		local ev = { register = function() end }
		if name == "WeaponProficiencyLogin" then loginEvent = ev end
		if name == "WeaponProficiencyLogout" then logoutEvent = ev end
		return ev
	end
	env.addEvent = function(fn, delay, a1, a2, a3)
		local id = nextEventId
		nextEventId = nextEventId + 1
		scheduledEvents[id] = { fn = function() fn(a1, a2, a3) end, delay = delay }
		return id
	end
	env.stopEvent = function(id) scheduledEvents[id] = nil end
	env.db = {
		query = function(q)
			syncQueries[#syncQueries + 1] = q
			if failSyncQueries then
				return false
			end
			return true
		end,
		asyncQuery = function(q, cb)
			if not acceptAsync then
				return false
			end
			asyncQueue[#asyncQueue + 1] = { query = q, cb = cb }
			return true
		end,
		flushAsyncTasks = function()
			flushAsyncCalls = flushAsyncCalls + 1
			return true
		end,
		storeQuery = function(q)
			if q:find("SELECT VERSION()", 1, true) then
				return false
			end
			if #dbRows == 0 then
				return false
			end
			return 1
		end,
		escapeString = function(s) return "'" .. tostring(s) .. "'" end,
	}
	local function runAllScheduledEvents()
		local batch = {}
		for id, entry in pairs(scheduledEvents) do
			scheduledEvents[id] = nil
			batch[#batch + 1] = entry.fn
		end
		for _, fn in ipairs(batch) do
			fn()
		end
		return #batch
	end
	local rowCursor = 1
	env.result = {
		getDataInt = function(_, col) return dbRows[rowCursor][col] end,
		getDataString = function(_, col) return dbRows[rowCursor][col] end,
		next = function()
			rowCursor = rowCursor + 1
			return rowCursor <= #dbRows
		end,
		free = function() rowCursor = 1 end,
	}

	assert(load(readFile("data/scripts/network/proficiency/proficiency.lua"), "proficiency", "t", env))()

	-- Verify Lunar Ascension Orb no longer defines an unsafe RAM-only StoreDeliverLuaOffer hook.
	assert(env.StoreDeliverLuaOffer == nil,
		"proficiency.lua must not register a non-transactional StoreDeliverLuaOffer hook")

	-- Pick a valid weapon ID from the real catalog.
	local catalog = dofile(root .. "/data/scripts/network/proficiency/weapon_catalog.lua")
	local weaponId
	for id in pairs(catalog) do
		if not weaponId or id < weaponId then weaponId = id end
	end
	assert(weaponId, "Expected at least one weapon in weapon_catalog.lua")

	-- Seed DB row with 3+ unlocked levels, perk (0,0) selected, and modifier rank 1 on (0,0).
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}

	local p = makeMockPlayer({
		guid = 77,
		storage = { [10000] = 325, [10001] = 325, [90760] = 2 },
	})
	loginEvent.onLogin(p)

	local function sendAction(actionByte, itemId, level, pos)
		local bytes = { actionByte, itemId % 256, math.floor(itemId / 256) }
		if level ~= nil then bytes[#bytes + 1] = level end
		if pos ~= nil then bytes[#bytes + 1] = pos end
		requestHandler.onReceive(p, makeNetMsg(bytes))
	end

	-- 2a. Trigger an async save and leave it IN FLIGHT on DatabaseTasks.
	-- A 3x event scales regular proficiency XP, but not explicit fixed grants.
	env.Game.getEventMultiplier = function(key)
		assert(key == "double_weapon_proficiency")
		return 3
	end
	env.WeaponProficiencySystem.addExperience(p, nil, 10000, weaponId)
	env.WeaponProficiencySystem.addExperience(p, nil, 700, weaponId, false)
	env.Game.getEventMultiplier = nil
	runAllScheduledEvents()
	assert(#asyncQueue == 1, "Expected 1 in-flight async proficiency save")
	assert(asyncQueue[1].query:find("501000", 1, true), "Expected 500000 + 10000 * 0.01 * 3 + 700")

	-- 2b. Attempting Maximise while async save is in flight MUST be rejected cleanly
	--     without spending any Orb or risking stale async overwrite!
	local consumeCalls = 0
	p.consumeOrbHook = function(self, id, exp, perks, mods)
		consumeCalls = consumeCalls + 1
		assert(id == weaponId and mods:find("0:0:281:10", 1, true), "Expected rank 10 in atomic payload")
		self.storage[90760] = self.storage[90760] - 1
		return true, self.storage[90760], "ok"
	end
	sendAction(6, weaponId, 0, 0) -- ACTION_MAXIMISE_SLOT
	assert(consumeCalls == 0, "Maximise must refuse while an async write for this weapon is in flight")
	assert(p.storage[90760] == 2, "Orb must not be spent while async write is in flight")

	-- 2c. Complete the in-flight async save, then retry Maximise -> MUST succeed atomically!
	asyncQueue[1].cb(true, 1)
	asyncQueue = {}
	sendAction(6, weaponId, 0, 0)
	assert(consumeCalls == 1, "Maximise must invoke atomic DB consume+upgrade once async write drains")
	assert(p.storage[90760] == 1, "Exactly 1 Orb spent")
	assert(#asyncQueue == 0, "Atomic Maximise must NOT schedule a redundant async write")

	-- 2d. Repeated Maximise on already rank-10 modifier must be rejected without spending another Orb!
	sendAction(6, weaponId, 0, 0)
	assert(consumeCalls == 1 and p.storage[90760] == 1, "Already-rank-10 modifier must not consume another Orb")

	-- 2e. DB failure during Maximise leaves modifier rank unchanged and Orb intact!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:2" },
	}
	local pFail = makeMockPlayer({
		guid = 78,
		storage = { [10000] = 325, [10001] = 325, [90760] = 1 },
		consumeOrbHook = function() return false, nil, "db_error" end,
	})
	loginEvent.onLogin(pFail)
	requestHandler.onReceive(pFail, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(pFail.storage[90760] == 1, "Orb must stay intact on DB error")
	-- Refine from rank 2 -> 3 costs min(325, 125 + 2*75) = 275 Dust (proving rank stayed 2, not 10!).
	requestHandler.onReceive(pFail, makeNetMsg({ 5, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(pFail.storage[10000] == 50, "Expected rank-2 refine cost 275 Dust (325 - 275 = 50)")

	-- 2f. Rapid logout -> login while async write is still pending MUST overlay pending state!
	runAllScheduledEvents()
	assert(#asyncQueue >= 1, "Expected async save in flight for pFail")
	env.WeaponProficiencySystem.addExperience(pFail, nil, 5000, weaponId, false)
	logoutEvent.onLogout(pFail)
	-- DB still holds old experience (500000) because asyncQueue hasn't drained yet!
	loginEvent.onLogin(pFail)
	-- Attempt maximise right after fast relogin: must STILL see in-flight async save!
	local calledAfterRelogin = false
	pFail.consumeOrbHook = function() calledAfterRelogin = true; return true, 0, "ok" end
	requestHandler.onReceive(pFail, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(not calledAfterRelogin, "In-flight async tracking must survive fast logout/relogin")
	for _, item in ipairs(asyncQueue) do item.cb(true, 1) end
	asyncQueue = {}

	-- 2g. Shutdown rejection of db.asyncQuery (returns false) flushes draining async tasks
	--     and falls back to synchronous db.query!
	local syncBefore = #syncQueries
	local flushBefore = flushAsyncCalls
	acceptAsync = false
	env.WeaponProficiencySystem.addExperience(pFail, nil, 100, weaponId, false)
	runAllScheduledEvents()
	assert(#syncQueries > syncBefore, "Rejected db.asyncQuery must fall back to synchronous db.query")
	assert(flushAsyncCalls > flushBefore,
		"Sync fallback on rejected db.asyncQuery MUST call db.flushAsyncTasks() so it cannot overtake draining tasks")
	acceptAsync = true

	-- 2h. Verify preserved pricing constants: 2nd modify = 325 Dust, high-rank refine capped at 325 Dust, reshape = 250 Dust.
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:5" },
	}
	local pPrice = makeMockPlayer({
		guid = 79,
		storage = { [10000] = 325, [10001] = 325, [90760] = 0 },
	})
	loginEvent.onLogin(pPrice)
	-- Refine at rank 5: min(325, 125 + 5*75=500) = 325 Dust.
	requestHandler.onReceive(pPrice, makeNetMsg({ 5, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(pPrice.storage[10000] == 0, "Refinement at rank 5 must be capped at 325 Dust")
	-- Second modification must cost 325 Dust.
	pPrice.storage[10000] = 325
	requestHandler.onReceive(pPrice, makeNetMsg({ 4, weaponId % 256, math.floor(weaponId / 256), 1, 0 }))
	assert(pPrice.storage[10000] == 0, "Second modification must cost 325 Dust")
	-- Reshape must cost 250 Dust.
	pPrice.storage[10000] = 250
	requestHandler.onReceive(pPrice, makeNetMsg({ 7, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(pPrice.storage[10000] == 0, "Reshape must cost 250 Dust")
	runAllScheduledEvents()
	for _, item in ipairs(asyncQueue) do item.cb(true, 1) end
	asyncQueue = {}

	-- 2i. CRITICAL REGRESSION: Async save fails AFTER logout & playerCache removal!
	--     Snapshot must be retained, retried offline, AND overlaid if the player relogs before retry completes!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}
	local pLogout = makeMockPlayer({
		guid = 80,
		storage = { [10000] = 325, [10001] = 325, [90760] = 2 },
	})
	loginEvent.onLogin(pLogout)
	-- First write in flight (exp=501000).
	env.WeaponProficiencySystem.addExperience(pLogout, nil, 1000, weaponId, false)
	runAllScheduledEvents()
	assert(#asyncQueue == 1)
	-- Gain more XP (exp=506000) and log out while first write is still in flight -> queues FIFO write #2 & clears playerCache!
	env.WeaponProficiencySystem.addExperience(pLogout, nil, 5000, weaponId, false)
	logoutEvent.onLogout(pLogout)
	assert(#asyncQueue == 2, "Logout with in-flight write must queue FIFO write #2")
	-- Write #1 fails (obsolete) -> must NOT retry obsolete 501000 snapshot while write #2 is in flight!
	local q1 = table.remove(asyncQueue, 1)
	q1.cb(false, 0)
	assert(#asyncQueue == 1, "Obsolete write #1 failure must not re-queue stale snapshot while write #2 is in flight")
	-- Write #2 ALSO fails AFTER player is already offline!
	local q2 = table.remove(asyncQueue, 1)
	q2.cb(false, 0)
	-- Must have scheduled an offline retry (not dropped the progress!).
	local scheduledRetries = runAllScheduledEvents()
	assert(scheduledRetries >= 1 and #asyncQueue == 1,
		"Failed post-logout async save MUST retain snapshot and schedule offline retry")
	assert(asyncQueue[1].query:find("506000", 1, true),
		"Offline retry MUST carry the latest snapshot (506000), not stale 501000")
	-- Fail retry #1 as well, then have player relog BEFORE retry #2 runs!
	table.remove(asyncQueue, 1).cb(false, 0)
	-- Player relogs while DB still has old 500000 row -> loadProfile MUST overlay unconfirmed 506000!
	loginEvent.onLogin(pLogout)
	local observedOrbExp
	pLogout.consumeOrbHook = function(self, _, exp)
		observedOrbExp = exp
		self.storage[90760] = self.storage[90760] - 1
		return true, self.storage[90760], "ok"
	end
	-- No active in-flight query right now, so Maximise commits latest unconfirmed 506000 + rank 10 atomically
	-- AND cancels the pending retry so retry cannot overwrite rank 10!
	requestHandler.onReceive(pLogout, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(observedOrbExp == 506000,
		"Relogin after failed post-logout save MUST overlay unconfirmed 506000 XP, got: " .. tostring(observedOrbExp))
	local retriesAfterOrbCommit = runAllScheduledEvents()
	assert(retriesAfterOrbCommit == 0 and #asyncQueue == 0,
		"Atomic Orb commit must cancel any pending retry for that weapon so stale retries cannot overwrite rank 10")

	-- 2j. Failed synchronous logout save must ALSO preserve unconfirmed snapshot and recover via retry!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}
	local pSyncFail = makeMockPlayer({
		guid = 81,
		storage = { [10000] = 325, [10001] = 325, [90760] = 1 },
	})
	loginEvent.onLogin(pSyncFail)
	env.WeaponProficiencySystem.addExperience(pSyncFail, nil, 7777, weaponId, false)
	failSyncQueries = true
	logoutEvent.onLogout(pSyncFail)
	failSyncQueries = false
	local syncFailRetries = runAllScheduledEvents()
	assert(syncFailRetries >= 1 and #asyncQueue == 1 and asyncQueue[1].query:find("507777", 1, true),
		"Failed sync logout save must preserve 507777 snapshot and recover via bounded retry")
	table.remove(asyncQueue, 1).cb(true, 1)

	-- 2k. Bounded retry exhaustion must stop retrying and quarantine the offline GUID!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}
	local pExhaust = makeMockPlayer({
		guid = 82,
		storage = { [10000] = 325, [10001] = 325, [90760] = 1 },
	})
	loginEvent.onLogin(pExhaust)
	env.WeaponProficiencySystem.addExperience(pExhaust, nil, 3333, weaponId, false)
	runAllScheduledEvents()
	assert(#asyncQueue == 1)
	logoutEvent.onLogout(pExhaust)
	-- Fail initial write + all bounded retries (never infinite!).
	local safetyLoop = 0
	while #asyncQueue > 0 and safetyLoop < 20 do
		safetyLoop = safetyLoop + 1
		table.remove(asyncQueue, 1).cb(false, 0)
		runAllScheduledEvents()
	end
	assert(safetyLoop <= 10, "Retries must be strictly bounded (no infinite loop)")
	assert(quarantinedGuids[82] ~= nil, "Exhausted offline proficiency retries MUST quarantine GUID via SaveManager")

	-- 2l. Lost callback watchdog: a stuck dispatch past timeout must NOT permanently block Maximise!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}
	local pLostCb = makeMockPlayer({
		guid = 83,
		storage = { [10000] = 325, [10001] = 325, [90760] = 1 },
	})
	loginEvent.onLogin(pLostCb)
	env.WeaponProficiencySystem.addExperience(pLostCb, nil, 1234, weaponId, false)
	runAllScheduledEvents()
	assert(#asyncQueue == 1)
	local droppedEntry = table.remove(asyncQueue, 1) -- callback deliberately dropped!
	local lostCbConsumed = false
	pLostCb.consumeOrbHook = function(self)
		lostCbConsumed = true
		self.storage[90760] = self.storage[90760] - 1
		return true, self.storage[90760], "ok"
	end
	-- Immediately blocked while within timeout window:
	requestHandler.onReceive(pLostCb, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(not lostCbConsumed, "Fresh in-flight write must block Maximise")
	-- Advance clock past watchdog timeout (35s): must recover and allow Maximise (not stay wedged forever)!
	nowMs = nowMs + 35000
	requestHandler.onReceive(pLostCb, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	assert(lostCbConsumed, "Lost callback past watchdog timeout must not permanently lock Maximise")
	-- Late arrival of dropped callback must be safely ignored without error or state corruption!
	droppedEntry.cb(false, 0)

	-- 2m. Shutdown event flushes draining async tasks + persists unconfirmed offline snapshots synchronously!
	assert(shutdownEvent ~= nil and shutdownEvent.onShutdown ~= nil,
		"proficiency.lua must register WeaponProficiencyShutdown GlobalEvent")
	local pShut = makeMockPlayer({
		guid = 84,
		storage = { [10000] = 325, [10001] = 325, [90760] = 0 },
	})
	loginEvent.onLogin(pShut)
	env.WeaponProficiencySystem.addExperience(pShut, nil, 4444, weaponId, false)
	runAllScheduledEvents()
	logoutEvent.onLogout(pShut)
	-- Fail async write so snapshot sits waiting for retry, then trigger shutdown!
	table.remove(asyncQueue, 1).cb(false, 0)
	local syncBeforeShut = #syncQueries
	local flushBeforeShut = flushAsyncCalls
	shutdownEvent.onShutdown()
	assert(flushAsyncCalls > flushBeforeShut, "Shutdown must drain async tasks before sync flush")
	assert(#syncQueries > syncBeforeShut, "Shutdown must synchronously flush unconfirmed offline snapshots")
	assert(syncQueries[#syncQueries]:find("504444", 1, true),
		"Shutdown sync flush must persist latest 504444 snapshot")

	-- 2n. Greptile P1 / CodeRabbit Major regression: indeterminate Orb commit while a
	--     pending saveEvent timer exists MUST cancel pending proficiency saves and prevent
	--     flushProfile/onSave/onShutdown from overwriting the committed rank-10 DB state!
	dbRows = {
		{ item_id = weaponId, experience = 500000, perks = "0:0,1:0,2:0", modifiers = "0:0:281:1" },
	}
	local pIndet = makeMockPlayer({
		guid = 85,
		storage = { [10000] = 325, [10001] = 325, [90760] = 1 },
		consumeOrbHook = function(self)
			-- Simulate indeterminate commit: DB committed rank 10, player is quarantined.
			self.quarantined = true
			quarantinedGuids[85] = { stage = "proficiency-lunar-orb-commit", commitUnknown = true }
			return false, nil, "indeterminate"
		end,
	})
	loginEvent.onLogin(pIndet)
	-- Dirties weapon with rank 1 and schedules saveEvent timer (NOT yet in flight on DatabaseTasks).
	env.WeaponProficiencySystem.addExperience(pIndet, nil, 250, weaponId, false)
	-- Trigger Maximise -> indeterminate commit quarantines player 85!
	requestHandler.onReceive(pIndet, makeNetMsg({ 6, weaponId % 256, math.floor(weaponId / 256), 0, 0 }))
	local syncBeforeIndetTimers = #syncQueries
	local asyncBeforeIndetTimers = #asyncQueue
	-- Fire all timers, onSave, and onShutdown: ZERO stale rank-1 writes may be emitted for guid 85!
	runAllScheduledEvents()
	saveEvent.onSave()
	shutdownEvent.onShutdown()
	assert(#syncQueries == syncBeforeIndetTimers and #asyncQueue == asyncBeforeIndetTimers,
		"Quarantined player after indeterminate Orb commit MUST NEVER have stale rank-1 state written to DB")
end

-- ============================================================================
-- 3. Influenced / Fiendish spawn interval (270s) & summon master attribution
-- ============================================================================
do
	local env = makeBaseEnv()
	local registeredInterval, deathEvent
	env.GlobalEvent = function()
		return {
			interval = function(_, ms) registeredInterval = ms end,
			register = function() end,
		}
	end
	env.CreatureEvent = function(name)
		local ev = { register = function() end }
		if name == "InfluencedDeath" then deathEvent = ev end
		return ev
	end
	assert(load(readFile("data/scripts/globalevents/influenced_spawn.lua"), "influenced_spawn", "t", env))()
	assert(registeredInterval == 270000, "Influenced spawn interval must be 270 seconds (270000 ms)")

	local dustAwarded = 0
	local master = makeMockPlayer({ guid = 500 })
	function master:addForgeDust(amount) dustAwarded = amount; return amount end
	function master:addExperience() end
	local summon = {
		isPlayer = function() return false end,
		getMaster = function() return master end,
	}
	local fiendishMonster = {
		isMonster = function() return true end,
		getMonster = function(self) return self end,
		isFiendish = function() return true end,
		isInfluenced = function() return false end,
		getType = function() return { experience = function() return 100 end } end,
	}
	deathEvent.onDeath(fiendishMonster, nil, nil, summon, false, false)
	assert(dustAwarded >= 10 and dustAwarded <= 25, "Summon master must receive Fiendish Dust reward")
end

print("PASS: Forge atomic conversions, Dust limit rollback, Proficiency Orb atomicity/async guard, and Influenced spawn regressions")

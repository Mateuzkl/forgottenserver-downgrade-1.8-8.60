-- Run with: lua .github/tests/coin_purchase.lua [repository root]
-- CoinPurchase.pay: a payment is refunded only when it is confirmed and the delivery failed;
-- an unconfirmed ("indeterminate") payment is never repeated nor refunded.
local root = arg[1] or "."
local logged = {}
logger = { error = function(message) logged[#logged + 1] = message end }
dofile(root .. "/data/lib/core/coin_purchase.lua")

local failures = 0
local function check(name, condition)
	if condition then
		print("PASS  " .. name)
	else
		print("FAIL  " .. name)
		failures = failures + 1
	end
end

-- debit: true | false | "indeterminate"; refund: true | false | "indeterminate"
local function newPlayer(debit, refund)
	local player = { balance = 100, debits = 0, credits = 0 }
	function player:getName() return "Tester" end
	function player:getTibiaCoins() return self.balance end
	function player:removeTibiaCoins(amount)
		self.debits = self.debits + 1
		if debit == true then
			self.balance = self.balance - amount
			return true
		elseif debit == "indeterminate" then
			return false, "indeterminate"
		end
		return false
	end
	function player:addTibiaCoins(amount)
		self.credits = self.credits + 1
		if refund == true then
			self.balance = self.balance + amount
			return true
		elseif refund == "indeterminate" then
			return false, "indeterminate"
		end
		return false
	end
	return player
end

local function delivers(result)
	return function()
		if result then return true end
		return false, "Delivery failed."
	end
end

local p, ok, msg

logged = {}
p = newPlayer(true, true)
ok = CoinPurchase.pay(p, 30, delivers(true), "test")
check("a confirmed payment is delivered", ok and p.balance == 70 and p.credits == 0 and #logged == 0)

logged = {}
p = newPlayer(false, true)
ok, msg = CoinPurchase.pay(p, 30, delivers(true), "test")
check("a refused payment is not delivered", not ok and msg:find("could not be charged", 1, true) ~= nil
	and p.credits == 0)
p = newPlayer(false, true)
p.balance = 10
ok, msg = CoinPurchase.pay(p, 30, delivers(true), "test")
check("a short balance is reported as such", not ok and msg == "Not enough Tibia Coins.")

logged = {}
p = newPlayer(true, true)
ok, msg = CoinPurchase.pay(p, 30, delivers(false), "test")
check("a confirmed payment with a failed delivery is refunded", not ok and p.balance == 100 and p.credits == 1
	and msg:find("refunded", 1, true) ~= nil)

logged = {}
p = newPlayer(true, false)
ok, msg = CoinPurchase.pay(p, 30, delivers(false), "test")
check("a failed refund is reported and logged", not ok and msg:find("refund failed", 1, true) ~= nil and #logged == 1)

logged = {}
p = newPlayer(true, "indeterminate")
ok, msg = CoinPurchase.pay(p, 30, delivers(false), "test")
check("an unconfirmed refund is reported and logged", not ok and msg:find("refund failed", 1, true) ~= nil and #logged == 1)

logged = {}
p = newPlayer("indeterminate", true)
ok = CoinPurchase.pay(p, 30, delivers(true), "test")
check("an unconfirmed payment is delivered once and logged", ok and p.debits == 1 and p.credits == 0 and #logged == 1)

logged = {}
p = newPlayer("indeterminate", true)
ok, msg = CoinPurchase.pay(p, 30, delivers(false), "test")
check("an unconfirmed payment with a failed delivery is never refunded", not ok and p.debits == 1 and p.credits == 0
	and #logged == 1 and msg:find("could not be confirmed", 1, true) ~= nil)

logged = {}
p = newPlayer(true, true)
ok, msg = CoinPurchase.pay(p, 30, function() return false, "Write failed.", "indeterminate" end, "test")
check("a confirmed payment with an unconfirmed delivery is not refunded", not ok and p.credits == 0
	and #logged == 1 and msg:find("delivery could not be confirmed", 1, true) ~= nil)

-- confirmedWrite. writeResult: true | false | "indeterminate"; count: rows the read-back
-- sees (nil: the read-back fails too).
local function stubDb(writeResult, count)
	db = {
		query = function()
			if writeResult == "indeterminate" then return false, "indeterminate" end
			return writeResult
		end,
		storeQuery = function()
			if count == nil then return false end
			return 1
		end,
	}
	result = { getNumber = function() return count end, free = function() end }
end

stubDb(true, 0)
check("a confirmed write is applied", CoinPurchase.confirmedWrite("w", "c") == true)
stubDb(false, 0)
local applied, outcome = CoinPurchase.confirmedWrite("w", "c")
check("a plain write failure is a known failure", applied == false and outcome == nil)
stubDb("indeterminate", 1)
check("a write that lost its acknowledgement but is in place counts as applied",
	CoinPurchase.confirmedWrite("w", "c") == true)
stubDb("indeterminate", 0)
applied, outcome = CoinPurchase.confirmedWrite("w", "c")
check("a missing row after an unknown write is indeterminate (the write may still commit)",
	applied == false and outcome == "indeterminate")
stubDb("indeterminate", nil)
applied, outcome = CoinPurchase.confirmedWrite("w", "c")
check("an unknown write whose read-back fails is indeterminate", applied == false and outcome == "indeterminate")

local function slotDelivery()
	local saved, how = CoinPurchase.confirmedWrite("w", "c")
	if not saved then return false, "Write failed.", how end
	return true
end

-- The Prey slot write that committed but lost its acknowledgement: delivered, no refund.
stubDb("indeterminate", 1)
logged = {}
p = newPlayer(true, true)
ok = CoinPurchase.pay(p, 30, slotDelivery, "test")
check("a slot write that lost its acknowledgement is delivered without a refund", ok and p.credits == 0
	and p.balance == 70)

-- The slot write still running when the read-back looks (it commits later): no refund.
local committedLater = false
db = {
	query = function() return false, "indeterminate" end,
	storeQuery = function() return 1 end,
}
result = {
	getNumber = function() return 0 end, -- the read-back runs before the write commits
	free = function() committedLater = true end, -- ... and the write commits afterwards
}
logged = {}
p = newPlayer(true, true)
ok, msg = CoinPurchase.pay(p, 30, slotDelivery, "test")
check("a slot write that commits after the read-back is never refunded", not ok and committedLater
	and p.credits == 0 and p.balance == 70 and #logged == 1 and msg:find("could not be confirmed", 1, true) ~= nil)

-- A plain slot write failure after a confirmed payment is refunded.
stubDb(false, 0)
logged = {}
p = newPlayer(true, true)
ok = CoinPurchase.pay(p, 30, slotDelivery, "test")
check("a plain slot write failure is refunded", not ok and p.credits == 1 and p.balance == 100)

if failures > 0 then
	print(failures .. " failure(s)")
	os.exit(1)
end
print("all coin purchase checks passed")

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
check("a refused payment is not delivered", not ok and msg == "Not enough Tibia Coins." and p.credits == 0)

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

if failures > 0 then
	print(failures .. " failure(s)")
	os.exit(1)
end
print("all coin purchase checks passed")

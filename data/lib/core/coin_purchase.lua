-- Pays a purchase with the account's Tibia Coins and delivers it.
--
-- The balance is shared by the account's worlds, so it changes with one relative update
-- (player:removeTibiaCoins). When the connection drops during that write its outcome is
-- unknown ("indeterminate"): the coins may or may not have been taken. Such a payment is
-- never repeated nor refunded here; the purchase is delivered (so the player is never
-- charged twice) and the case is logged for the staff to reconcile.
--
-- deliver(player) returns true on success, or false and a message. A refund is only made
-- when the payment is confirmed and the delivery is known to have failed.
--
-- Returns true, or false and a message for the player.
CoinPurchase = {}

local function logCase(message)
	if logger and logger.error then
		logger.error(message)
	else
		print(message)
	end
end

function CoinPurchase.pay(player, cost, deliver, label)
	label = label or "purchase"
	local paid, outcome = player:removeTibiaCoins(cost)
	local indeterminate = not paid and outcome == "indeterminate"
	if not paid and not indeterminate then
		return false, "Not enough Tibia Coins."
	end

	local delivered, err = deliver(player)
	if delivered then
		if indeterminate then
			logCase(string.format("[Coins] %s delivered to %s although the payment of %d coins is unconfirmed; reconcile it.",
			                      label, player:getName(), cost))
		end
		return true
	end

	err = err or "The purchase could not be delivered."
	if indeterminate then
		logCase(string.format("[Coins] %s not delivered to %s and the payment of %d coins is unconfirmed; reconcile it.",
		                      label, player:getName(), cost))
		return false, err .. " The payment could not be confirmed. Contact the staff to check your balance."
	end

	local refunded, refundOutcome = player:addTibiaCoins(cost)
	if refunded then
		return false, err .. " Your Tibia Coins were refunded."
	end
	logCase(string.format("[Coins] Refund of %d coins to %s for a failed %s failed (%s); reconcile it.", cost,
	                      player:getName(), label, tostring(refundOutcome or "error")))
	return false, err .. " The refund failed. Contact the staff to get your Tibia Coins back."
end

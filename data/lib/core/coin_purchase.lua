-- Pays a purchase with the account's Tibia Coins and delivers it.
--
-- The balance is shared by the account's worlds, so it changes with one relative update
-- (player:removeTibiaCoins). When the connection drops during that write its outcome is
-- unknown ("indeterminate"): the coins may or may not have been taken. Such a payment is
-- never repeated nor refunded here; the purchase is delivered (so the player is never
-- charged twice) and the case is logged for the staff to reconcile.
--
-- deliver(player) returns true on success, false and a message when the delivery is known
-- to have failed, or false, a message and "indeterminate" when it may have been applied (its
-- write lost the acknowledgement). A refund is only made when the payment is confirmed and the
-- delivery is known to have failed; every uncertain case is logged instead.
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
		-- A plain failure changed nothing: either the balance is short or the database
		-- refused the write.
		if player:getTibiaCoins() < cost then
			return false, "Not enough Tibia Coins."
		end
		return false, "The Tibia Coins could not be charged. Try again later."
	end

	local delivered, err, deliveryOutcome = deliver(player)
	if delivered then
		if indeterminate then
			logCase(string.format("[Coins] %s delivered to %s although the payment of %d coins is unconfirmed; reconcile it.",
			                      label, player:getName(), cost))
		end
		return true
	end

	err = err or "The purchase could not be delivered."
	if deliveryOutcome == "indeterminate" then
		logCase(string.format("[Coins] %s delivery to %s is unconfirmed (payment of %d coins %s); reconcile it.",
		                      label, player:getName(), cost, indeterminate and "unconfirmed" or "taken"))
		return false, err .. " The delivery could not be confirmed. Contact the staff to check your purchase."
	end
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

-- Runs an idempotent write. A plain failure means it was not applied. A failure with an
-- unknown outcome (the connection dropped: db.query returns false, "indeterminate") is
-- checked by reading the row back: a row in place proves the write applied, but a missing
-- row proves nothing, since the original write may still commit after the read. countQuery
-- must return one row with a column `n`, greater than 0 when the write is in place.
-- Returns true (applied), false (not applied) or false, "indeterminate" (unknown).
function CoinPurchase.confirmedWrite(query, countQuery)
	local ok, outcome = db.query(query)
	if ok then
		return true
	end
	if outcome ~= "indeterminate" then
		return false
	end
	local resultId = db.storeQuery(countQuery)
	if not resultId then
		return false, "indeterminate"
	end
	local applied = result.getNumber(resultId, "n") > 0
	result.free(resultId)
	if applied then
		return true
	end
	return false, "indeterminate"
end

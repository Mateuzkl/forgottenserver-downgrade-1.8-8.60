local TIBIA_COINS_ITEM_ID = 22118
local MAX_TIBIA_COINS = 4294967295

local function shopHistoryExists()
	if db.tableExists then
		return db.tableExists("shop_history")
	end
	return true
end

local function addCoinHistory(player, amount)
	if not shopHistoryExists() then
		return
	end

	db.query("INSERT INTO `shop_history` (`account`, `player`, `date`, `title`, `price`, `costSecond`, `count`, `target`) VALUES (" ..
		player:getAccountId() .. ", " ..
		player:getGuid() .. ", NOW(), " ..
		db.escapeString("Tibia Coins Item") .. ", " ..
		amount .. ", 0, 1, " ..
		db.escapeString("Item " .. TIBIA_COINS_ITEM_ID) .. ")")
end

local tibiaCoins = Action()

function tibiaCoins.onUse(player, item, fromPosition, target, toPosition, isHotkey)
	local currentCoins = player:getTibiaCoins()
	if currentCoins >= MAX_TIBIA_COINS then
		player:sendCancelMessage("You already have the maximum Tibia Coins.")
		return true
	end

	local amount = math.min(item:getCount(), MAX_TIBIA_COINS - currentCoins)
	if amount <= 0 then
		player:sendCancelMessage("Could not redeem Tibia Coins.")
		return true
	end

	-- Credit with one relative update: the balance is shared with the account's other
	-- worlds, which may change it at the same time.
	local credited, outcome = player:addTibiaCoins(amount)
	if not credited then
		if outcome == "indeterminate" then
			-- The credit may have been applied: the coins are consumed so they can never
			-- be credited twice, and the server log holds the case for the staff.
			item:remove(amount)
			player:sendCancelMessage("The redemption could not be confirmed. Contact the staff to check your balance.")
			return true
		end
		player:sendCancelMessage("Could not redeem Tibia Coins.")
		return true
	end
	item:remove(amount)
	addCoinHistory(player, amount)

	player:sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "You redeemed " .. amount .. " Tibia Coins. New balance: " .. player:getTibiaCoins() .. ".")
	player:getPosition():sendMagicEffect(CONST_ME_MAGIC_BLUE)
	return true
end

tibiaCoins:id(TIBIA_COINS_ITEM_ID)
tibiaCoins:register()

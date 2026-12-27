local npc = Game.createNpcType("Banker")
npc:speechBubble(SPEECHBUBBLE_TRADE)
npc:outfit({ lookType = 472, lookHead = 40, lookBody = 95, lookLegs = 114, lookFeet = 27, addons = 1 })
npc:defaultBehavior()

local handler = NpcsHandler(npc)
local greet = handler:keyword(handler.greetWords)
greet:setGreetResponse("Welcome to the bank, |PLAYERNAME|! Need some help with your {bank account}?")

local help = greet:keyword("help")
help:respond(
"You can check the {balance} of your bank account, {deposit} money or {withdraw} it. You can {transfer} money to other characters, provided that they have a vocation, or {change} the coins in your inventory.")

local bankAccount = greet:keyword("bank account")
bankAccount:respond(
"Would you like to know more about the {basic} functions of your bank account, the {advanced} functions, or are you already bored, perhaps?")

local basic = bankAccount:keyword({ "basic", "functions", "job" })
basic:respond("I work in this bank. I can {change} money for you and help you with your {bank account}.")

basic.keywords["balance"] = greet.keywords["balance"]
basic.keywords["deposit"] = greet.keywords["deposit"]
basic.keywords["withdraw"] = greet.keywords["withdraw"]
basic.keywords["transfer"] = greet.keywords["transfer"]
basic.keywords["change"] = greet.keywords["change"]

bankAccount.keywords["balance"] = greet.keywords["balance"]
bankAccount.keywords["deposit"] = greet.keywords["deposit"]
bankAccount.keywords["withdraw"] = greet.keywords["withdraw"]
bankAccount.keywords["transfer"] = greet.keywords["transfer"]
bankAccount.keywords["change"] = greet.keywords["change"]

local advanced = bankAccount:keyword("advanced")
advanced:respond(
"Your bank account will be used automatically when you want to {rent} a house or place an offer on an item on the {market}. Let me know if you want to know about how either one works.")

local rent = advanced:keyword("rent")
rent:respond(
"Once you have acquired a house the rent will be charged automatically from your {bank account} every month.")

local market = advanced:keyword("market")
market:respond(
"If you buy an item from the market, the required gold will be deducted from your bank account automatically. On the other hand, money you earn for selling items via the market will be added to your account. It's easy!")

market.keywords["rent"] = rent

-- Bank Balance
local balance = greet:keyword("balance")
function balance:callback(npc, player, message, handler)
    local balance = player:getBankBalance()
    if balance >= 100000000 then
        return true,
            "I think you must be one of the richest inhabitants in the world! Your account balance is " ..
            balance .. " gold."
    elseif balance >= 10000000 then
        return true, "You have made ten millions and it still grows! Your account balance is " .. balance .. " gold."
    elseif balance >= 1000000 then
        return true,
            "Wow, you have reached the magic number of a million gp!!! Your account balance is " .. balance .. " gold!"
    elseif balance >= 100000 then
        return true, "You certainly have made a pretty penny. Your account balance is " .. balance .. " gold."
    end
    return true, "Your account balance is " .. balance .. " gold."
end

-- Bank Deposit
local deposit = greet:keyword("deposit")
deposit:respond("How much money would you like to deposit?")
local answer = deposit:onAnswer()
function answer:callback(npc, player, message, handler)
    local money = 0
    if message == "all" then
        money = player:getMoney()
    else
        money = tonumber(message)
    end
    local valid = isValidMoney(money)
    if valid then
        if player:getMoney() < money then
            return false, "You don't have enough money to deposit " .. money .. " gold."
        end
        handler:addData(player, "money", money)
        return true, "You want to deposit " .. money .. " gold coins into your bank account?"
    end
    return false, "I'm sorry, but you can't deposit a negative amount of money or no money at all."
end

local accept = answer:keyword({ "yes" })
function accept:callback(npc, player, message, handler)
    local money = handler:getData(player, "money")
    if player:getMoney() < money then
        return false, "You don't have enough money to deposit " .. money .. " gold."
    end
    player:depositMoney(money)
    handler:resetData(player)
    return true, "You have deposited " .. money .. " gold coins into your bank account."
end

local decline = answer:keyword({ "no" })
decline:respond("Ok then, not.")

-- Bank Withdraw
local withdraw = greet:keyword("withdraw")
withdraw:respond("How much money would you like to withdraw?")
local answer = withdraw:onAnswer()
function answer:callback(npc, player, message, handler)
    local money = 0
    if message == "all" then
        money = player:getBankBalance()
    else
        money = tonumber(message)
    end
    local valid = isValidMoney(money)
    if valid then
        if player:getBankBalance() < money then
            return false, "You don't have enough money to withdraw " .. money .. " gold."
        end
        if not player:canCarryMoney(money) then
            return false, "You can't carry that much money."
        end
        handler:addData(player, "money", money)
        return true, "You want to withdraw " .. money .. " gold coins from your bank account?"
    end
    return false, "I'm sorry, but you can't withdraw a negative amount of money or no money at all."
end

local accept = answer:keyword({ "yes" })
function accept:callback(npc, player, message, handler)
    local money = handler:getData(player, "money")
    player:withdrawMoney(money)
    handler:resetData(player)
    return true, "You have withdrawn " .. money .. " gold coins from your bank account."
end

local decline = answer:keyword({ "no" })
decline:respond("Ok then, not.")

-- Bank Transfer
local transfer = greet:keyword("transfer")
transfer:respond("You want to transfer money to another player? Please tell me the amount and the name of the player.")
local answer = transfer:onAnswer()
function answer:callback(npc, player, message, handler)
    local data = string.split(message, " ")
    local money = 0
    local playerName = ""
    for i = 1, #data do
        if tonumber(data[i]) then
            money = tonumber(data[i])
        else
            playerName = playerName ~= "" and playerName .. " " .. data[i] or data[i]
        end
    end
    local receiver = Player.getPlayerDatabaseInfo(playerName)
    if not receiver then
        return false, "There is no one named like " .. playerName
    end
    if receiver.vocation == VOCATION_NONE or player:getVocation() == VOCATION_NONE then
        return false, "You can't transfer money to or from a player without a vocation."
    end
    if receiver.name == player:getName() then
        return false, "You can't transfer money to yourself."
    end
    if not isValidMoney(money) then
        return false, "You can't transfer a negative amount of money or no money at all."
    end
    if player:getBankBalance() < money then
        return false, "You don't have enough money to transfer " .. money .. " gold coins to " .. playerName
    end
    handler:addData(player, "money", money)
    handler:addData(player, "playerName", playerName)
    return true, "You want to transfer money to " .. playerName .. " in the amount of " .. money .. " gold coins?"
end

local accept = answer:keyword({ "yes" })
function accept:callback(npc, player, message, handler)
    local money = handler:getData(player, "money")
    local playerName = handler:getData(player, "playerName")
    local receiver = Player.getPlayerDatabaseInfo(playerName)
    if not player:transferMoneyTo(receiver, money) then
        return false, "You don't have enough money to transfer " .. money .. " gold coins to " .. playerName
    end
    handler:resetData(player)
    return true, "You have transferred " .. money .. " gold coins to " .. playerName
end

local decline = answer:keyword({ "no" })
decline:respond("Ok then, not.")

-- Bank Change
local change = greet:keyword("change")
change:respond(
"Would you like to change your coins? You can change {gold} coins into {platinum} coins, {platinum} coins into {gold} coins, {platinum} coins into {crystal} coins, or {crystal} coins into {platinum} coins.")

-- The player requests the number of coins to receive. Convert whole lots only.
-- Both counts passed to exchangeItemsExact must fit in uint32_t.
local MAX_COIN_COUNT = 4294967295
local gold = { id = ITEM_GOLD_COIN, name = "gold" }
local platinum = { id = ITEM_PLATINUM_COIN, name = "platinum" }
local crystal = { id = ITEM_CRYSTAL_COIN, name = "crystal" }

local function registerExchange(node, source, cost, target, payout)
    local key = "exchange:" .. source.name .. ":" .. target.name
    local invalid = payout == 1 and "Please enter a positive whole number of coins."
        or "Please enter a positive multiple of " .. payout .. " coins."

    local function amounts(message)
        local digits = type(message) == "string" and message:match("^%s*0*([1-9][0-9]*)%s*$")
        if not digits or #digits > 10 then
            return
        end
        local requested = tonumber(digits)
        if requested > MAX_COIN_COUNT or requested % payout ~= 0 then
            return
        end
        -- Division is exact after the remainder check. Keep an integer in Lua.
        local lots = math.floor(requested / payout)
        if lots > math.floor(MAX_COIN_COUNT / cost) then
            return
        end
        return lots * cost, requested
    end

    local function describe(debit, credit)
        return debit .. " " .. source.name .. " coins into " .. credit .. " " .. target.name .. " coins"
    end

    node:respond("How many " .. target.name .. " coins would you like to get?")
    local answer = node:onAnswer()
    function answer:callback(npc, player, message, handler)
        handler:resetData(player)
        local debit, credit = amounts(message)
        if not debit then
            return false, invalid
        end
        if player:getItemCount(source.id) < debit then
            return false, "You don't have enough " .. source.name .. " coins."
        end
        handler:addData(player, key, message)
        return true, "You want to change " .. describe(debit, credit) .. "?"
    end

    local accept = answer:keyword({ "yes" })
    function accept:callback(npc, player, message, handler)
        local pending = handler:getData(player, key)
        handler:resetData(player)
        local debit, credit = amounts(pending)
        if not debit then
            return false, "Please request a new exchange."
        end
        if type(player.exchangeItemsExact) ~= "function" then
            return false, "Coin exchange is temporarily unavailable."
        end
        -- The engine rechecks the inventory and rolls back a failed delivery.
        if not player:exchangeItemsExact(source.id, debit, target.id, credit) then
            return false, "The exchange failed. Please check your coins, capacity and inventory space."
        end
        return true, "You have changed " .. describe(debit, credit) .. "."
    end

    local decline = answer:keyword({ "no" })
    function decline:callback(npc, player, message, handler)
        handler:resetData(player)
        return true, "Ok then, not."
    end
end

registerExchange(change:keyword("gold"), gold, 100, platinum, 1)
local fromPlatinum = change:keyword("platinum")
fromPlatinum:respond(
"Would you like to change your platinum coins into {gold} coins? or would you like to change them into {crystal} coins?")
registerExchange(fromPlatinum:keyword("gold"), platinum, 1, gold, 100)
registerExchange(fromPlatinum:keyword("crystal"), platinum, 100, crystal, 1)
registerExchange(change:keyword("crystal"), crystal, 1, platinum, 100)

-- Fast transfer / deposit / withdraw
local fast = greet:onAnswer()
function fast:callback(npc, player, message, handler)
    local transfer = string.find(message, "transfer")
    if transfer then
        local msg = string.gsub(message, "transfer ", "")
        local data = string.split(msg, " ")
        local money = 0
        local playerName = ""
        for i = 1, #data do
            if tonumber(data[i]) then
                money = tonumber(data[i])
            else
                playerName = playerName ~= "" and playerName .. " " .. data[i] or data[i]
            end
        end
        local receiver = Player.getPlayerDatabaseInfo(playerName)
        if not receiver then
            return false, "There is no one named like '" .. playerName .. "'"
        end
        if receiver.name == player:getName() then
            return false, "You can't transfer money to yourself."
        end
        if receiver.vocation == VOCATION_NONE or player:getVocation() == VOCATION_NONE then
            return false, "You can't transfer money to or from a player without a vocation."
        end
        if not isValidMoney(money) then
            return false, "You can't transfer a negative amount of money or no money at all."
        end
        if player:getBankBalance() < money then
            return false, "You don't have enough money to transfer " .. money .. " gold coins to " .. playerName
        end
        handler:addData(player, "money", money)
        handler:addData(player, "playerName", playerName)
        handler:addData(player, "type", "transfer")
        return true, "You want to transfer money to " .. playerName .. " in the amount of " .. money .. " gold coins?"
    end

    local deposit = string.find(message, "deposit")
    if deposit then
        local sub = string.gsub(message, "deposit ", "")
        local money = 0
        if sub == "all" then
            money = player:getMoney()
        else
            money = tonumber(sub)
        end
        local valid = isValidMoney(money)
        if valid then
            if player:getMoney() < money then
                return false, "You don't have enough money to deposit " .. money .. " gold."
            end
            handler:addData(player, "money", money)
            handler:addData(player, "type", "deposit")
            return true, "You want to deposit " .. money .. " gold coins into your bank account?"
        end
        return false, "I'm sorry, but you can't deposit a negative amount of money or no money at all."
    end

    local withdraw = string.find(message, "withdraw")
    if withdraw then
        local sub = string.gsub(message, "withdraw ", "")
        local money = 0
        if sub == "all" then
            money = player:getBankBalance()
        else
            money = tonumber(sub)
        end
        local valid = isValidMoney(money)
        if valid then
            if player:getBankBalance() < money then
                return false, "You don't have enough money to withdraw " .. money .. " gold."
            end
            if not player:canCarryMoney(money) then
                return false, "You can't carry that much money."
            end
            handler:addData(player, "money", money)
            handler:addData(player, "type", "withdraw")
            return true, "You want to withdraw " .. money .. " gold coins from your bank account?"
        end
        return false, "I'm sorry, but you can't withdraw a negative amount of money or no money at all."
    end
    return false
end

fast.failureResponse = "I don't understand what you mean. Do you want to {deposit}, {withdraw}, or {transfer} money?"

local accept = fast:keyword({ "yes" })
function accept:callback(npc, player, message, handler)
    local money = handler:getData(player, "money")
    local playerName = handler:getData(player, "playerName")
    local receiver = Player.getPlayerDatabaseInfo(playerName)
    local type = handler:getData(player, "type")
    if type == "transfer" then
        if not player:transferMoneyTo(receiver, money) then
            return false, "You don't have enough money to transfer " .. money .. " gold coins to " .. playerName
        end
        handler:resetData(player)
        return true, "You have transferred " .. money .. " gold coins to " .. playerName
    elseif type == "deposit" then
        if player:getMoney() < money then
            return false, "You don't have enough money to deposit " .. money .. " gold."
        end
        player:depositMoney(money)
        handler:resetData(player)
        return true, "You have deposited " .. money .. " gold coins into your bank account."
    elseif type == "withdraw" then
        player:withdrawMoney(money)
        handler:resetData(player)
        return true, "You have withdrawn " .. money .. " gold coins from your bank account."
    end
    return false, "Something went wrong, please try again."
end

local decline = fast:keyword({ "no" })
decline:respond("Ok then, not.")

--[[
    npc tree structure:
    greet
        |- help
        |- bank account
        |   |- basic
        |   |- advanced
        |       |- rent
        |       |- market
        |- balance
        |- deposit
        |   |- answer
        |       |- yes
        |       |- no
        |- withdraw
        |   |- answer
        |       |- yes
        |       |- no
        |- transfer
        |   |- answer
        |       |- yes
        |       |- no
        |- change
        |   |- gold
        |   |   |- answer
        |   |       |- yes
        |   |       |- no
        |   |- platinum
        |   |   |- gold
        |   |   |   |- answer
        |   |   |       |- yes
        |   |   |       |- no
        |   |   |- crystal
        |   |       |- answer
        |   |           |- yes
        |   |           |- no
        |   |- crystal
        |       |- answer
        |           |- yes
        |           |- no
        |- fast (transfer, deposit, withdraw)
            |- yes
            |- no
]]

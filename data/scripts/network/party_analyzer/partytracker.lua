-- Party Hunt Analyzer packet (0x2B).
-- Loot is counted by the engine when it leaves a monster corpse, for whoever carries it (src/lootcollection.h).
local OPCODE_PARTY_ANALYZER = 0x2B

local PRICES_MARKET = 0
local PRICES_LEADER = 1

local recipients = {}

local function supportsPartyAnalyzer(player)
	return player:isUsingOtClient()
end

local function sendPartyEnd(player)
	recipients[player:getId()] = nil
	local out = NetworkMessage(player)
	out:addByte(OPCODE_PARTY_ANALYZER)
	out:addU32(0)
	out:addU32(0)
	out:addByte(0)
	out:addByte(0)
	out:addByte(0)
	out:sendToPlayer(player)
end

-- Every member gets the same report, so it is built once per party.
local function sendPartyReport(party)
	local leader = party:getLeader()
	if not leader then return end

	local members = party:getMembers()
	table.insert(members, 1, leader)
	local receivers = {}
	for _, member in ipairs(members) do
		if supportsPartyAnalyzer(member) then
			receivers[#receivers + 1] = member
		end
	end
	if #receivers == 0 then return end

	local count = math.min(#members, 255)
	local out = NetworkMessage()
	out:addByte(OPCODE_PARTY_ANALYZER)
	out:addU32(party:getAnalyzerStartTime())
	out:addU32(leader:getId())
	out:addByte(party:getAnalyzerPriceType())
	out:addByte(count)
	for index = 1, count do
		local memberId = members[index]:getId()
		local loot, supplies, damage, healing = party:getAnalyzerMemberStats(memberId)
		out:addU32(memberId)
		out:addByte(0)
		out:addU64(loot)
		out:addU64(supplies)
		out:addU64(damage)
		out:addU64(healing)
	end
	out:addByte(1)
	out:addByte(count)
	for index = 1, count do
		local member = members[index]
		out:addU32(member:getId())
		out:addString(member:getName())
	end

	for _, member in ipairs(receivers) do
		recipients[member:getId()] = true
		out:sendToPlayer(member)
	end
end

local partyRefreshEvent = GlobalEvent("PartyAnalyzerPeriodic")
function partyRefreshEvent.onThink(interval)
	local sent = {}
	local online = {}
	for _, player in ipairs(Game.getPlayers()) do
		local party = player:getParty()
		local playerId = player:getId()
		if party then
			local id = party:getAnalyzerId()
			if not sent[id] then
				sent[id] = true
				sendPartyReport(party)
			end
		elseif recipients[playerId] then
			sendPartyEnd(player)
		end
		online[playerId] = recipients[playerId]
	end
	recipients = online
	return true
end
partyRefreshEvent:interval(2000)
partyRefreshEvent:register()

local function togglePrices(party)
	party:setAnalyzerPriceType(party:getAnalyzerPriceType() == PRICES_MARKET and PRICES_LEADER or PRICES_MARKET)
end

local handler = PacketHandler(OPCODE_PARTY_ANALYZER)
function handler.onReceive(player, msg)
	if not supportsPartyAnalyzer(player) then return true end
	local party = player:getParty()
	if not party or party:getLeader() ~= player then return true end

	local action = NetworkGuard.readByte(msg)
	if action == 0 then
		party:resetAnalyzerStats()
	elseif action == 1 then
		togglePrices(party)
	else
		return true
	end
	sendPartyReport(party)
	return true
end
handler:register()

-- The same controls by chat, for clients whose window cannot send them, plus the leader's own prices.
local USAGE = "Use !partyloot reset, market, leader, clear, or price <item name>, <gold>."

local command = TalkAction("!partyloot")
function command.onSay(player, words, param)
	local function answer(text)
		player:sendTextMessage(MESSAGE_INFO_DESCR, text)
		return false
	end

	local party = player:getParty()
	if not party then
		return answer("You are not in a party.")
	end
	if party:getLeader() ~= player then
		return answer("Only the leader of the party can do this.")
	end

	local option, rest = param:trim():match("^(%S*)%s*(.*)$")
	option = option:lower()
	local text
	if option == "reset" then
		party:resetAnalyzerStats()
		text = "The data of this party session was reset."
	elseif option == "market" then
		party:setAnalyzerPriceType(PRICES_MARKET)
		text = "Party loot now uses the market prices."
	elseif option == "leader" then
		party:setAnalyzerPriceType(PRICES_LEADER)
		text = "Party loot now uses your prices. Items without one keep the market price."
	elseif option == "clear" then
		party:clearAnalyzerLeaderPrices()
		text = "Your prices were removed."
	elseif option == "price" then
		local name, price = rest:match("^(.-)%s*,%s*(%d+)$")
		local itemType = name and name ~= "" and ItemType(name)
		if not itemType or itemType:getId() == 0 then
			return answer(USAGE)
		end
		if not party:setAnalyzerLeaderPrice(itemType:getId(), math.tointeger(tonumber(price)) or -1) then
			return answer("This price cannot be used.")
		end
		text = ("%s now counts as %s gold when your prices are in use."):format(itemType:getName(), price)
	else
		return answer(USAGE)
	end
	sendPartyReport(party)
	return answer(text)
end
command:separator(" ")
command:register()

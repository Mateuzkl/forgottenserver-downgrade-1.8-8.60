-- From the repository root run lua5.4 .github/tests/banker_exchange.lua
-- Exercise the real NPC dialogue and per-player state. Only the engine is simulated.
local function noop() end
local function yes() return true end
local npc = { speechBubble = noop, outfit = noop, defaultBehavior = noop }
Game = { createNpcType = function() return npc end }
function RevNpcSysResolveNpcName() return "Banker" end
function NpcFocus() return { isFocused = yes, addFocus = noop } end
function NpcTalkQueue()
    return { addToQueue = function(_, player, msg) player.reply = msg end }
end
function string:replaceTags() return self end
NpcRequirements = { init = yes }
KEYWORDS_GREET, KEYWORDS_FAREWELL = { "hi" }, { "bye" }
TALK, TALKTYPE_PRIVATE_PN = { defaultDelay = 0 }, 1
ITEM_GOLD_COIN, ITEM_PLATINUM_COIN, ITEM_CRYSTAL_COIN = 3031, 3035, 3043
local gold, platinum, crystal = ITEM_GOLD_COIN, ITEM_PLATINUM_COIN, ITEM_CRYSTAL_COIN
local worth = { [gold] = 1, [platinum] = 100, [crystal] = 10000 }
dofile("data/npc/lib/revnpcsys/handler.lua")
dofile("data/npc/lib/revnpcsys/events.lua")

local Player = {}
function Player:isPlayer() return true end
function Player:getName() return "Tester" end
function Player:getGuid() return self.guid end
function Player:getItemCount(id) return self[id] or 0 end
function Player:exchangeItemsExact(src, debit, dst, credit)
    self.calls = self.calls + 1
    assert(math.type(debit) == "integer" and math.type(credit) == "integer")
    assert(debit > 0 and credit > 0 and debit <= 4294967295 and credit <= 4294967295)
    assert(src ~= dst and worth[src] * debit == worth[dst] * credit)
    if self.full or self:getItemCount(src) < debit then return false, 1 end
    self[src], self[dst] = self[src] - debit, self:getItemCount(dst) + credit
    return true, 0
end
function Player:say(message)
    self.reply = nil
    NpcEvents.onSay(npc, self, TALKTYPE_PRIVATE_PN, message)
    return assert(self.reply, "Missing NPC response")
end

local cases = 0
local function run(handler, route, src, cost, dst, payout)
    local greet = handler.keywords.hi
    local function start(count, guid)
        local p = setmetatable({ guid = guid or 1, calls = 0, [src] = count, [dst] = 7 }, { __index = Player })
        handler:resetData(p)
        handler:setTalkState(greet, p)
        p:say("change")
        for _, word in ipairs(route) do p:say(word) end
        assert(handler:getTalkState(p):hasAnswer())
        return p
    end
    local function check(p, remaining, added, calls)
        assert(p[src] == remaining and p[dst] == 7 + added and p.calls == calls)
        assert(handler:getTalkState(p) == greet and not next(handler:getAllData(p)))
        cases = cases + 1
    end
    for _, invalid in ipairs({ "", "0", "-1", "+1", "0.001", "1.0", "1,5", "1e2", "0x64",
                                "100 coins", "4294967296", string.rep("9", 100) }) do
        local p = start(4294967295)
        p:say(invalid)
        check(p, 4294967295, 0, 0)
    end
    for _, bad in ipairs(payout == 100 and { "1", "99", "101", "4294967300" } or { "42949673" }) do
        local p = start(4294967295)
        p:say(bad)
        check(p, 4294967295, 0, 0)
    end
    local request = tostring(payout)
    local p = start(cost - 1)
    p:say(request)
    check(p, cost - 1, 0, 0)

    p = start(cost)
    p:say(request)
    p:say("no")
    check(p, cost, 0, 0)

    for _, failure in ipairs({ "full", "spent", "missingApi" }) do
        p = start(cost)
        p:say(request)
        if failure == "full" then p.full = true end
        if failure == "spent" then p[src] = 0 end
        if failure == "missingApi" then p.exchangeItemsExact = false end
        assert(not p:say("yes"):find("You have changed", 1, true))
        check(p, failure == "spent" and 0 or cost, 0, failure == "missingApi" and 0 or 1)
    end

    p = start(2 * cost)
    p:say(request)
    local pending = handler:getTalkState(p)
    local other = start(3 * cost, 2)
    other:say(" 000" .. (3 * payout) .. " ")
    assert(p:say("yes"):find("You have changed", 1, true))
    check(p, cost, payout, 1)
    assert(not pending.keywords.yes:callback(npc, p, "yes", handler))
    check(p, cost, payout, 1)
    other:say("yes")
    check(other, 0, 3 * payout, 1)
end

for _, path in ipairs({ "data/npc/lua/bank/banker.lua", "data/npc/crystalserver/bank/banker.lua" }) do
    NpcsHandler.Banker = nil
    dofile(path)
    local h = NpcsHandler(npc)
    run(h, { "gold" }, gold, 100, platinum, 1)
    run(h, { "platinum", "gold" }, platinum, 1, gold, 100)
    run(h, { "platinum", "crystal" }, platinum, 100, crystal, 1)
    run(h, { "crystal" }, crystal, 1, platinum, 100)
    print("PASS " .. path)
end
print(cases .. " checks passed (" .. _VERSION .. ")")

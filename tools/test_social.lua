-- Run from the repository root with Lua. No world or database required.
CORE_DIRECTORY = "data"
dofile("data/lib/core/json.lua")
dofile("data/lib/core/packet_handler.lua")

function isScriptsInterface() return true end
local logout
function CreatureEvent(name)
    assert(name == "SocialLogout")
    logout = {register = function() end}
    return logout
end

local players = {}
function Player(id) return players[id] end
Game = {getPlayerByGUID = Player}
function Party(leader)
    leader.party = {
        leader = leader, members = {},
        getLeader = function(self) return self.leader end,
        getMembers = function(self) return self.members end,
        getMemberCount = function(self) return #self.members end,
        getInviteeCount = function(self) return self.invited and 1 or 0 end,
        hasTeamInvite = function(self, id) return self.invited == id and self.social end,
        removeInvite = function(self) self.invited, self.social = nil, nil end
    }
    return leader.party
end

for index, role in ipairs({"Master Sorcerer", "Elder Druid", "Elite Knight"}) do
    local p = {id = index, role = role}
    players[index] = p
    function p:getId() return self.id end
    function p:getName() return self.role end
    function p:getVocation() return self end
    function p:getLevel() return 50 end
    function p:getParty() return self.party end
    function p:inviteToTeam(target)
        if self.veto then return false end
        local party = self.party or Party(self)
        party.invited, party.social = target.id, true
        return true
    end
    function p:isUsingOtClient() return true end
    function p:isInGhostMode() return false end
    function p:sendExtendedOpcode(code, data)
        assert(code == 149 and #data <= 8192)
        local prefix = data:sub(1, 1)
        if prefix == "S" then self.parts = data:sub(2) return true end
        if prefix == "P" then self.parts = self.parts .. data:sub(2) return true end
        if prefix == "E" then data = self.parts .. data:sub(2) end
        self.response = json.decode(data)
        return true
    end
end

CustomBosstiary = {monstersByRaceId = {}}
for i = 1, 1000 do CustomBosstiary.monstersByRaceId[i] = {name = "Boss " .. i} end
dofile("data/scripts/network/social.lua")

local function request(id, raw, rejected)
    local p = players[id]
    p.response = nil
    NetworkGuard.clearPlayer(p)
    local packet = {
        pos = 0,
        len = function() return #raw + 2 end,
        tell = function(m) return m.pos end,
        seek = function(m, n) m.pos = n end,
        getString = function(m) m.pos = #raw + 2 return raw end,
        getU16 = function(m) m.pos = m.pos + 2 return #raw end
    }
    PacketHandlers[0x4F](p, packet)
    if raw:match("^allowInspect|") then
        assert(not p.response)
        return
    end
    assert(p.response and (p.response.error ~= nil) == (rejected == true), raw)
    return p.response
end

assert(#request(1, "teams|catalogue").catalogue.Boss == 1001)
request(1, "create|30|30|30|110|11111|Boss|1|0|0", true)
request(1, "create|3|2|30|110|10000|Boss|2|0|0")
request(3, "apply|1", true)
request(2, "apply|1")
request(2, "update|3|2|20|100|11111|||0|0", true)
local edited = request(1, "update|2|2|20|100|11111|||0|0")
assert(edited.teams[1].size == 3 and edited.teams[1].min == 20)
assert(edited.members[1].status == "Leader" and edited.members[2].status == "Pending")
assert(edited.teams[1].activity == "Boss 1")
request(2, "apply|1", true)
local token = edited.members[2].id
request(3, "decide|" .. token .. "|accept", true)
request(2, "leave")
dofile("data/scripts/network/social.lua")
assert(#request(1, "teams").teams == 1)
request(2, "apply|1")
request(1, "decide|" .. token .. "|accept", true)
request(1, "decide|" .. token .. "|decline", true)
token = request(1, "teams").members[2].id
request(1, "decide|" .. token .. "|invalid", true)
players[1].veto = true
request(1, "decide|" .. token .. "|accept", true)
players[1].veto = false
assert(request(1, "decide|" .. token .. "|accept").teams[1].free == 1)
assert(request(1, "update|3|1|20|100|11111|||0|0").teams[1].free == 1)
assert(players[1].party:hasTeamInvite(2))
players[1].party:removeInvite()
players[1].party.members = {players[2]}
players[2].party = players[1].party
assert(request(2, "teams").teams[1].status == "Joined")
logout.onLogout(players[2])
players[1].party.members, players[2].party = {}, nil
assert(request(1, "teams").teams[1].free == 2)
assert(#request(1, "leave").teams == 0)
local timer
function addEvent(callback, delay, id, start)
    timer = {callback = callback, delay = delay, id = id, start = start}
    return 1
end
function stopEvent() timer = nil end
local immediate = request(1, "create|||20|50|10100|Hunt|2|0|0")
assert(immediate.teams[1].autoSize and immediate.teams[1].autoSlots and not timer)
local start = os.time() + 600
request(1, "update|||20|50|10100|||" .. start .. "|0")
assert(timer.delay >= 2399000 and timer.delay <= 2400000)
request(1, "update|||20|50|10100|||0|0")
assert(not timer)
request(1, "update|||20|50|10100|||" .. start .. "|0")
local function inviteDruid()
    request(2, "apply|1")
    local pending = request(1, "teams").members[2]
    request(1, "decide|" .. pending.id .. "|accept")
    assert(players[1].party:hasTeamInvite(2))
end
inviteDruid()
dofile("data/scripts/network/social.lua")
timer.callback(timer.id, timer.start)
assert(not players[1].party.invited)
assert(#request(1, "teams").teams == 0)

local party = players[1].party
local listing = "create|2||1|100|11111|Hunt|1|0|"
request(1, listing .. "0")
inviteDruid()
dofile("data/scripts/network/social.lua")
assert(request(1, "teams").members[2].status == "Accepted")
request(1, "leave")
assert(not party.invited)
request(1, listing .. "0")
inviteDruid()
party.social = false -- manually revoked and then re-invited outside Social
request(1, "leave")
assert(party.invited == 2)
party:removeInvite()
party.members, players[2].party = {players[2]}, party
assert(request(1, listing .. "0").teams[1].free == 0)
request(3, "apply|1", true)
request(1, "leave")
assert(request(1, listing .. "1").members[2].status == "Party")
party.members, players[2].party = {}, nil
local roster = request(1, "teams")
assert(#roster.members == 1 and roster.teams[1].free == 1)
request(2, "apply|1")
players[2].isInGhostMode = function() return true end
assert(#request(1, "teams").members == 1)
players[2].isInGhostMode = function() return false end
request(2, "apply|1")
party.leader = players[3]
assert(#request(1, "teams").teams == 0)
players[1].party = nil
request(2, listing .. "0")
request(2, "leave")
-- Exercise the same request path as a client with stale or forged permissions.
local profile = {id = 2, name = "Elder Druid", mine = 1, audience = 2, accepted = 1, privacy = "000001000000"}
db = {storeQuery = function() return profile end, escapeString = function(name) return name end}
MultiWorld = {sqlFilter = function() return "" end}
local function field(row, key) return row[key] end
result = {getNumber = field, getString = field, free = function() end}
CONST_SLOT_HEAD, CONST_SLOT_AMMO = 1, 10
for _, player in ipairs(players) do
    player.getGuid = player.getId
    function player:getSlotItem() return nil end
    function player:getGuild() return nil end
    function player:getOutfit() return {lookType = 128} end
end
local query = "inspect|Elder Druid"
local search = request(1, "search|Elder Druid").profile
assert(search.canInspect and not search.equipment and not search.level)
assert(#request(1, query).inspection.playerDescriptions == 0)
profile.privacy = "000100000000"
assert(request(1, query, true).query == profile.name)
profile.privacy = "000101000000"
assert(request(1, query).inspection.playerDescriptions[1][2] == "50")
profile.accepted = 0
request(1, query, true)
request(2, "allowInspect|1")
assert(request(1, "search|Elder Druid").profile.canInspect)
assert(#request(1, query).inspection.playerDescriptions == 0)
players[2].getGuild = function() return {getName = function() return "Explorers" end} end
PreySystem = {getActiveNames = function() return {[2] = "Dragon"} end}
local details = request(1, query).inspection.playerDescriptions
assert(details[1][1] == "Guild" and details[1][2] == "Explorers")
assert(details[2][1] == "Active Prey 2" and details[2][2] == "Dragon")
players[2].getGuild = players[1].getGuild
PreySystem = nil
profile.audience = 4
request(1, query, true)
profile.audience = 2
request(2, "allowInspect|0")
request(1, query, true)
profile.accepted = 1
assert(request(1, query).inspection)
profile.accepted = 0
request(2, "allowInspect|1")
logout.onLogout(players[2])
request(1, query, true)
profile.privacy = "000000000001"
assert(request(1, query).inspection)
profile.mine = 4
request(1, query, true)
profile.mine, profile.audience = 1, 4
request(1, query, true)
profile.audience = 2
players[2].isInGhostMode = function() return true end
request(1, query, true)
players[2] = nil
request(1, query, true)
-- Exercise contact transitions through the wire handler, including failed reads.
local link = {id = 2, sender = 0, accepted = 0, first_group = 0, second_group = 0}
local used, incoming, blocks, write = 199, 199, 0
local row = {id = 0}
result.next = function() return false end
MultiWorld.isEnabled = function() return true end
Game.getWorldName = function() return "Test" end
MultiWorld.sqlFilter = function(alias) return "AND " .. alias .. ".world_id=1" end
db.query = function(sql) write = sql return true end
db.storeQuery = function(sql)
    if sql:find("SELECT p.id,l.sender", 1, true) then return link end
    if sql:find("COUNT(*) AS n", 1, true) then
        assert(sql:find("p.deletion=0 AND p.world_id=1", 1, true))
        if sql:find("WHERE mine=4", 1, true) then return {n = blocks} end
        return {n = sql:find("sender<>", 1, true) and incoming or used}
    end
    if sql:find("SELECT links.*", 1, true) then return row end
    if sql:find("SELECT COALESCE", 1, true) then return {privacy = "000000000000", badges = "1100"} end
    error(sql)
end
request(1, "link|2|invite")
assert(write:find("INSERT INTO social_links", 1, true))
write, incoming = nil, 200
request(1, "link|2|invite", true)
link.sender, link.request_id, used = 2, "9007199254740993", 200
row = {id = 2, name = "Elder Druid", mine = 2, theirs = 2, sender = 2, accepted = 0,
    created = 1000, request_id = link.request_id}
local old = request(1, "contacts").contacts[1].id
assert(old == "2:9007199254740993")
-- The same player cancels and sends a new request in the same second.
link.request_id, row.request_id = "9007199254740994", "9007199254740994"
local fresh = request(1, "contacts").contacts[1].id
assert(fresh ~= old)
request(1, "link|" .. fresh .. "|accept", true)
request(1, "link|" .. fresh .. "|block")
assert(write:find("first_group=4", 1, true))
blocks, write = 200, nil
request(1, "link|" .. fresh .. "|block", true)
blocks, used = 0, 199
request(1, "link|2|accept", true)
for _, op in ipairs({"accept", "remove", "block"}) do
    request(1, "link|" .. old .. "|" .. op, true)
end
assert(not write)
row = {id = 0}
request(1, "link|" .. fresh .. "|accept")
assert(write:find("SET accepted=1", 1, true))
assert(write:find("AND accepted=0 AND request_id=9007199254740994", 1, true))
link.accepted = 1
request(1, "link|2|group|1")
assert(write:find("SET first_group=1", 1, true))
request(1, "link|2|group|4", true)
request(1, "link|2|remove")
assert(write:find("DELETE FROM social_links", 1, true))
request(1, "link|2|block")
assert(write:find("first_group=4", 1, true))
link.first_group = 4
request(1, "link|2|unblock")
link.first_group, link.second_group = 0, 4
local blocked = request(1, "link|2|invite", true).error
link.id, link.second_group = 0, 0
assert(request(1, "link|2|invite", true).error == blocked)
request(1, "save|badges|0010", true)
assert(request(1, "save|badges|1100").badges[2].visible)
db.storeQuery = function() return false end
for _, raw in ipairs({"settings", "contacts", "search|Elder Druid", "link|2|invite", "save|privacy|000000000000"}) do
    request(1, raw, true)
end
print("Social team, contact, inspection and transport checks passed")

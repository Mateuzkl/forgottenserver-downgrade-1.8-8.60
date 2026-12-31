-- Run from the TFS root with Lua. No server, credentials or disk writes needed.
local now, files, players, peers = 1000, {}, {}, {}
local handler, poll
local function yes() return true end
function PacketHandler(id) assert(id == 78) handler={register=yes} return handler end
function GlobalEvent() poll={interval=yes,register=yes} return poll end
function CreatureEvent() return {register=yes} end
Game={getPlayers=function() return {} end}
function Player(id) return players[id] end
NetworkGuard={readString=function(msg) return msg end, remaining=function() return 0 end,cooldown=yes}
json={encode=function(data) return data end,decode=function(data) return data end}
local loadVoice=assert(loadfile("data/scripts/network/voice.lua"))
os.time=function() return now end
os.mtime=os.time
os.getenv=function() return "test" end
os.remove=function(path) files[path]=nil end
os.rename=function(a,b) files[b]=files[a] files[a]=nil return true end
io.open=function(path,mode)
    if mode=="r" and not files[path] then return end
    return {write=function(_,value) files[path]=value return true end,
        close=yes,read=function() return files[path] end}
end
loadVoice()
local function player(id,name)
    local p={getId=function() return id end,getGuid=function() return 100+id end,
        isUsingOtClient=yes,getName=function() return name end}
    function p:sendExtendedOpcode(op,data)
        if op==154 then self.ui=data else assert(op==155) self.grant=data end
    end
    players[id]=p
    handler.onReceive(p,"join:")
    return p
end
local a,b,c=player(1,"Alice"),player(2,"Bob"),player(3,"Carol")
local send=handler.onReceive
send(a,"create:")
send(b,"accept:")
assert(b.ui.owner=="")
send(a,"invite:Bob")
assert(b.ui.invite=="Alice")
send(b,"reject:")
assert(b.ui.invite=="")
send(a,"invite:Bob")
now=now+61
poll.onThink()
send(b,"accept:")
assert(b.ui.owner=="")
send(a,"invite:Bob")
send(b,"accept:")
assert(b.ui.owner=="Alice" and #a.ui.members==2)
send(b,"kick:Alice")
assert(#a.ui.members==2)
local old=files["test/roster.json"]
local oldRoom
for _,row in ipairs(old.entries) do if row.id==101 then oldRoom=row.channel end end
local function reply(snapshot)
    files["test/grants.json"]={instance=snapshot.instance,revision=snapshot.revision,
        grants={{id=102,channel=oldRoom,payload="granted"}}}
    poll.onThink()
end
reply(old)
assert(b.grant=="granted")
send(a,"kick:Bob")
assert(b.grant=="" and not b.ui.joined and #a.ui.members==1)
reply(old)
reply(files["test/roster.json"])
assert(b.grant=="")
send(b,"join:")
for _,row in ipairs(files["test/roster.json"].entries) do
    assert(row.channel~=oldRoom)
    if row.id==102 then assert(row.channel:match("lobby$")) end
end
send(a,"invite:Carol")
send(c,"accept:")
send(c,"leave:")
assert(c.ui.owner=="" and #a.ui.members==1)
players[1]=nil
poll.onThink()
assert(#files["test/roster.json"].entries==2)
print("PASS voice membership, expiry, decline, roles, kick, stale grant, rejoin, leave, logout")

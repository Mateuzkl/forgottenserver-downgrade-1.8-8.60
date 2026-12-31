-- Opt-in: only the TFS account and the local issuer should have access here.
local dir = os.getenv("FONTICAK_VOICE_DIR")
if not dir or dir == "" then return end
local input, output = dir .. "/roster.json", dir .. "/grants.json"
local peers, invitations = {}, {}
local serial, revision, sentAt = 0, 0, 0
local instance = tostring(os.time()) .. "-" .. tostring(os.mtime())
local function key()
    serial = serial + 1
    return instance .. "-" .. serial
end

local function online(member)
    local player = Player(member.id)
    if player and player:getGuid() == member.guid then return player end
end

local function room(member)
    local group = member.group
    if group then
        if group.members[member.guid] ~= member then return nil end
        return group.key
    end
    return instance .. "-lobby"
end

local function notify(member, message)
    local player = online(member)
    if not player then return end
    local group, invite = member.group, invitations[member.guid]
    local names = {}
    if group then
        for _, other in pairs(group.members) do names[#names + 1] = other.name end
        table.sort(names)
    end
    player:sendExtendedOpcode(154, json.encode({
        owner = group and group.owner.name or "", members = names, joined = member.joined,
        invite = invite and invite.group.owner.name or "", message = message or ""
    }))
end

local function refresh(group)
    for _, member in pairs(group.members) do notify(member) end
end

-- Only publish an authorization snapshot. Signing keys never enter TFS.
local function publish()
    revision = revision + 1
    local entries = {}
    for _, member in pairs(peers) do
        local channel = room(member)
        if member.joined and channel and online(member) then
            entries[#entries + 1] = {id = member.guid, channel = channel}
        end
    end
    local f = io.open(input .. ".tmp", "w")
    if not f then return end
    local ok = f:write(json.encode({instance = instance, revision = revision, time = os.time(), entries = entries}))
    if not f:close() or not ok then return end
    os.remove(input)
    if os.rename(input .. ".tmp", input) then sentAt = os.time() end
end

local function revoke(member)
    local player = online(member)
    if player then player:sendExtendedOpcode(155, "") end
end

local function leave(member)
    local group = member.group
    revoke(member)
    member.group = nil
    if not group then return end
    group.members[member.guid] = nil
    -- Rotate the room on every removal. A previously signed JWT cannot
    -- authorize the next room, even on self-hosted LiveKit.
    group.key = key()
    if group.owner == member then
        local _, nextOwner = next(group.members)
        group.owner = nextOwner
        for guid, invitation in pairs(invitations) do
            if invitation.group == group then
                invitations[guid] = nil
                if peers[guid] then notify(peers[guid]) end
            end
        end
    end
    refresh(group)
end

local function remove(member)
    leave(member)
    peers[member.guid], invitations[member.guid] = nil, nil
end

local handler = PacketHandler(0x4E)
function handler.onReceive(player, msg)
    if not player:isUsingOtClient() then return true end
    local raw = NetworkGuard.readString(msg, 64)
    if not raw or NetworkGuard.remaining(msg) ~= 0 then return true end
    local action, name = raw:match("^(%l+):([^%c:]*)$")
    if not action then return true end
    local id = player:getGuid()
    local m = peers[id]
    if action == "join" then
        if not NetworkGuard.cooldown(player, "voice.join", 500) then return true end
        if m and m.id ~= player:getId() then remove(m) m = nil end
        m = m or {guid=id, name=player:getName(), id=player:getId()}
        m.joined, peers[id] = true, m
    elseif not m or m.id ~= player:getId() then return true
    elseif action == "stop" then
        if not m.joined then return true end
        m.joined = false
        revoke(m)
    elseif not NetworkGuard.cooldown(player, "voice.control", 250) then return true
    elseif action == "create" and not m.group then
        invitations[id] = nil
        revoke(m)
        m.group = {key=key(), owner=m, members={[id]=m}}
        m.joined = true
    elseif action == "leave" and m.group then
        leave(m)
    elseif action == "accept" or action == "reject" then
        local inv = invitations[id]
        invitations[id] = nil
        if action == "accept" and inv and inv.expires > os.time() and inv.group.owner and not m.group then
            local count = 0
            for _ in pairs(inv.group.members) do count = count + 1 end
            if count >= 12 then notify(m, "Group full") return true end
            revoke(m)
            m.group, m.joined = inv.group, true
            m.group.members[id] = m
            refresh(m.group)
        elseif inv and inv.group.owner then
            notify(inv.group.owner, "Invitation declined")
        end
    elseif (action == "invite" or action == "kick") and m.group and m.group.owner == m then
        local target
        for _, other in pairs(peers) do
            if other.name:lower() == name:lower() and online(other) then target = other break end
        end
        if not target or target == m then notify(m, "Character unavailable") return true end
        if action == "invite" and not target.group and not invitations[target.guid] then
            invitations[target.guid] = {group=m.group, expires=os.time()+60}
            notify(target)
            notify(m, "Invitation sent")
            return true
        elseif action == "kick" and target.group == m.group then
            leave(target)
            target.joined = false
            notify(target, "Removed from group")
        else notify(m, "Action unavailable") return true end
    else notify(m, "Action unavailable") return true end
    notify(m)
    publish()
    return true
end
handler:register()

-- Advertise support only after the game protocol and client modules are ready.
local function advertise(id)
    local player = Player(id)
    if player and player:isUsingOtClient() then
        player:sendExtendedOpcode(154, '{"ready":true}')
    end
end
local login = CreatureEvent("VoiceLogin")
function login.onLogin(player)
    addEvent(advertise, 750, player:getId())
    return true
end
login:register()
for _, player in ipairs(Game.getPlayers()) do advertise(player:getId()) end

local poll = GlobalEvent("VoiceGrants")
function poll.onThink()
    local dirty = false
    for guid, m in pairs(peers) do
        if not online(m) then remove(m) dirty = true
        elseif invitations[guid] and invitations[guid].expires <= os.time() then
            invitations[guid] = nil
            notify(m, "Invitation expired")
        end
    end
    if dirty or (next(peers) and os.time() - sentAt >= 10) then publish() end
    local f = io.open(output, "r")
    if not f then return true end
    local content = f:read("*a")
    f:close()
    os.remove(output)
    local ok, result = pcall(json.decode, content)
    if not ok or type(result) ~= "table" or result.instance ~= instance or result.revision ~= revision then return true end
    for _, grant in ipairs(result.grants or {}) do
        local m = peers[grant.id]
        local player = m and online(m)
        if player and m.joined and room(m) == grant.channel then
            player:sendExtendedOpcode(155, grant.payload)
        end
    end
    return true
end
poll:interval(250)
poll:register()
publish()

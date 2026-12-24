-- Requests use a dedicated client packet. Cast spectators cannot dispatch PacketHandlers.
-- Replies use OTC's chunked extended JSON transport (8192 byte limit per string).
local handler = PacketHandler(0x4F)
local actions = {}
local function send(player, data)
    if not player or not player:isUsingOtClient() then return end
    local payload = json.encode(data)
    if #payload <= 8000 then return player:sendExtendedOpcode(149, payload) end
    for i = 1, #payload, 8000 do
        local prefix = i == 1 and "S" or (i + 7999 >= #payload and "E" or "P")
        if not player:sendExtendedOpcode(149, prefix .. payload:sub(i, i + 7999)) then break end
    end
end

local function integer(value, low, high)
    local n = tonumber(value)
    if n and n >= low and n <= high and n % 1 == 0 then return n end
end

local function vocation(player)
    return player:getVocation():getName():match("(%a+)$")
end

local publicInspect = {}
local leave = dofile(CORE_DIRECTORY .. "/lib/social/teams.lua")(actions, send, integer, vocation)
dofile(CORE_DIRECTORY .. "/lib/social/contacts.lua")(actions, send, integer, publicInspect)

local logout = CreatureEvent("SocialLogout")
function logout.onLogout(player)
    publicInspect[player:getId()] = nil
    leave(player)
    return true
end
logout:register()

function handler.onReceive(player, msg)
    if not player:isUsingOtClient() then return end
    local raw = NetworkGuard.readString(msg, 256)
    if not raw or NetworkGuard.remaining(msg) ~= 0 or raw:find("%c") then return end
    local fields = {}
    for value in (raw .. "|"):gmatch("([^|]*)|") do fields[#fields + 1] = value end
    local action = table.remove(fields, 1)
    -- Session-only preference. Never throttle a revocation after a quick toggle.
    if action == "allowInspect" then
        publicInspect[player:getId()] = #fields == 1 and fields[1] == "1" or nil
        return
    end
    if not actions[action] then return end
    local key = action == "save" and fields[1] == "privacy" and "privacy" or action
    local query = (action == "search" or action == "inspect") and fields[1] or nil
    if not NetworkGuard.cooldown(player, "social." .. key, 300) then
        if action == "contacts" or action == "teams" or action == "settings" then return end
        return send(player, {action = key, query = query, error = "Please wait a moment and refresh."})
    end
    local err = actions[action](player, fields)
    if err then send(player, {action = key, query = query, error = err}) end
end
handler:register()

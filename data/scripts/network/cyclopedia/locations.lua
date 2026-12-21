-- ProtocolGame registers the ExtendedOpcode event for OTC players on login.
-- Only public world NPCs are shared. Never put player-specific data in this cache.
local OPCODE, REQUEST = 148, "locations:1"
local CHUNK_SIZE, CACHE_SECONDS = 7400, 60
local packets, expiresAt, cooldowns = nil, 0, {}

-- Services implemented by dialogue callbacks have no native type flag.
-- Custom NPCs can override these defaults with npcConfig.locationService.
local services = {}
local function register(kind, names)
    for name in names:gmatch("[^|]+") do services[name:lower()] = kind end
end
register("Bank", "Atur|Ebenizer|Eighty|Elgar|Eva|Ferks|Finarfin|Gnomillion|Guild Banker|Jefrey|Jessica|Kaya|Kepar|Lokur|Murim|Muzir|Naji|Raffael|Rokyn|Siestaar|Suzy|Tesha|Virgil|Znozel")
register("Travel", "Anderson|Brodrosch|Buddel|Carlson|Charles|Chemar|Cornell|Gewen|Gurbasch|Imbul|Iyad|Jack Fate|Junkar|Kendra|Lorek|Maris|Melian|Nielson|Old Adall|Pemaret|Petros|Pino|Rapanaio|Scrutinon|Sebastian|Svenson|Tanyt|Thorgrin|Tonar|Tonar Oskayaat|Urks The Mute|Uzon|Ziyad")

local function serviceOf(name, bubble)
    local npcType = NpcType(name)
    local kind = npcType and npcType:parameters("locationService")
    if kind and kind:match("^%a+$") and kind ~= "Temple" and kind ~= "Depot" then return kind end
    local key = name:lower():gsub(" %b()$", "")
    if key:match("^captain ") or key:match("^ferryman ") or key == "captain" then return "Boat" end
    if services[key] then return services[key] end
    local shop = npcType and npcType:parameters("locationShop")
    if shop == "Shop" or shop == "Potions" then return shop end
    return (bubble == SPEECHBUBBLE_TRADE or bubble == SPEECHBUBBLE_QUESTTRADER) and "Shop" or "NPC"
end

local function appearanceOf(npc)
    local o = npc:getOutfit()
    if o.lookType > 0 then
        return table.concat({o.lookType, o.lookHead, o.lookBody, o.lookLegs, o.lookFeet, o.lookAddons, o.lookMount}, ",")
    end
    if o.lookTypeEx > 0 then
        local id = ItemType(o.lookTypeEx):getClientId()
        if id and id >= 100 then return tostring(id) end
    end
end

local function clean(text)
    return (text:gsub("[|%c]", " "):sub(1, 100))
end

local function nearbyTown(towns, pos)
    -- Prefer the NPC's floor, keeping a nearby town for NPCs upstairs or underground.
    local limit = 110 * 110
    local nearest, best = nil, limit
    local fallback, fallbackDistance = "", limit
    for _, town in ipairs(towns) do
        local dx, dy = town.x - pos.x, town.y - pos.y
        local distance = dx * dx + dy * dy
        if town.z == pos.z then
            if distance <= best then nearest, best = town.name, distance end
        elseif distance <= fallbackDistance then
            fallback, fallbackDistance = town.name, distance
        end
    end
    return nearest or fallback
end

local function buildPackets()
    local rows, towns = {clean(configManager.getString(configKeys.MAP_NAME))}, {}
    for _, town in ipairs(Game.getTowns()) do
        local pos, name = town:getTemplePosition(), clean(town:getName())
        if pos.x > 0 and pos.y > 0 and pos.z <= 15 then
            towns[#towns + 1] = {name = name, x = pos.x, y = pos.y, z = pos.z}
        end
    end
    for _, npc in ipairs(Game.getNpcs()) do
        local bubble = npc:getSpeechBubble()
        if npc:getInstanceId() == 0 and not npc:getMaster() and not npc:isInGhostMode()
            and bubble ~= SPEECHBUBBLE_HIRELING then
            local name, pos = npc:getName(), npc:getPosition()
            local kind = serviceOf(name, bubble)
            local appearance = appearanceOf(npc)
            local tile = Tile(pos)
            if name ~= "" and appearance and kind ~= "Hidden" and tile and not tile:getHouse() then
                rows[#rows + 1] = table.concat({clean(name), kind, nearbyTown(towns, pos), pos.x, pos.y, pos.z, appearance}, "|")
            end
        end
    end

    local payload = table.concat(rows, "\n") .. "\n"
    local count = math.ceil(#payload / CHUNK_SIZE)
    local result = {}
    for i = 1, count do
        local header = string.format("L1|%d|%d|", i, count)
        result[i] = header .. payload:sub((i - 1) * CHUNK_SIZE + 1, i * CHUNK_SIZE)
    end
    return result
end

local event = CreatureEvent("ExtendedOpcode")
function event.onExtendedOpcode(player, opcode, buffer)
    if opcode ~= OPCODE or buffer ~= REQUEST or not player:isUsingOtClient() then return end
    local now, id = os.time(), player:getId()
    if now < (cooldowns[id] or 0) then return end
    if now >= expiresAt then
        packets = buildPackets()
        expiresAt = now + CACHE_SECONDS
        for key, deadline in pairs(cooldowns) do
            if deadline <= now then cooldowns[key] = nil end
        end
    end
    cooldowns[id] = now + 5
    for _, packet in ipairs(packets) do
        if not player:sendExtendedOpcode(OPCODE, packet) then break end
    end
end
event:register()

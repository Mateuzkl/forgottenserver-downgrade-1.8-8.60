-- Only public equipment attributes belong here. A full look description may
-- contain player-written text, and container weight can include its contents.
local function element(combat)
    return getCombatName(combat) or "unknown"
end

local function describe(item, slot)
    local kind = item:getType()
    local count = kind:isStackable() and item:getCount() or 1
    local rows, icons = {}, {}
    local function add(key, value)
        if value and value ~= 0 and value ~= "" then
            rows[#rows+1] = {key, tostring(value)}
        end
    end

    add("Armor", item:getArmor())
    add("Attack", item:getAttack())
    if kind:getElementDamage() > 0 then
        add("Elemental Attack", kind:getElementDamage() .. " " .. element(kind:getElementType()))
    end
    add("Defense", item:getDefense())
    add("Extra Defense", item:getExtraDefense())
    if item:getShootRange() > 1 then add("Range", item:getShootRange()) end
    if item:getHitChance() ~= 0 then add("Hit Chance", item:getHitChance() .. "%") end
    add("Required Level", kind:getMinReqLevel())
    add("Required Magic Level", kind:getMinReqMagicLevel())
    if kind:isContainer() then add("Capacity", kind:getCapacity()) end
    if count > 1 then add("Quantity", count) end
    if kind:hasShowCharges() then add("Charges", tostring(item:getCharges())) end
    if kind:hasShowDuration() then
        local seconds = kind:getDuration()
        if item:hasAttribute(ITEM_ATTRIBUTE_DURATION) then seconds = math.floor(item:getDuration() / 1000) end
        if seconds > 0 then add("Duration", Game.getCountdownString(seconds, true, true)) end
    end
    add("Classification", item:getClassification())
    local abilities = kind:getAbilities()
    if abilities then
        local function bonuses(values, name, format, scale)
            for i, value in ipairs(values or {}) do
                if value ~= 0 then add(name(i-1), format:format(value / (scale or 1))) end
            end
        end
        bonuses(abilities.skills, getSkillName, "%+g")
        bonuses(abilities.stats, getStatName, "%+g")
        for i, value in ipairs(abilities.statsPercent) do
            if value ~= 0 then add(getStatName(i-1), ("%+g%%"):format(value - 100)) end
        end
        bonuses(abilities.specialMagicLevel, function(i) return element(2^i) .. " magic level" end, "%+g")
        bonuses(abilities.specialSkills, getSpecialSkillName, "%+g%%", 100)
        bonuses(abilities.absorbPercent, function(i) return "Protection " .. element(2^i) end, "%+g%%")
        bonuses(abilities.boostPercent, function(i) return "Boost " .. element(2^i) end, "%+g%%")
        add("Speed", math.floor(abilities.speed / 2))
        if abilities.regeneration then add("Effect", "Regeneration") end
    end
    if configManager.getBoolean(configKeys.IMBUEMENT_SYSTEM_ENABLED) and item:getImbuementSlots() > 0 then
        local active = item:getImbuements() or {}
        for i = 1, math.min(item:getImbuementSlots(), 3) do
            local name, icon = "Empty Slot", 0
            local imb = active[i]
            if imb then
                name, icon = ImbuingWindow.getInspectionInfo(imb)
                local seconds = imb:getDuration()
                name = ("%s %02d:%02dh"):format(name, math.floor(seconds / 3600), math.floor(seconds % 3600 / 60))
            end
            icons[i] = icon or 0
            add("Imbuement Slot " .. i, name)
        end
    end
    add("Weight", ("%.2f oz"):format(kind:getWeight(count) / 100))
    add("Description", kind:getDescription())
    return {slot = slot, id = kind:getClientId(), count = count, tier = item:getTier(),
        name = item:getName(), descriptions = rows, imbuements = icons}
end

return function(player, profile)
    local items, details = {}, {}
    for slot = CONST_SLOT_HEAD, CONST_SLOT_AMMO do
        local item = player:getSlotItem(slot)
        if item then items[#items+1] = describe(item, slot) end
    end
    if profile.level then
        details = {{"Level", tostring(profile.level)}, {"Vocation", profile.vocation}}
    end
    local guild = player:getGuild()
    if guild then details[#details+1] = {"Guild", guild:getName()} end
    if PreySystem and PreySystem.getActiveNames then
        local names = PreySystem.getActiveNames(player)
        for slot = 1, 3 do
            if names[slot] then details[#details+1] = {"Active Prey " .. slot, names[slot]} end
        end
    end
    local look = player:getOutfit()
    local outfit
    if look.lookType > 0 then
        outfit = {type = look.lookType, head = look.lookHead, body = look.lookBody,
            legs = look.lookLegs, feet = look.lookFeet, addons = look.lookAddons}
    end
    return {playerName = profile.name, creatureId = player:getId(), outfit = outfit,
        playerDescriptions = details, inventoryItems = items}
end

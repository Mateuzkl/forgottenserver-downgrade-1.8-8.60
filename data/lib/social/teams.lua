return function(actions, send, integer, vocation)
    local teams, membership = {}, {}
    local roles = {"Druid", "Knight", "Paladin", "Sorcerer", "Monk"}
    local catalogue = {
        Boss = {"-- unspecified --"}, Hunt = {"-- unspecified --", "Experience", "Loot", "Bestiary"},
        Quest = {"-- unspecified --", "Access", "Missions"}, Other = {"-- unspecified --", "Exploration", "Training"}
    }
    local function bosses()
        if #catalogue.Boss > 1 then return end
        local names = {}
        for _, entry in pairs(CustomBosstiary and CustomBosstiary.monstersByRaceId or {}) do
            names[#names + 1] = entry.name
        end
        table.sort(names)
        for _, name in ipairs(names) do table.insert(catalogue.Boss, name) end
    end

    local function remove(team, id)
        membership[id], team.people[id] = nil, nil
        if id == team.leader then
            if team.timer then stopEvent(team.timer) end
            teams[id] = nil
            for other in pairs(team.people) do membership[other] = nil end
        end
    end

    local function prune()
        for id, t in pairs(teams) do
            local leader = Player(id)
            if not leader or leader:isInGhostMode() or (t.time > 0 and os.time() >= t.time + 1800) then
                remove(t, id)
            else
                local party = leader:getParty()
                local invitations = {}
                if party then
                    for _, p in ipairs(party:getInvitees()) do invitations[p:getId()] = true end
                end
                for pid, status in pairs(t.people) do
                    if status == "Accepted" or status == "Joined" then
                        local member = Player(pid)
                        local group = member and member:getParty()
                        if group and group:getLeader():getId() == id then
                            t.people[pid] = "Joined"
                        elseif not invitations[pid] then
                            remove(t, pid)
                        end
                    end
                end
            end
        end
    end

    local function free(t)
        local n = t.free
        for _, status in pairs(t.people) do
            if status == "Accepted" or status == "Joined" then n = n - 1 end
        end
        return n
    end

    local function refresh(player, includeCatalogue, updated)
        prune()
        local id, listings, members = player:getId(), {}, {}
        for leader, t in pairs(teams) do
            local owner = Player(leader)
            listings[#listings + 1] = {
                id = leader, name = owner:getName(), kind = t.kind, activity = t.activity,
                min = t.min, max = t.max, size = t.size, free = free(t), mask = t.mask,
                time = t.time, status = t.people[id] or ""
            }
            if leader == id then
                listings[#listings].autoSize = t.autoSize
                listings[#listings].autoSlots = t.autoSlots
                for pid, status in pairs(t.people) do
                    local p = Player(pid)
                    if p then
                        members[#members + 1] = {id = pid, name = p:getName(), level = p:getLevel(),
                            vocation = vocation(p), status = status}
                    end
                end
            end
        end
        table.sort(listings, function(a, b) return a.id < b.id end)
        table.sort(members, function(a, b)
            if a.id == id or b.id == id then return a.id == id and b.id ~= id end
            return a.name < b.name
        end)
        send(player, {teams = listings, members = members, owner = teams[id] ~= nil, updated = updated,
            catalogue = includeCatalogue and catalogue or nil})
    end

    function actions.teams(player, args)
        bosses()
        refresh(player, args[1] == "catalogue")
    end

    local function expire(id, start)
        local team = teams[id]
        if not team or team.time ~= start then return end
        team.timer = nil
        remove(team, id)
        local leader = Player(id)
        if leader then refresh(leader) end
    end

    local function configure(player, a, updating)
        prune()
        bosses()
        local id, now = player:getId(), os.time()
        local existing = teams[id]
        if updating and not existing then
            refresh(player)
            return "Your team is no longer listed."
        end
        if (not updating and membership[id]) or player:isInGhostMode() then return "Cannot create a team right now." end
        local size = a[1] == "" and 30 or integer(a[1], 2, 30)
        local slots = a[2] == "" and 0 or integer(a[2], 0, 29)
        local low, high = integer(a[3], 1, 99999), integer(a[4], 1, 99999)
        local mask, kind, index = a[5], a[6], integer(a[7], 1, 65535)
        local activity = existing and existing.activity or (catalogue[kind] and catalogue[kind][index])
        if existing then kind = existing.kind end
        local start = integer(a[8], 0, now + 86500)
        if not size or not slots or not low or not high or low > high or not activity
            or not mask or not mask:match("^[01][01][01][01][01]$") or mask == "00000"
            or not start or (start > 0 and start < now - 60 and (not existing or start ~= existing.time)) then
            return "Check levels, activity, vocations, time and available slots (team size 2-30)."
        end
        local party = player:getParty()
        if party and party:getLeader():getId() ~= id then return "Only the party leader can assemble a team." end
        local people = existing and existing.people or {[id] = "Leader"}
        if not updating and party and a[9] == "1" then
            local members = party:getMembers()
            for _, p in ipairs(members) do
                if membership[p:getId()] then return "A party member already has a team." end
                people[p:getId()] = "Party"
            end
        end
        local occupied, reserved = 0, 0
        for _, status in pairs(people) do
            if status ~= "Pending" then occupied = occupied + 1 end
            if status == "Accepted" or status == "Joined" then reserved = reserved + 1 end
        end
        if a[2] == "" then slots = math.max(0, size - occupied) end
        if a[1] == "" and a[2] ~= "" then size = math.max(2, occupied + slots) end
        size = math.max(size, occupied + slots)
        if size > 30 then return "Team size cannot exceed 30." end
        if existing and existing.timer then stopEvent(existing.timer) end
        teams[id] = {leader = id, people = people, min = low, max = high, mask = mask, size = size,
            autoSize = a[1] == "", autoSlots = a[2] == "", free = slots + reserved,
            kind = kind, activity = activity, time = start}
        if start > 0 then teams[id].timer = addEvent(expire, (start + 1800 - now) * 1000, id, start) end
        for pid in pairs(people) do membership[pid] = id end
        refresh(player, false, true)
    end

    function actions.create(player, a)
        return configure(player, a, false)
    end

    function actions.update(player, a)
        return configure(player, a, true)
    end

    local function eligible(t, p)
        if p:isInGhostMode() or p:getParty() or p:getLevel() < t.min or p:getLevel() > t.max then return false end
        for i, role in ipairs(roles) do
            if role == vocation(p) then return t.mask:sub(i, i) == "1" end
        end
        return false
    end

    function actions.apply(player, a)
        prune()
        local t, id = teams[integer(a[1], 1, 4294967295)], player:getId()
        if not t or membership[id] or free(t) < 1 or not eligible(t, player) then
            return "You cannot join this team. Check level, vocation, party and open slots."
        end
        local count = 0
        for _ in pairs(t.people) do count = count + 1 end
        if count >= 60 then return "Too many applications." end
        membership[id], t.people[id] = t.leader, "Pending"
        refresh(player)
        refresh(Player(t.leader))
    end

    function actions.decide(player, a)
        prune()
        local t, pid = teams[player:getId()], integer(a[1], 1, 4294967295)
        if not t or t.people[pid] ~= "Pending" then return "Application no longer available." end
        local target = Player(pid)
        if a[2] == "accept" and target then
            if free(t) < 1 or not eligible(t, target) then return "This player cannot be invited." end
            local party = player:getParty() or Party(player)
            if not party or party:getLeader():getId() ~= player:getId() or not party:addInvite(target) then
                return "Could not send the party invitation."
            end
            t.people[pid] = "Accepted"
        else
            remove(t, pid)
        end
        refresh(player)
        if target then refresh(target) end
    end

    local function leave(player)
        local id = player:getId()
        local t = teams[membership[id]]
        if not t then return end
        if t.people[id] == "Accepted" then
            local owner = Player(t.leader)
            local party = owner and owner:getParty()
            if party and party:getLeader():getId() == t.leader then party:removeInvite(player) end
        end
        remove(t, id)
        if t.leader ~= id and Player(t.leader) then refresh(Player(t.leader)) end
    end
    function actions.leave(player)
        leave(player)
        refresh(player)
    end
    local logout = CreatureEvent("SocialLogout")
    function logout.onLogout(player)
        leave(player)
        return true
    end
    logout:register()
end

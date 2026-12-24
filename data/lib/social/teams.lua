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
            teams[id] = nil
            for other in pairs(team.people) do membership[other] = nil end
        end
    end

    local function prune()
        for id, t in pairs(teams) do
            local leader = Player(id)
            if not leader or leader:isInGhostMode() or os.time() >= t.expires then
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

    local function refresh(player, includeCatalogue)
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
        send(player, {teams = listings, members = members, owner = teams[id] ~= nil,
            catalogue = includeCatalogue and catalogue or nil})
    end

    function actions.teams(player, args)
        bosses()
        refresh(player, args[1] == "catalogue")
    end

    function actions.create(player, a)
        prune()
        bosses()
        local id, now = player:getId(), os.time()
        if membership[id] or player:isInGhostMode() then return "Cannot create a team right now." end
        local size = integer(a[1], 2, 30)
        local slots = size and integer(a[2], 1, size - 1)
        local low, high = integer(a[3], 1, 99999), integer(a[4], 1, 99999)
        local mask, kind, index = a[5], a[6], integer(a[7], 1, 65535)
        local activity = catalogue[kind] and catalogue[kind][index]
        local start = integer(a[8], 0, now + 86500)
        if not slots or not low or not high or low > high or not activity
            or not mask:match("^[01][01][01][01][01]$") or mask == "00000"
            or not start or (start > 0 and start < now - 60) then
            return "Check levels, activity, vocations, time and available slots (team size 2-30)."
        end
        local party = player:getParty()
        if party and party:getLeader():getId() ~= id then return "Only the party leader can assemble a team." end
        local people = {[id] = "Leader"}
        if party and a[9] == "1" then
            local members = party:getMembers()
            if #members + slots >= size then return "Leave room for existing party members." end
            for _, p in ipairs(members) do
                if membership[p:getId()] then return "A party member already has a team." end
                people[p:getId()] = "Party"
            end
        end
        teams[id] = {leader = id, people = people, min = low, max = high, mask = mask, size = size,
            free = slots, kind = kind, activity = activity, time = start, expires = math.max(start, now) + 3600}
        for pid in pairs(people) do membership[pid] = id end
        refresh(player)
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

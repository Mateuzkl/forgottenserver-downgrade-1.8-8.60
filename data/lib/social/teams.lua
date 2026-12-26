return function(actions, send, integer, vocation)
    -- Script reload replaces the packet handler while players, native party
    -- invitations and scheduled expirations are still live. Share their state.
    SocialTeamState = SocialTeamState or {teams = {}, membership = {}, nextApplication = 0x80000000}
    local state = SocialTeamState
    local teams, membership = state.teams, state.membership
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

    -- Only revoke invitations still owned by this listing. A manual re-invite
    -- after a revoke is not a Team Finder invitation.
    local function release(team, pid)
        if team.people[pid] == "Accepted" then
            local leader, target = Player(team.leader), Player(pid)
            local party = leader and leader:getParty()
            if target and party and party:hasTeamInvite(pid) then party:removeInvite(target) end
        end
        membership[pid], team.people[pid], team.applications[pid] = nil, nil, nil
    end

    local function remove(team, id)
        if id ~= team.leader then return release(team, id) end
        if team.timer then stopEvent(team.timer) end
        teams[id] = nil
        for pid in pairs(team.people) do release(team, pid) end
    end

    local function leads(party, id)
        local leader = party and party:getLeader()
        return leader and leader:getId() == id
    end

    local function prune()
        for id, t in pairs(teams) do
            local leader = Player(id)
            local party = leader and leader:getParty()
            if not leader or leader:isInGhostMode() or (party and not leads(party, id))
                or (t.time > 0 and os.time() >= t.time + 1800) then
                remove(t, id)
            else
                for pid, status in pairs(t.people) do
                    local member = Player(pid)
                    local group = member and member:getParty()
                    if not member or member:isInGhostMode() then
                        remove(t, pid)
                    elseif status == "Accepted" and leads(group, id) then
                        t.people[pid] = "Joined"
                    elseif (status == "Joined" or status == "Party") and not leads(group, id)
                        or status == "Accepted" and not (party and party:hasTeamInvite(pid))
                        or status == "Pending" and group then
                        remove(t, pid)
                    end
                end
            end
        end
    end

    -- Include native members even when the leader chose not to import their
    -- names into the listing. Invitations reserve a place until resolved.
    local function occupied(party)
        if not party then return 1 end
        return 1 + party:getMemberCount() + party:getInviteeCount()
    end

    local function free(t)
        return math.max(0, t.capacity - occupied(Player(t.leader):getParty()))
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
                    if p and not p:isInGhostMode() then
                        members[#members + 1] = {id = t.applications[pid] or pid, name = p:getName(), level = p:getLevel(),
                            vocation = vocation(p), status = status}
                    end
                end
            end
        end
        table.sort(listings, function(a, b) return a.id < b.id end)
        table.sort(members, function(a, b)
            if a.status == "Leader" or b.status == "Leader" then return a.status == "Leader" and b.status ~= "Leader" end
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
        if party and not leads(party, id) then return "Only the party leader can assemble a team." end
        local people = existing and existing.people or {[id] = "Leader"}
        if not updating and party and a[9] == "1" then
            local members = party:getMembers()
            for _, p in ipairs(members) do
                if p:isInGhostMode() or membership[p:getId()] then return "A party member is unavailable." end
                people[p:getId()] = "Party"
            end
        end
        local used = occupied(party)
        if a[2] == "" then slots = math.max(0, size - used) end
        if a[1] == "" and a[2] ~= "" then size = math.max(2, used + slots) end
        size = math.max(size, used + slots)
        if size > 30 then return "Team size cannot exceed 30." end
        if existing and existing.timer then stopEvent(existing.timer) end
        teams[id] = {leader = id, people = people, min = low, max = high, mask = mask, size = size,
            autoSize = a[1] == "", autoSlots = a[2] == "", capacity = used + slots,
            applications = existing and existing.applications or {},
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

    -- The client echoes the pending row id in decide. Give each application
    -- a fresh id so an old menu cannot accept a withdrawn and refiled request.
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
        state.nextApplication = state.nextApplication + 1
        t.applications[id] = state.nextApplication
        refresh(player)
        refresh(Player(t.leader))
    end

    function actions.decide(player, a)
        prune()
        local t, token = teams[player:getId()], integer(a[1], 1, 4294967295)
        if not t or not token or (a[2] ~= "accept" and a[2] ~= "decline") then return "Invalid decision." end
        local pid
        for applicant, application in pairs(t.applications) do
            if application == token then pid = applicant break end
        end
        if not pid or t.people[pid] ~= "Pending" then return "Application no longer available." end
        local target = Player(pid)
        if a[2] == "accept" and target then
            if free(t) < 1 or not eligible(t, target) then return "This player cannot be invited." end
            if not player:inviteToTeam(target) then
                return "Could not send the party invitation."
            end
            t.people[pid], t.applications[pid] = "Accepted", nil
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
        remove(t, id)
        if t.leader ~= id and Player(t.leader) then refresh(Player(t.leader)) end
    end
    function actions.leave(player)
        leave(player)
        refresh(player)
    end
    return leave
end

return function(actions, send, integer, publicInspect)
    -- Group 1/2/3 = close friend, friend, contact. Group 4 blocks this pair.
    -- Store one row per unordered pair so crossed invitations cannot create duplicates.
    local levels = {20, 50, 100, 200}
    local function badges(level, flags)
        local items = {}
        for i, required in ipairs(levels) do
            local unlocked = level >= required
            items[i] = {level = required, unlocked = unlocked,
                visible = unlocked and flags:sub(i, i) == "1"}
        end
        return items
    end

    local function settings(player)
        local privacy, flags = "000000000000", "0000"
        local r = db.storeQuery("SELECT privacy, badges FROM social_profiles WHERE player_id=" .. player:getGuid())
        if r then
            privacy, flags = result.getString(r, "privacy"), result.getString(r, "badges")
            result.free(r)
        end
        send(player, {privacy = privacy, badges = badges(player:getLevel(), flags)})
    end
    actions.settings = settings

    function actions.save(player, a)
        local column, flags = a[1], a[2] or ""
        if column ~= "privacy" and column ~= "badges" then return "Invalid preference." end
        if #flags ~= (column == "privacy" and 12 or 4) or flags:find("[^01]") then return "Invalid preferences." end
        if column == "badges" then
            for i, badge in ipairs(badges(player:getLevel(), flags)) do
                if not badge.unlocked and flags:sub(i, i) == "1" then return "Badge locked." end
            end
        end
        if not db.query(("INSERT INTO social_profiles (player_id,%s) VALUES (%d,'%s') ON DUPLICATE KEY UPDATE %s=VALUES(%s)")
            :format(column, player:getGuid(), flags, column, column)) then return "Unable to save preferences." end
        settings(player)
    end

    local function role(id)
        local v = Vocation(id)
        return v and v:getName() or "None"
    end

    local function allowed(flags, group, field)
        local pos = (group - 1) * 3 + field
        return flags:sub(pos, pos) == "1"
    end

    local buildInspection = dofile(CORE_DIRECTORY .. "/lib/social/inspection.lua")

    local function inspectTarget(id, flags, group, self)
        local live = Player(id)
        if not live or live:getGuid() ~= id or live:isInGhostMode() then return end
        if self or publicInspect[live:getId()] or allowed(flags, group, 3) then return live end
    end

    local function contacts(player, changed)
        local id = player:getGuid()
        local rows = {}
        local r = db.storeQuery(([[
            SELECT p.id,p.name,p.level,p.vocation,s.privacy,l.sender,l.created,l.accepted,
              IF(l.first_id=%d,l.first_group,l.second_group) AS mine,
              IF(l.first_id=%d,l.second_group,l.first_group) AS theirs
            FROM social_links l JOIN players p ON p.id=IF(l.first_id=%d,l.second_id,l.first_id)
            LEFT JOIN social_profiles s ON s.player_id=p.id
            WHERE (l.first_id=%d OR l.second_id=%d) AND p.deletion=0 %s ORDER BY p.name
        ]]):format(id,id,id,id,id,MultiWorld.sqlFilter("p")))
        if r then
            repeat
                local mine, theirs = result.getNumber(r, "mine"), result.getNumber(r, "theirs")
                local accepted = result.getNumber(r, "accepted") == 1
                if theirs ~= 4 or mine == 4 then
                    local group = mine == 4 and "blocked" or accepted and "friends"
                        or (result.getNumber(r, "sender") == id and "sent" or "received")
                    local flags = result.getString(r, "privacy") or ""
                    local visible = group == "friends" and allowed(flags, theirs, 1)
                    local canInspect = group == "friends" and inspectTarget(result.getNumber(r,"id"), flags, theirs) ~= nil
                    rows[#rows+1] = {id = result.getNumber(r,"id"), name = result.getString(r,"name"),
                        group = mine, state = group, canInspect = canInspect, date = result.getNumber(r,"created"),
                        level = visible and result.getNumber(r,"level") or "-",
                        vocation = visible and role(result.getNumber(r,"vocation")) or "-"}
                end
            until not result.next(r)
            result.free(r)
        end
        send(player, {contacts = rows, name = player:getName(), changed = changed,
            world = MultiWorld.isEnabled() and Game.getWorldName() or configManager.getString(configKeys.SERVER_NAME)})
    end
    function actions.contacts(player)
        contacts(player)
    end

    local function pair(id, target)
        local low, high = math.min(id,target), math.max(id,target)
        local where = (" WHERE first_id=%d AND second_id=%d"):format(low, high)
        local mine = id == low and "first_group" or "second_group"
        local theirs = id == low and "second_group" or "first_group"
        return where, mine, theirs, low, high
    end

    local function lookup(player, a, inspecting)
        local name = a[1] or ""
        if #name < 2 or #name > 32 then return "Enter a character name." end
        local id = player:getGuid()
        local r = db.storeQuery(([[
            SELECT p.id,p.name,p.level,p.vocation,p.account_id,s.privacy,s.badges,
              IF(l.first_id=%d,l.second_group,l.first_group) AS audience,
              IF(l.first_id=%d,l.first_group,l.second_group) AS mine,l.accepted
            FROM players p LEFT JOIN social_profiles s ON s.player_id=p.id
            LEFT JOIN social_links l ON l.first_id=LEAST(%d,p.id) AND l.second_id=GREATEST(%d,p.id)
            WHERE p.name=%s AND p.deletion=0 %s LIMIT 1
        ]]):format(id,id,id,id,db.escapeString(name),MultiWorld.sqlFilter("p")))
        if not r then return "Character not found." end
        local target, group = result.getNumber(r,"id"), result.getNumber(r,"audience")
        if group == 4 or result.getNumber(r,"mine") == 4 then
            result.free(r)
            return "Character not available."
        end
        if result.getNumber(r,"accepted") ~= 1 then group = 4 end
        local profile = {id = target, name = result.getString(r,"name"), self = target == id, friend = group < 4}
        local flags, account = result.getString(r,"privacy") or "", result.getNumber(r,"account_id")
        local live = inspectTarget(target, flags, group, profile.self)
        profile.canInspect = live ~= nil
        if inspecting and not live then
            result.free(r)
            return "This character is offline or does not allow inspection."
        end
        live = live or Player(target)
        if profile.self or allowed(flags, group, 1) then
            profile.level = live and live:getLevel() or result.getNumber(r,"level")
            profile.vocation = live and live:getVocation():getName() or role(result.getNumber(r,"vocation"))
            profile.badges = {}
            for _, b in ipairs(badges(profile.level, result.getString(r,"badges") or "")) do
                if b.visible then table.insert(profile.badges, "Level " .. b.level) end
            end
        end
        result.free(r)
        if inspecting then
            send(player, {inspection = buildInspection(live, profile)})
            return
        end
        if profile.self or allowed(flags, group, 2) then
            local count = db.storeQuery("SELECT COUNT(*) AS total FROM players WHERE deletion=0 AND account_id="
                .. account .. MultiWorld.sqlFilter())
            if count then
                profile.characters = result.getNumber(count, "total")
                result.free(count)
            end
        end
        send(player, {profile = profile})
    end

    function actions.search(player, a)
        return lookup(player, a, false)
    end

    function actions.inspect(player, a)
        return lookup(player, a, true)
    end

    function actions.link(player, a)
        local id, target, op = player:getGuid(), integer(a[1],1,2147483647), a[2]
        if not target or id == target then return "Invalid character." end
        local where, mine, theirs, low, high = pair(id, target)
        local previous = db.storeQuery("SELECT sender,accepted,first_group,second_group FROM social_links" .. where)
        if previous then
            local blocked = result.getNumber(previous, theirs) == 4 or result.getNumber(previous, mine) == 4
            local canUnblock = result.getNumber(previous, mine) == 4
            local accepted = result.getNumber(previous, "accepted") == 1
            local received = result.getNumber(previous, "sender") == target
            result.free(previous)
            if op == "invite" or (blocked and op ~= "unblock") or (op == "unblock" and not canUnblock)
                or (op == "accept" and (accepted or not received)) or (op == "group" and not accepted) then
                return "Contact action unavailable."
            end
        elseif op ~= "invite" and op ~= "block" then
            return "Contact not found."
        end
        local query
        if op == "invite" or op == "block" then
            local found = db.storeQuery("SELECT id FROM players WHERE deletion=0 AND id=" .. target .. MultiWorld.sqlFilter())
            if not found then return "Character not available." end
            result.free(found)
            local function full(pid)
                local r = db.storeQuery(("SELECT COUNT(*) AS n FROM social_links WHERE "
                    .. "(first_id=%d AND second_group<>4) OR (second_id=%d AND first_group<>4)"):format(pid,pid))
                if not r then return true end
                local n = result.getNumber(r,"n")
                result.free(r)
                return n >= 200
            end
            if op == "invite" and (full(id) or full(target)) then return "Contact list full." end
            if previous then
                query = "UPDATE social_links SET accepted=0," .. mine .. "=4" .. where .. " AND " .. theirs .. "<>4"
            else
                if op == "block" and full(id) then return "Contact list full." end
                query = ("INSERT INTO social_links (first_id,second_id,sender,created,%s) VALUES (%d,%d,%d,%d,%d)")
                    :format(mine,low,high,id,os.time(),op == "block" and 4 or 2)
            end
        elseif op == "unblock" then
            query = "DELETE FROM social_links" .. where .. " AND " .. mine .. "=4 AND " .. theirs .. "<>4"
        else
            where = where .. " AND first_group<>4 AND second_group<>4"
            if op == "accept" then
                query = "UPDATE social_links SET accepted=1" .. where .. " AND sender=" .. target
            elseif op == "remove" then
                query = "DELETE FROM social_links" .. where
            elseif op == "group" and integer(a[3],1,3) then
                query = "UPDATE social_links SET " .. mine .. "=" .. tonumber(a[3]) .. where .. " AND accepted=1"
            else
                return "Invalid contact action."
            end
        end
        if not db.query(query) then return "Contact update failed." end
        contacts(player, op)
        local other = Player(target)
        if other and other:isUsingOtClient() and op ~= "group" then contacts(other) end
    end
end

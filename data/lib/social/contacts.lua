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

    -- storeQuery returns false for both empty results and errors. A left join
    -- against one seed row keeps a successful empty result distinguishable.
    local function settings(player)
        local r = db.storeQuery([[SELECT COALESCE(privacy,'000000000000') AS privacy,
            COALESCE(badges,'0000') AS badges FROM (SELECT 1) seed
            LEFT JOIN social_profiles ON player_id=]] .. player:getGuid())
        if not r then return "Unable to load preferences." end
        local privacy, flags = result.getString(r, "privacy"), result.getString(r, "badges")
        result.free(r)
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
        return settings(player)
    end

    local function role(id)
        local v = Vocation(id)
        return v and v:getName() or "None"
    end

    local function allowed(flags, group, field)
        if not group or group < 1 or group > 4 then return false end
        local pos = (group - 1) * 3 + field
        return flags:sub(pos, pos) == "1"
    end

    local buildInspection = dofile(CORE_DIRECTORY .. "/lib/social/inspection.lua")

    local function canInspect(live, flags, group, self)
        return live ~= nil and not live:isInGhostMode()
            and (self or publicInspect[live:getId()] or allowed(flags, group, 3))
    end

    local function contacts(player, changed)
        local id = player:getGuid()
        local rows = {}
        local r = db.storeQuery(([[
            SELECT links.* FROM (SELECT 1) seed LEFT JOIN (
            SELECT p.id,p.name,p.level,p.vocation,s.privacy,l.sender,l.created,l.accepted,l.request_id,
              IF(l.first_id=%d,l.first_group,l.second_group) AS mine,
              IF(l.first_id=%d,l.second_group,l.first_group) AS theirs
            FROM social_links l JOIN players p ON p.id=IF(l.first_id=%d,l.second_id,l.first_id)
            LEFT JOIN social_profiles s ON s.player_id=p.id
            WHERE (l.first_id=%d OR l.second_id=%d) AND p.deletion=0 %s
            ) links ON TRUE ORDER BY links.name
        ]]):format(id,id,id,id,id,MultiWorld.sqlFilter("p")))
        if not r then return "Unable to load contacts." end
        if result.getNumber(r, "id") > 0 then
            repeat
                local mine, theirs = result.getNumber(r, "mine"), result.getNumber(r, "theirs")
                local accepted = result.getNumber(r, "accepted") == 1
                if theirs ~= 4 or mine == 4 then
                    local group = mine == 4 and "blocked" or accepted and "friends"
                        or (result.getNumber(r, "sender") == id and "sent" or "received")
                    local flags = result.getString(r, "privacy") or ""
                    local visible = group == "friends" and allowed(flags, theirs, 1)
                    local inspect = group == "friends" and canInspect(Game.getPlayerByGUID(result.getNumber(r,"id")), flags, theirs)
                    -- OTC echoes this row key unchanged. Keep BIGINTs as strings.
                    local key = result.getNumber(r,"id")
                    if group == "received" or group == "sent" then
                        key = key .. ":" .. result.getString(r, "request_id")
                    end
                    rows[#rows+1] = {id = key, name = result.getString(r,"name"),
                        group = mine, state = group, canInspect = inspect, date = result.getNumber(r,"created"),
                        level = visible and result.getNumber(r,"level") or "-",
                        vocation = visible and role(result.getNumber(r,"vocation")) or "-"}
                end
            until not result.next(r)
        end
        result.free(r)
        send(player, {contacts = rows, name = player:getName(), changed = changed,
            world = MultiWorld.isEnabled() and Game.getWorldName() or configManager.getString(configKeys.SERVER_NAME)})
    end
    function actions.contacts(player)
        return contacts(player)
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
            FROM (SELECT 1) seed LEFT JOIN players p ON p.name=%s AND p.deletion=0 %s
            LEFT JOIN social_profiles s ON s.player_id=p.id
            LEFT JOIN social_links l ON l.first_id=LEAST(%d,p.id) AND l.second_id=GREATEST(%d,p.id)
            LIMIT 1
        ]]):format(id,id,db.escapeString(name),MultiWorld.sqlFilter("p"),id,id))
        if not r then return "Unable to search for characters." end
        local target, group = result.getNumber(r,"id"), result.getNumber(r,"audience")
        if target == 0 or group == 4 then
            result.free(r)
            return "Character not found."
        end
        if result.getNumber(r,"mine") == 4 then
            result.free(r)
            return "Character not available."
        end
        if result.getNumber(r,"accepted") ~= 1 then group = 4 end
        local profile = {id = target, name = result.getString(r,"name"), self = target == id, friend = group < 4}
        local flags, account = result.getString(r,"privacy") or "", result.getNumber(r,"account_id")
        local live = Game.getPlayerByGUID(target)
        profile.canInspect = canInspect(live, flags, group, profile.self)
        if inspecting and not profile.canInspect then
            result.free(r)
            return "This character is offline or does not allow inspection."
        end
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
            if not count then return "Unable to load account information." end
            profile.characters = result.getNumber(count, "total")
            result.free(count)
        end
        send(player, {profile = profile})
    end

    function actions.search(player, a)
        return lookup(player, a, false)
    end

    function actions.inspect(player, a)
        return lookup(player, a, true)
    end

    -- Incoming requests and blocks have separate limits. Only accepted friends
    -- and outgoing requests spend address book capacity.
    local function checkCapacity(id, bucket)
        -- A full address book must not prevent blocking an incoming request.
        local filter = bucket == "blocked" and "mine=4"
            or bucket == "inbox" and "mine<>4 AND accepted=0 AND sender<>%d"
            or "mine<>4 AND (accepted=1 OR sender=%d)"
        local r = db.storeQuery(([[
            SELECT COUNT(*) AS n FROM (
                SELECT l.accepted,l.sender,IF(l.first_id=%d,l.first_group,l.second_group) AS mine
                FROM social_links l JOIN players p ON p.id=IF(l.first_id=%d,l.second_id,l.first_id)
                WHERE (l.first_id=%d OR l.second_id=%d) AND p.deletion=0 %s
                  AND IF(l.first_id=%d,l.second_group,l.first_group)<>4
            ) links WHERE %s
        ]]):format(id,id,id,id,MultiWorld.sqlFilter("p"),id,filter:format(id)))
        if not r then return "Unable to check contact capacity." end
        local n = result.getNumber(r,"n")
        result.free(r)
        if n >= 200 then
            if bucket == "blocked" then return "Block list full." end
            return bucket == "inbox" and "Invitation inbox full." or "Contact list full."
        end
    end

    function actions.link(player, a)
        local guid, requestId = (a[1] or ""):match("^(%d+):(%d+)$")
        local id, target, op = player:getGuid(), integer(guid or a[1],1,2147483647), a[2]
        if not target or id == target then return "Invalid character." end
        local where, mine, theirs, low, high = pair(id, target)
        local r = db.storeQuery(([[
            SELECT p.id,l.sender,l.accepted,l.first_group,l.second_group,l.request_id
            FROM (SELECT 1) seed LEFT JOIN players p ON p.id=%d AND p.deletion=0 %s
            LEFT JOIN social_links l ON l.first_id=%d AND l.second_id=%d
        ]]):format(target, MultiWorld.sqlFilter("p"), low, high))
        if not r then return "Unable to load contact." end
        local unavailable = result.getNumber(r,"id") == 0 or result.getNumber(r,theirs) == 4
        local blocked = result.getNumber(r,mine) == 4
        local accepted = result.getNumber(r,"accepted") == 1
        local sender = result.getNumber(r,"sender")
        local current = result.getString(r, "request_id")
        result.free(r)
        if unavailable then return "Character not available." end
        local previous, received = sender > 0, sender == target
        local pending = previous and not accepted and not blocked
        if requestId then
            if not pending or requestId ~= current or (op ~= "accept" and op ~= "remove" and op ~= "block") then
                return "Invitation no longer available."
            end
            where = where .. " AND accepted=0 AND request_id=" .. requestId
        elseif op == "accept" or (op == "remove" and pending) then
            return "Refresh your invitations before responding."
        end
        if previous then
            if op == "invite" or (blocked and op ~= "unblock") or (op == "unblock" and not blocked)
                or (op == "accept" and (accepted or not received)) or (op == "group" and not accepted) then
                return "Contact action unavailable."
            end
        elseif op ~= "invite" and op ~= "block" then
            return "Contact not found."
        end
        if op == "invite" or op == "accept" or op == "block" then
            local err = checkCapacity(id, op == "block" and "blocked" or "contacts")
            if not err and op == "invite" then err = checkCapacity(target, "inbox") end
            if err then return err end
        end
        local query
        if op == "invite" or op == "block" then
            if previous then
                query = "UPDATE social_links SET accepted=0," .. mine .. "=4" .. where .. " AND " .. theirs .. "<>4"
            else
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
        local err = contacts(player, op)
        local other = Game.getPlayerByGUID(target)
        if other and other:isUsingOtClient() and op ~= "group" then contacts(other) end
        return err
    end
end

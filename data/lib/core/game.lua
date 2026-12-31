function Game.broadcastMessage(message, messageType)
	if not messageType then messageType = MESSAGE_STATUS_WARNING end

	for _, player in ipairs(Game.getPlayers()) do player:sendTextMessage(messageType, message) end
end

function Game.convertIpToString(ip)
	return string.format("%d.%d.%d.%d", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24)
end

function Game.getReverseDirection(direction)
	if direction == WEST then
		return EAST
	elseif direction == EAST then
		return WEST
	elseif direction == NORTH then
		return SOUTH
	elseif direction == SOUTH then
		return NORTH
	elseif direction == NORTHWEST then
		return SOUTHEAST
	elseif direction == NORTHEAST then
		return SOUTHWEST
	elseif direction == SOUTHWEST then
		return NORTHEAST
	elseif direction == SOUTHEAST then
		return NORTHWEST
	end
	return NORTH
end

function Game.getSkillType(weaponType)
	if weaponType == WEAPON_CLUB then
		return SKILL_CLUB
	elseif weaponType == WEAPON_SWORD then
		return SKILL_SWORD
	elseif weaponType == WEAPON_AXE then
		return SKILL_AXE
	elseif weaponType == WEAPON_DISTANCE then
		return SKILL_DISTANCE
	elseif weaponType == WEAPON_SHIELD then
		return SKILL_SHIELD
	end
	return SKILL_FIST
end

do
	local cdShort = {"d", "h", "m", "s"}
	local cdLong = {" day", " hour", " minute", " second"}
	local function getTimeUnitGrammar(amount, unitID, isLong)
		return isLong and string.format("%s%s", cdLong[unitID], amount ~= 1 and "s" or "") or
			       cdShort[unitID]
	end

	function Game.getTimeInWords(seconds)
		local days = math.floor(seconds / (24 * 3600))
		seconds = seconds % (24 * 3600)
		local hours = math.floor(seconds / 3600)
		seconds = seconds % 3600
		local minutes = math.floor(seconds / 60)
		seconds = seconds % 60

		local timeParts = {}

		if days > 0 then
			table.insert(timeParts, days .. (days > 1 and " days" or " day"))
		end

		if hours > 0 then
			table.insert(timeParts, hours .. (hours > 1 and " hours" or " hour"))
		end

		if minutes > 0 then
			table.insert(timeParts, minutes .. (minutes > 1 and " minutes" or " minute"))
		end

		if seconds > 0 or #timeParts == 0 then
			table.insert(timeParts, seconds .. (seconds > 1 and " seconds" or " second"))
		end

		local timeStr = table.concat(timeParts, ", ")
		local lastComma = timeStr:find(", [%a%d]+$")
		if lastComma then
			timeStr = timeStr:sub(1, lastComma - 1) .. " and" .. timeStr:sub(lastComma + 1)
		end
		return timeStr
	end

	function Game.getCountdownString(duration, longVersion, hideZero)
		if duration < 0 then return "expired" end

		local days = math.floor(duration / 86400)
		local hours = math.floor((duration % 86400) / 3600)
		local minutes = math.floor((duration % 3600) / 60)
		local seconds = math.floor(duration % 60)

		local response = {}
		if hideZero then
			if days > 0 then response[#response + 1] = days .. getTimeUnitGrammar(days, 1, longVersion) end

			if hours > 0 then response[#response + 1] = hours .. getTimeUnitGrammar(hours, 2, longVersion) end

			if minutes > 0 then
				response[#response + 1] = minutes .. getTimeUnitGrammar(minutes, 3, longVersion)
			end

			if seconds > 0 then
				response[#response + 1] = seconds .. getTimeUnitGrammar(seconds, 4, longVersion)
			end
		else
			if days > 0 then
				response[#response + 1] = days .. getTimeUnitGrammar(days, 1, longVersion)
				response[#response + 1] = hours .. getTimeUnitGrammar(hours, 2, longVersion)
				response[#response + 1] = minutes .. getTimeUnitGrammar(minutes, 3, longVersion)
				response[#response + 1] = seconds .. getTimeUnitGrammar(seconds, 4, longVersion)
			elseif hours > 0 then
				response[#response + 1] = hours .. getTimeUnitGrammar(hours, 2, longVersion)
				response[#response + 1] = minutes .. getTimeUnitGrammar(minutes, 3, longVersion)
				response[#response + 1] = seconds .. getTimeUnitGrammar(seconds, 4, longVersion)
			elseif minutes > 0 then
				response[#response + 1] = minutes .. getTimeUnitGrammar(minutes, 3, longVersion)
				response[#response + 1] = seconds .. getTimeUnitGrammar(seconds, 4, longVersion)
			elseif seconds >= 0 then
				response[#response + 1] = seconds .. getTimeUnitGrammar(seconds, 4, longVersion)
			end
		end

		return table.concat(response, " ")
	end
end

function Game.getFormattedWorldTime()
	local worldTime = getWorldTime()
	local hours = math.floor(worldTime / 60)
	local minutes = worldTime % 60
	return string.format("%02d:%02d", hours, minutes)
end

function Game.checkDuplicateStorageKeys(varName)
	local keys = rawget(_G, varName)
	if type(keys) ~= "table" then
		return false, {}
	end

	local pathsById, visited = {}, {}
	local function visit(values, path)
		-- A shared subtable is one set of declarations; cycles are not new keys.
		if visited[values] then return end
		visited[values] = true

		local names = {}
		for key in next, values do names[#names + 1] = key end
		table.sort(names, function(a, b)
			local left, right = tostring(a), tostring(b)
			if left == right then return type(a) < type(b) end
			return left < right
		end)
		for _, key in ipairs(names) do
			local value = rawget(values, key)
			local name
			if type(key) == "string" and key:match("^[%a_][%w_]*$") then
				name = path .. "." .. key
			else
				name = path .. "[" .. (type(key) == "string" and string.format("%q", key) or tostring(key)) .. "]"
			end
			if type(value) == "table" then
				visit(value, name)
			elseif type(value) == "number" then
				local paths = pathsById[value] or {}
				paths[#paths + 1] = name
				pathsById[value] = paths
			end
		end
	end
	visit(keys, varName)

	local duplicates = {}
	for id, paths in pairs(pathsById) do
		if #paths > 1 then duplicates[#duplicates + 1] = id end
	end
	table.sort(duplicates)
	local details = {}
	for _, id in ipairs(duplicates) do
		local paths = pathsById[id]
		table.sort(paths)
		details[#details + 1] = string.format("ID %s: %s", tostring(id), table.concat(paths, ", "))
	end
	return #duplicates > 0 and duplicates or false, details
end

function Game.saveDebugAssert(playerGuid, assertLine, date, description, comment)
	db.asyncQuery(
		"INSERT INTO `player_debugasserts` (`player_id`, `assert_line`, `date`, `description`, `comment`) VALUES(" ..
			playerGuid .. ", " .. db.escapeString(assertLine) .. ", " .. db.escapeString(date) .. ", " ..
			db.escapeString(description) .. ", " .. db.escapeString(comment) .. ")")
end

do
	local periodMultiplier = {
		[RENTPERIOD_DAILY] = 1,
		[RENTPERIOD_WEEKLY] = 7,
		[RENTPERIOD_MONTHLY] = 30,
		[RENTPERIOD_YEARLY] = 365
	}

	local day = 24 * 60 * 60

	local function getHousePaidUntil(rentPeriod)
		local multiplier = periodMultiplier[rentPeriod]
		if not multiplier then return 0 end
		return day * multiplier
	end

	local rentPeriods = {
		[RENTPERIOD_DAILY] = "daily",
		[RENTPERIOD_WEEKLY] = "weekly",
		[RENTPERIOD_MONTHLY] = "monthly",
		[RENTPERIOD_YEARLY] = "yearly"
	}

	function Game.getNameRentPeriodHouse(rentPeriod) return rentPeriods[rentPeriod] end

	local periodRentNames = {
		["daily"] = RENTPERIOD_DAILY,
		["weekly"] = RENTPERIOD_WEEKLY,
		["monthly"] = RENTPERIOD_MONTHLY,
		["yearly"] = RENTPERIOD_YEARLY
	}

	function Game.getRentPeriodHouse(s) return periodRentNames[s] or RENTPERIOD_NEVER end

end

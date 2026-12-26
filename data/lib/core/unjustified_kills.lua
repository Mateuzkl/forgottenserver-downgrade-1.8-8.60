-- Texts of !frags, !kills and the login message. The counts and the rules are in the engine.
UnjustifiedKills = {}

function UnjustifiedKills.usesPeriods()
	return configManager.getBoolean(configKeys.UNJUSTIFIED_KILLS_BY_PERIOD)
end

function UnjustifiedKills.formatDuration(seconds)
	seconds = math.max(0, math.floor(seconds or 0))
	local days = math.floor(seconds / 86400)
	local hours = math.floor(seconds % 86400 / 3600)
	local minutes = math.floor(seconds % 3600 / 60)
	if days > 0 then
		return string.format("%dd %dh %dm", days, hours, minutes)
	elseif hours > 0 then
		return string.format("%dh %dm", hours, minutes)
	elseif minutes > 0 then
		return string.format("%dm", minutes)
	end
	return string.format("%ds", seconds)
end

local function limitText(key)
	local limit = configManager.getNumber(key)
	return limit > 0 and tostring(limit) or "-"
end

-- One line per period with the kills and the limits of both skulls.
function UnjustifiedKills.getCountLines(player)
	local kills = player:getUnjustifiedKills()
	if not UnjustifiedKills.usesPeriods() then
		return {
			"Recorded unjustified kills (history only):",
			string.format(" Last 24 hours: %d", kills.day),
			string.format(" Last 7 days: %d", kills.week),
			string.format(" Last 30 days: %d", kills.month)
		}
	end

	return {
		"Unjustified kills (red / black skull at):",
		string.format(" Last 24 hours: %d (%s / %s)", kills.day, limitText(configKeys.RED_SKULL_DAY_KILLS),
			limitText(configKeys.BLACK_SKULL_DAY_KILLS)),
		string.format(" Last 7 days: %d (%s / %s)", kills.week, limitText(configKeys.RED_SKULL_WEEK_KILLS),
			limitText(configKeys.BLACK_SKULL_WEEK_KILLS)),
		string.format(" Last 30 days: %d (%s / %s)", kills.month, limitText(configKeys.RED_SKULL_MONTH_KILLS),
			limitText(configKeys.BLACK_SKULL_MONTH_KILLS))
	}
end

-- One line per revenge the player can take, oldest first.
function UnjustifiedKills.getRevengeLines(player)
	local lines = {}
	for _, target in ipairs(player:getRevengeTargets()) do
		lines[#lines + 1] = string.format(" %s: %s left", target.name, UnjustifiedKills.formatDuration(target.timeLeft))
	end
	if #lines > 0 then
		table.insert(lines, 1, "You can take revenge on:")
	end
	return lines
end

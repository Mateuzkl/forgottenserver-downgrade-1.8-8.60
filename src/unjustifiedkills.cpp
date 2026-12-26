// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "unjustifiedkills.h"

#include "configmanager.h"
#include "database.h"
#include "databasetasks.h"
#include "game.h"
#include "logger.h"
#include "scheduler.h"
#include "tools.h"

extern Game g_game;

UnjustifiedKills g_unjustifiedKills;

namespace {

constexpr uint32_t MAX_RETRY_DELAY = 60000;

uint32_t limitFromConfig(ConfigManager::Integer key)
{
	return static_cast<uint32_t>(std::clamp<int64_t>(ConfigManager::getInteger(key), 0, 1000000));
}

// Unique without waiting for the database: the second in the high bits and a counter, which starts at a random number
// because two worlds can share the table.
uint64_t makeKillId(int64_t now)
{
	static uint32_t counter = std::random_device{}();
	return (static_cast<uint64_t>(now) << 31) | (++counter & 0x7FFFFFFF);
}

} // namespace

bool UnjustifiedKills::Rule::isReachedBy(const Counts& kills) const
{
	return (limits.day != 0 && kills.day >= limits.day) || (limits.week != 0 && kills.week >= limits.week) ||
	       (limits.month != 0 && kills.month >= limits.month);
}

bool UnjustifiedKills::usesPeriods() { return ConfigManager::getBoolean(ConfigManager::UNJUSTIFIED_KILLS_BY_PERIOD); }

UnjustifiedKills::Rule UnjustifiedKills::getRedRule()
{
	return {{limitFromConfig(ConfigManager::RED_SKULL_DAY_KILLS), limitFromConfig(ConfigManager::RED_SKULL_WEEK_KILLS),
	         limitFromConfig(ConfigManager::RED_SKULL_MONTH_KILLS)},
	        std::max<int64_t>(1, ConfigManager::getInteger(ConfigManager::RED_SKULL_DURATION))};
}

UnjustifiedKills::Rule UnjustifiedKills::getBlackRule()
{
	return {{limitFromConfig(ConfigManager::BLACK_SKULL_DAY_KILLS),
	         limitFromConfig(ConfigManager::BLACK_SKULL_WEEK_KILLS),
	         limitFromConfig(ConfigManager::BLACK_SKULL_MONTH_KILLS)},
	        std::max<int64_t>(1, ConfigManager::getInteger(ConfigManager::BLACK_SKULL_DURATION))};
}

bool UnjustifiedKills::load()
{
	killTimes.clear();
	revenges.clear();
	killerNames.clear();

	Database& db = Database::getInstance();
	const int64_t current = now();
	const auto result = db.storeQuery(fmt::format(
	    "SELECT `k`.`id`, `k`.`killer_id`, `k`.`victim_id`, `k`.`time`, `k`.`revenge_until`, `k`.`avenged_at`, "
	    "`p`.`name` FROM `player_unjustified_kills` AS `k` JOIN `players` AS `p` ON `p`.`id` = `k`.`killer_id` "
	    "WHERE `k`.`world_id` = {:d} AND (`k`.`time` > {:d} OR `k`.`revenge_until` > {:d}) ORDER BY `k`.`time`, `k`.`id`",
	    g_game.getCurrentWorldId(), current - MONTH, current));
	if (!result) {
		// An empty result and an error both give no result.
		loaded = db.getLastErrno() == 0;
		return loaded;
	}

	do {
		const auto killerGuid = result->getNumber<uint32_t>("killer_id");
		const auto killedAt = result->getNumber<int64_t>("time");
		if (killedAt > current - MONTH) {
			killTimes[killerGuid].push_back(killedAt);
		}

		const auto until = result->getNumber<int64_t>("revenge_until");
		if (until > current && result->getNumber<int64_t>("avenged_at") == 0) {
			killerNames[killerGuid] = result->getString("name");
			revenges[result->getNumber<uint32_t>("victim_id")].push_back(
			    {result->getNumber<uint64_t>("id"), killerGuid, killedAt, until});
		}
	} while (result->next());
	loaded = true;
	return true;
}

void UnjustifiedKills::addKill(uint32_t killerGuid, const std::string& killerName, uint32_t victimGuid)
{
	if (!loaded) {
		return;
	}

	const int64_t current = now();
	auto& times = killTimes[killerGuid];
	while (!times.empty() && times.front() <= current - MONTH) {
		times.pop_front();
	}
	times.push_back(current);

	// The right belongs to the kill: changing the mode or the configured time later does not affect it.
	const uint64_t id = makeKillId(current);
	const int64_t revengeTime = usesPeriods() ? ConfigManager::getInteger(ConfigManager::REVENGE_TIME) : 0;
	const int64_t until = revengeTime > 0 ? current + revengeTime : 0;
	if (until != 0) {
		killerNames[killerGuid] = killerName;
		revenges[victimGuid].push_back({id, killerGuid, current, until});
	}

	// IGNORE makes a retry safe when the first attempt was stored but its answer was lost.
	write(fmt::format("INSERT IGNORE INTO `player_unjustified_kills` (`id`, `world_id`, `killer_id`, `victim_id`, "
	                  "`time`, `revenge_until`) VALUES ({:d}, {:d}, {:d}, {:d}, {:d}, {:d})",
	                  id, g_game.getCurrentWorldId(), killerGuid, victimGuid, current, until));
}

UnjustifiedKills::Counts UnjustifiedKills::getCounts(uint32_t killerGuid)
{
	Counts counts;
	const auto it = killTimes.find(killerGuid);
	if (it == killTimes.end()) {
		return counts;
	}

	const int64_t current = now();
	while (!it->second.empty() && it->second.front() <= current - MONTH) {
		it->second.pop_front();
	}
	if (it->second.empty()) {
		killTimes.erase(it);
		return counts;
	}
	for (const int64_t killedAt : it->second) {
		const int64_t age = current - killedAt;
		counts.day += age < DAY ? 1 : 0;
		counts.week += age < WEEK ? 1 : 0;
		counts.month += age < MONTH ? 1 : 0;
	}
	return counts;
}

bool UnjustifiedKills::canTakeRevenge(uint32_t victimGuid, uint32_t killerGuid) const
{
	const auto it = revenges.find(victimGuid);
	if (it == revenges.end()) {
		return false;
	}

	const int64_t current = now();
	return std::any_of(it->second.begin(), it->second.end(), [=](const Revenge& revenge) {
		return revenge.killerGuid == killerGuid && current < revenge.until;
	});
}

bool UnjustifiedKills::takeRevenge(uint32_t victimGuid, uint32_t killerGuid)
{
	const auto it = revenges.find(victimGuid);
	if (it == revenges.end()) {
		return false;
	}

	const int64_t current = now();
	auto& list = it->second;
	const auto revenge = std::find_if(list.begin(), list.end(), [=](const Revenge& candidate) {
		return candidate.killerGuid == killerGuid && current < candidate.until;
	});
	if (revenge == list.end()) {
		return false;
	}

	write(fmt::format("UPDATE `player_unjustified_kills` SET `avenged_at` = {:d} WHERE `id` = {:d} AND `avenged_at` = 0",
	                  current, revenge->id));
	list.erase(revenge);
	if (list.empty()) {
		revenges.erase(it);
	}
	return true;
}

std::vector<UnjustifiedKills::Revenge> UnjustifiedKills::getRevenges(uint32_t victimGuid) const
{
	std::vector<Revenge> valid;
	if (const auto it = revenges.find(victimGuid); it != revenges.end()) {
		const int64_t current = now();
		std::copy_if(it->second.begin(), it->second.end(), std::back_inserter(valid),
		             [current](const Revenge& revenge) { return current < revenge.until; });
	}
	return valid;
}

std::vector<UnjustifiedKills::Revenge> UnjustifiedKills::removeExpiredRevenges(uint32_t victimGuid)
{
	std::vector<Revenge> expired;
	const auto it = revenges.find(victimGuid);
	if (it == revenges.end()) {
		return expired;
	}

	const int64_t current = now();
	std::erase_if(it->second, [&](const Revenge& revenge) {
		if (current < revenge.until) {
			return false;
		}
		expired.push_back(revenge);
		return true;
	});
	if (it->second.empty()) {
		revenges.erase(it);
	}
	return expired;
}

void UnjustifiedKills::updateKillerName(uint32_t killerGuid, const std::string& name)
{
	if (const auto it = killerNames.find(killerGuid); it != killerNames.end()) {
		it->second = name;
	}
}

const std::string& UnjustifiedKills::getKillerName(uint32_t killerGuid) const
{
	static const std::string unknown = "someone";
	const auto it = killerNames.find(killerGuid);
	return it != killerNames.end() ? it->second : unknown;
}

void UnjustifiedKills::write(std::string query)
{
	writes.push_back(std::move(query));
	writeNext();
}

// One query at a time: a revenge must never reach the database before the kill it belongs to.
void UnjustifiedKills::writeNext()
{
	if (writing || writes.empty()) {
		return;
	}

	writing = true;
	auto done = [this, current = generation](bool success) {
		if (current != generation) {
			return; // already written by flush()
		}
		writing = false;
		if (!success) {
			retryLater();
			return;
		}
		failures = 0;
		writes.pop_front();
		writeNext();
	};

	const bool queued = writer ? writer(writes.front(), done)
	                           : g_databaseTasks.addTask(
	                                 writes.front(), [done](DBResult_ptr, bool success, uint64_t) { done(success); });
	if (!queued) {
		done(false);
	}
}

void UnjustifiedKills::retryLater()
{
	++failures;
	const uint32_t delay = std::min<uint32_t>(MAX_RETRY_DELAY, 1000u << std::min<uint32_t>(failures - 1, 6));
	LOG_ERROR("[UnjustifiedKills] Could not save a kill, trying again in {} ms. Changes waiting: {}", delay,
	          writes.size());
	writing = true; // nothing else is written meanwhile
	g_scheduler.addEvent(createSchedulerTask(delay, ([this, current = generation]() {
		if (current == generation) {
			writing = false;
			writeNext();
		}
	})));
}

void UnjustifiedKills::flush()
{
	++generation;
	writing = false;
	while (!writes.empty()) {
		// The first one may have been executed already, repeating it changes nothing.
		if (!Database::getInstance().executeQuery(writes.front())) {
			LOG_ERROR("[UnjustifiedKills] {} change(s) could not be saved. Run them by hand, in this order:", writes.size());
			for (const std::string& query : writes) {
				LOG_ERROR("[UnjustifiedKills] {};", query);
			}
			return;
		}
		writes.pop_front();
	}
}

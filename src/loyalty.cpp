// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "loyalty.h"

#include "configmanager.h"
#include "database.h"
#include "game.h"
#include "logger.h"
#include "player.h"
#include "scheduler.h"
#include "tasks.h"
#include "vocation.h"

#include <fmt/ranges.h>
#include <utility>

extern Game g_game;

namespace Loyalty {

namespace {

constexpr int64_t SECONDS_PER_DAY = 86400;
constexpr int64_t CHECK_INTERVAL_SECONDS = 10 * 60;
constexpr uint64_t SATURATED = std::numeric_limits<uint64_t>::max();

// Players are loaded on worker threads, so the tiers and the curves are shared.
std::mutex tiersMutex;
std::vector<Title> loyaltyTitles;
std::vector<Bonus> loyaltyBonuses;

std::mutex curvesMutex;
std::map<std::pair<const Vocation*, skills_t>, Curve> curves;

// Last day this process knows to be paid.
std::atomic<int64_t> settledDay{0};

uint64_t saturatedAdd(uint64_t a, uint64_t b) { return a > SATURATED - b ? SATURATED : a + b; }

// floor(value * percent / 100) without overflow for percent <= 100.
uint64_t percentOf(uint64_t value, uint8_t percent) { return value / 100 * percent + value % 100 * percent / 100; }

template <typename Tier>
const Tier* findTier(const std::vector<Tier>& tiers, uint32_t points)
{
	const auto it = std::upper_bound(tiers.begin(), tiers.end(), points,
	                                 [](uint32_t value, const Tier& tier) { return value < tier.points; });
	return it == tiers.begin() ? nullptr : &*std::prev(it);
}

template <typename Tier>
bool isAscending(const std::vector<Tier>& tiers)
{
	uint32_t previous = 0;
	for (const Tier& tier : tiers) {
		if (tier.points <= previous) {
			return false;
		}
		previous = tier.points;
	}
	return !tiers.empty();
}

bool isEnabled() { return getBoolean(ConfigManager::LOYALTY_SYSTEM_ENABLED); }

uint8_t getMaxPercent()
{
	return getBoolean(ConfigManager::LOYALTY_SKILL_BONUS_ENABLED)
	           ? static_cast<uint8_t>(getInteger(ConfigManager::LOYALTY_MAX_BONUS_PERCENT))
	           : 0;
}

std::string worldKey(uint16_t worldId) { return fmt::format("loyalty_world_{:d}", worldId); }

std::optional<int64_t> parseDay(std::string_view text)
{
	int64_t day = 0;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), day);
	if (error != std::errc{} || end != text.data() + text.size() || day <= 0) {
		return std::nullopt;
	}
	return day;
}

// The statements of one settlement. The marker row is locked first, so only one process
// or thread is in here at a time and the reads below see what the previous one committed.
bool settleLocked(const Policy& policy, std::optional<int64_t> now, Settlement& out)
{
	Database& db = Database::getInstance();
	out = {};

	if (policy.enabled &&
	    !db.executeQuery("INSERT INTO `server_config` (`config`, `value`) VALUES ('loyalty_day', '') "
	                     "ON DUPLICATE KEY UPDATE `value` = `value`")) {
		return false;
	}
	const auto marker = db.storeQuery("SELECT `value`, UNIX_TIMESTAMP() AS `now` FROM `server_config` "
	                                  "WHERE `config` = 'loyalty_day' FOR UPDATE");
	if (!marker) {
		// No marker is only normal while the system was never used.
		out.result = Settlement::Result::Disabled;
		return !policy.enabled && db.getLastErrno() == 0;
	}

	// The rows of removed worlds do not count.
	std::string own;
	std::vector<std::pair<std::string, std::string>> others;
	const auto worlds = db.storeQuery(
	    policy.multiWorld
	        ? std::string("SELECT `s`.`config`, `s`.`value` FROM `worlds` AS `w` JOIN `server_config` AS `s` "
	                      "ON `s`.`config` = CONCAT('loyalty_world_', `w`.`id`)")
	        : fmt::format("SELECT `config`, `value` FROM `server_config` WHERE `config` = '{:s}'",
	                      worldKey(policy.worldId)));
	if (worlds) {
		do {
			std::string key{worlds->getString("config")};
			std::string value{worlds->getString("value")};
			if (key == worldKey(policy.worldId)) {
				own = std::move(value);
			} else if (value != "off") {
				others.emplace_back(std::move(key), std::move(value));
			}
		} while (worlds->next());
	} else if (db.getLastErrno() != 0) {
		return false;
	}

	const std::string wanted =
	    policy.enabled ? fmt::format("points={:d};everyone={:d}", policy.pointsPerDay, policy.everyone ? 1 : 0) : "off";
	const auto registerWorld = [&] {
		return own == wanted ||
		       db.executeQuery(fmt::format("INSERT INTO `server_config` (`config`, `value`) VALUES ('{0:s}', '{1:s}') "
		                                   "ON DUPLICATE KEY UPDATE `value` = '{1:s}'",
		                                   worldKey(policy.worldId), wanted));
	};

	const std::string markerText{marker->getString("value")};
	const auto lastDay = parseDay(markerText);
	out.day = lastDay.value_or(0);
	if (!policy.enabled) {
		if (!others.empty()) {
			LOG_WARN("[Loyalty] This world is switched off while another world is on. The payments of the other world "
			         "continue; use the same loyalty settings in every world.");
		}
		out.result = Settlement::Result::Disabled;
		return own.empty() || registerWorld();
	}

	if (!markerText.empty() && !lastDay) {
		LOG_ERROR("[Loyalty] server_config.loyalty_day is not a day number. Nothing was paid.");
		return false;
	}

	for (const auto& [key, value] : others) {
		if (value != wanted) {
			LOG_ERROR(fmt::format("[Loyalty] The settings of this world ({:s}) differ from {:s} ({:s}). Nothing is paid "
			                      "until they match; the pending days are kept.", wanted, key, value));
			out.result = Settlement::Result::Conflict;
			return registerWorld();
		}
	}

	const int64_t today = now.value_or(marker->getNumber<int64_t>("now")) / SECONDS_PER_DAY;
	const bool paused = (own.empty() || own == "off") && others.empty();
	out.result = Settlement::Result::Settled;
	if (!lastDay || paused) {
		out.started = true;
		out.day = lastDay ? std::max(*lastDay, today) : today;
	} else if (today > *lastDay) {
		out.day = today;
		out.days = today - *lastDay;
		// The days D in (last, today] on which the account existed and, unless everyone
		// counts, had Premium at D 00:00:00 UTC. Unknown creation (0) counts as old.
		const std::string lastPremiumDay =
		    policy.everyone
		        ? fmt::format("{:d}", today)
		        : fmt::format("LEAST({:d}, (CAST(`premium_ends_at` AS SIGNED) - 1) DIV {:d})", today, SECONDS_PER_DAY);
		const std::string days =
		    fmt::format("({:s} - GREATEST({:d}, (GREATEST(`creation`, 0) + {:d}) DIV {:d} - 1))", lastPremiumDay, *lastDay,
		                SECONDS_PER_DAY - 1, SECONDS_PER_DAY);
		if (!db.executeQuery(fmt::format(
		        "UPDATE `accounts` SET `loyalty_points` = LEAST(4294967295, `loyalty_points` + {0:d} * {1:s}) "
		        "WHERE {2:s}{1:s} > 0 AND `loyalty_points` < 4294967295",
		        policy.pointsPerDay, days,
		        policy.everyone ? "" : fmt::format("`premium_ends_at` > {:d} AND ", (*lastDay + 1) * SECONDS_PER_DAY)))) {
			return false;
		}
		out.accounts = db.getAffectedRows();
	}

	if (!lastDay || out.day != *lastDay) {
		if (!db.executeQuery(
		        fmt::format("UPDATE `server_config` SET `value` = '{:d}' WHERE `config` = 'loyalty_day'", out.day))) {
			return false;
		}
	}
	return registerWorld();
}

using Balances = std::unordered_map<uint32_t, uint32_t>;

std::optional<Balances> loadBalances(const std::vector<uint32_t>& accounts)
{
	constexpr size_t BATCH = 1000;
	Database& db = Database::getInstance();
	Balances balances;
	for (size_t first = 0; first < accounts.size(); first += BATCH) {
		const auto begin = accounts.begin() + first;
		const auto end = accounts.begin() + std::min(first + BATCH, accounts.size());
		const auto result = db.storeQuery(fmt::format("SELECT `id`, `loyalty_points` FROM `accounts` WHERE `id` IN ({})",
		                                              fmt::join(begin, end, ",")));
		if (!result) {
			if (db.getLastErrno() != 0) {
				return std::nullopt;
			}
			continue;
		}
		do {
			balances.emplace(result->getNumber<uint32_t>("id"), result->getNumber<uint32_t>("loyalty_points"));
		} while (result->next());
	}
	return balances;
}

// Whoever paid the day, each process reads the balances of its own online accounts once per
// day. A player who logs in later starts without a day and is read by the next check, which
// also covers a login that was loading while the day was being paid.
void refreshBalances(int64_t day)
{
	std::vector<uint32_t> accounts;
	for (const auto& player : g_game.getPlayers()) {
		if (player->getLoyaltyDay() != day && !player->isAccountManager()) {
			accounts.push_back(player->getAccount());
		}
	}
	if (accounts.empty()) {
		return;
	}
	std::sort(accounts.begin(), accounts.end());
	accounts.erase(std::unique(accounts.begin(), accounts.end()), accounts.end());

	g_dispatcher.asyncTask([accounts = std::move(accounts)] { return loadBalances(accounts); },
	                       [day](std::optional<Balances> balances) {
		                       if (!balances) {
			                       return; // the next check tries again
		                       }
		                       for (const auto& player : g_game.getPlayers()) {
			                       const auto it = balances->find(player->getAccount());
			                       if (it != balances->end() && player->getLoyaltyDay() < day) {
				                       player->setLoyaltyDay(day);
				                       player->setLoyaltyPoints(it->second);
			                       }
		                       }
	                       });
}

// Dispatcher thread only.
bool retryCheck = true; // the first check also covers a pause that the start could not write
bool checking = false;
bool checkAgain = false;

// One at a time: the pool could finish an older policy after a newer one and undo a pause.
void check()
{
	if (checking) {
		checkAgain = true;
		return;
	}
	checking = true;
	// The policy is read here: a reload changes the settings one by one on this thread.
	g_dispatcher.asyncTask([policy = getPolicy()] { return settle(policy); },
	                       [](const Settlement& settlement) {
		                       checking = false;
		                       retryCheck = settlement.result == Settlement::Result::Failed;
		                       if (std::exchange(checkAgain, false)) {
			                       check();
			                       return;
		                       }
		                       if (settlement.day > 0 && settlement.result != Settlement::Result::Disabled) {
			                       refreshBalances(settlement.day);
		                       }
	                       });
}

void scheduleCheck()
{
	// Also right after midnight, so a Premium sold outside the server has little time to
	// change before the day is paid.
	const int64_t untilMidnight = SECONDS_PER_DAY - time(nullptr) % SECONDS_PER_DAY;
	const int64_t delay = std::min(CHECK_INTERVAL_SECONDS, untilMidnight + 2);
	g_scheduler.addEvent(createSchedulerTask(static_cast<uint32_t>(delay * 1000), [] {
		// A pause that could not be written is tried again too, or its days would be paid later.
		if (isEnabled() || retryCheck) {
			check();
		}
		scheduleCheck();
	}));
}

} // namespace

std::string setTiers(std::vector<Title> titles, std::vector<Bonus> bonuses)
{
	if (!isAscending(titles) || !isAscending(bonuses)) {
		return "points must be above zero and grow from one tier to the next";
	}
	for (const Title& title : titles) {
		if (title.name.empty() || title.name.size() > 32 ||
		    !std::all_of(title.name.begin(), title.name.end(), [](unsigned char c) { return c == ' ' || std::isalpha(c); })) {
			return "a title needs 1 to 32 letters";
		}
	}
	uint8_t previous = 0;
	for (const Bonus& bonus : bonuses) {
		if (bonus.percent <= previous || bonus.percent > 50) {
			return "a bonus must grow from one tier to the next, up to 50 percent";
		}
		previous = bonus.percent;
	}

	std::scoped_lock lock(tiersMutex);
	loyaltyTitles = std::move(titles);
	loyaltyBonuses = std::move(bonuses);
	return {};
}

std::string getTitle(uint32_t points) { return getStatus(points).title; }

uint8_t getBonusPercent(uint32_t points)
{
	const uint8_t maxPercent = isEnabled() ? getMaxPercent() : 0;
	if (maxPercent == 0) {
		return 0;
	}
	std::scoped_lock lock(tiersMutex);
	const Bonus* bonus = findTier(loyaltyBonuses, points);
	return bonus ? std::min(bonus->percent, maxPercent) : 0;
}

Status getStatus(uint32_t points)
{
	Status status;
	if (!isEnabled()) {
		return status;
	}
	status.percent = getBonusPercent(points);
	const uint8_t maxPercent = getMaxPercent();

	std::scoped_lock lock(tiersMutex);
	if (const Title* title = findTier(loyaltyTitles, points)) {
		status.title = title->name;
	}
	const auto isNext = [points](const auto& tier) { return tier.points > points; };
	if (const auto it = std::find_if(loyaltyTitles.begin(), loyaltyTitles.end(), isNext); it != loyaltyTitles.end()) {
		status.nextTitle = *it;
	}
	if (const auto it = std::find_if(loyaltyBonuses.begin(), loyaltyBonuses.end(), isNext);
	    it != loyaltyBonuses.end() && status.percent < maxPercent) {
		status.nextBonus = {it->points, std::min(it->percent, maxPercent)};
	}
	return status;
}

std::string getTitleOfRealm(uint32_t points)
{
	const std::string title = getTitle(points);
	if (title.empty()) {
		return {};
	}
	const bool vowel = std::string_view("AEIOUaeiou").find(title.front()) != std::string_view::npos;
	const auto* world = g_game.getCurrentWorld();
	return fmt::format("{:s} {:s} of {:s}", vowel ? "an" : "a", title,
	                   world ? world->name : std::string{getString(ConfigManager::SERVER_NAME)});
}

// False when there is no valid cost for the level: zero, not above the previous one (the
// server's own rule for "maximum reached") or too large to add up.
bool Curve::extend(uint32_t level)
{
	while (first + totals.size() <= level && !finished) {
		const uint32_t next = first + static_cast<uint32_t>(totals.size());
		const uint64_t nextCost = next <= std::numeric_limits<uint16_t>::max() ? cost(next) : 0;
		const uint64_t total = saturatedAdd(totals.back(), nextCost);
		if (nextCost <= lastCost || total == SATURATED) {
			finished = true;
			break;
		}
		totals.push_back(total);
		lastCost = nextCost;
	}
	return first + totals.size() > level;
}

uint32_t Curve::getExtraLevels(uint32_t level, uint64_t progress, uint8_t percent, Progress* bars)
{
	if (bars) {
		*bars = {};
	}
	if (percent == 0 || percent > 100 || level < first || !extend(level)) {
		return 0;
	}

	const uint64_t total = saturatedAdd(totals[level - first], progress);
	uint64_t available = saturatedAdd(progress, percentOf(total, percent));
	uint32_t reached = level;
	while (extend(reached + 1)) {
		const uint64_t nextCost = totals[reached + 1 - first] - totals[reached - first];
		if (bars && reached == level) {
			bars->trained = static_cast<uint16_t>(std::min(progress, nextCost) * 10000.0 / nextCost);
		}
		if (available < nextCost) {
			if (bars) {
				bars->effective = static_cast<uint16_t>(available * 10000.0 / nextCost);
			}
			break;
		}
		available -= nextCost;
		++reached;
	}
	return reached - level;
}

uint32_t getExtraLevels(const Vocation& vocation, skills_t skill, uint32_t level, uint64_t progress, uint8_t percent,
                        Progress* bars)
{
	if (percent == 0) {
		if (bars) {
			*bars = {};
		}
		return 0;
	}

	std::scoped_lock lock(curvesMutex);
	auto it = curves.find({&vocation, skill});
	if (it == curves.end()) {
		const Vocation* source = &vocation;
		auto curve = skill == SKILL_MAGLEVEL
		                 ? Curve(0, [source](uint32_t next) { return source->getReqMana(next); })
		                 : Curve(MINIMUM_SKILL_LEVEL, [source, skill](uint32_t next) {
			                   return source->getReqSkillTries(skill, static_cast<uint16_t>(next));
		                   });
		it = curves.emplace(std::pair{source, skill}, std::move(curve)).first;
	}
	return it->second.getExtraLevels(level, progress, percent, bars);
}

Policy getPolicy()
{
	Policy policy;
	policy.enabled = isEnabled();
	policy.pointsPerDay = static_cast<uint32_t>(getInteger(ConfigManager::LOYALTY_POINTS_PER_DAY));
	policy.everyone =
	    getBoolean(ConfigManager::FREE_PREMIUM) && getBoolean(ConfigManager::LOYALTY_COUNT_FREE_PREMIUM);
	policy.multiWorld = getBoolean(ConfigManager::MULTI_WORLD_ENABLED);
	policy.worldId =
	    policy.multiWorld ? static_cast<uint16_t>(getInteger(ConfigManager::WORLD_ID)) : static_cast<uint16_t>(1);
	return policy;
}

Settlement settle(const Policy& policy, std::optional<int64_t> now)
{
	const auto start = std::chrono::steady_clock::now();
	Settlement settlement;
	// Inside a transaction of the caller the payment belongs to it and may still be undone.
	const bool nested = Database::getInstance().isInTransaction();
	const auto run = [&] { return settleLocked(policy, now, settlement); };
	const auto runNested = [&] {
		// A failure halfway must not leave points without the day marker for the caller to commit.
		Database& db = Database::getInstance();
		if (!db.executeQuery("SAVEPOINT `loyalty`")) {
			return false;
		}
		if (!run()) {
			db.executeQuery("ROLLBACK TO SAVEPOINT `loyalty`");
			return false;
		}
		return db.executeQuery("RELEASE SAVEPOINT `loyalty`");
	};
	if (!(nested ? runNested() : DBTransaction::executeWithinTransactionRollbackOnFailure(run))) {
		LOG_ERROR("[Loyalty] The pending days could not be paid. Nothing was changed; they are tried again later.");
		return {};
	}
	if (settlement.result == Settlement::Result::Settled && !nested) {
		settledDay = settlement.day;
	}

	const auto elapsed =
	    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
	if (settlement.started) {
		LOG_INFO(fmt::format("[Loyalty] Counting starts at UTC day {:d}; past days are not paid.", settlement.day));
	} else if (settlement.days > 0) {
		LOG_INFO(fmt::format("[Loyalty] Paid {:d} day(s) to {:d} account(s) in {:d} ms.", settlement.days,
		                     settlement.accounts, elapsed));
	}
	return settlement;
}

Settlement settle() { return settle(getPolicy()); }

void beforePremiumChange()
{
	if (!isEnabled() || settledDay >= time(nullptr) / SECONDS_PER_DAY) {
		return;
	}
	const auto result = settle().result;
	if (result == Settlement::Result::Failed || result == Settlement::Result::Conflict) {
		// Refusing would take a paid Premium from the player because of a loyalty day.
		LOG_WARN("[Loyalty] A Premium changed before the pending days were paid; they will use the new validity.");
	}
}

void start() { scheduleCheck(); }

void onConfigReload()
{
	{
		std::scoped_lock lock(curvesMutex);
		curves.clear();
	}
	refreshOnlinePlayers();
	check();
}

void refreshOnlinePlayers()
{
	for (const auto& player : g_game.getPlayers()) {
		player->sendLoyaltyOffer(); // the system may have been switched on after the login
		player->refreshLoyalty();
	}
}

} // namespace Loyalty

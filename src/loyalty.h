// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_LOYALTY_H
#define FS_LOYALTY_H

#include "enums.h"

class Vocation;

// Account loyalty: one balance per account, paid once per UTC day to accounts with Premium
// at 00:00 UTC. Titles and bonus tiers come from data/scripts/lib/loyalty.lua.
// See docs/loyalty.pt-BR.md.
namespace Loyalty {

struct Title
{
	uint32_t points;
	std::string name;
};

struct Bonus
{
	uint32_t points;
	uint8_t percent;
};

struct Status
{
	std::string title;
	uint8_t percent = 0;
	// Zero points: the last tier was reached.
	Title nextTitle{};
	Bonus nextBonus{};
};

// Replaces the tiers. Returns an error and keeps the old ones when the tables are invalid.
std::string setTiers(std::vector<Title> titles, std::vector<Bonus> bonuses);

// Empty title and zero percent while the system is off. Safe from any thread.
std::string getTitle(uint32_t points);
uint8_t getBonusPercent(uint32_t points);
Status getStatus(uint32_t points);
// "a Scout of Forgotten", or empty without a title.
std::string getTitleOfRealm(uint32_t points);

// Hundredths of a percent, each relative to its own level's next cost.
struct Progress
{
	uint16_t trained = 0;
	uint16_t effective = 0;
	bool operator==(const Progress&) const = default;
};

// Accumulated cost of the levels after `first`, computed once and only as far as needed.
class Curve
{
public:
	using Cost = std::function<uint64_t(uint32_t level)>;

	Curve(uint32_t first, Cost cost) : cost{std::move(cost)}, first{first}, lastCost{this->cost(first)} {}

	uint32_t getExtraLevels(uint32_t level, uint64_t progress, uint8_t percent, Progress* bars = nullptr);

private:
	bool extend(uint32_t level);

	Cost cost;
	uint32_t first;
	uint64_t lastCost;
	std::vector<uint64_t> totals{0}; // from the first level to level first + index
	bool finished = false;
};

// Whole levels that `percent` of the accumulated progress adds to the trained level.
// `skill` is a normal skill or SKILL_MAGLEVEL; `progress` are the tries or mana of the next level.
uint32_t getExtraLevels(const Vocation& vocation, skills_t skill, uint32_t level, uint64_t progress, uint8_t percent,
                        Progress* bars = nullptr);

// What a process wants the shared database to do. Every world must use the same policy.
struct Policy
{
	bool enabled = false;
	uint32_t pointsPerDay = 1;
	bool everyone = false; // free Premium counts for all accounts
	uint16_t worldId = 1;
	bool multiWorld = false;
};

struct Settlement
{
	enum class Result : uint8_t
	{
		Failed,      // nothing was changed
		Disabled,
		Conflict,    // another running world has a different policy: nothing was paid
		Settled,
	};

	Result result = Result::Failed;
	int64_t day = 0; // last paid UTC day
	int64_t days = 0;
	uint64_t accounts = 0;
	bool started = false; // first activation or return from a pause: no past day was paid
};

Policy getPolicy();
// Pays the days that are still pending, all or nothing. Blocks on the database: only at
// startup, on a worker thread or right before a change of Premium. `now` is for tests.
Settlement settle(const Policy& policy, std::optional<int64_t> now = std::nullopt);
Settlement settle();

// Pays the pending days with the current validity before it is replaced.
void beforePremiumChange();

// Dispatcher only.
void start();
void onConfigReload();
void refreshOnlinePlayers();

} // namespace Loyalty

#endif // FS_LOYALTY_H

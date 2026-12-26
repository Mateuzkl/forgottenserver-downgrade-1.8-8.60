// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_UNJUSTIFIEDKILLS_H
#define FS_UNJUSTIFIEDKILLS_H

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

// Unjustified kills of the last 30 days in this world, and the revenge each one gives its victim.
//
// The state is read once at startup and lives in memory, on the dispatcher thread: attacks, creature updates and the
// frag panel never query the database, and logging out or a late query result cannot lose or undo an event. Every
// change is also written to `player_unjustified_kills` by the database thread, in order and until it succeeds.
class UnjustifiedKills
{
public:
	static constexpr int64_t DAY = 24 * 60 * 60;
	static constexpr int64_t WEEK = 7 * DAY;
	static constexpr int64_t MONTH = 30 * DAY;

	struct Counts
	{
		uint32_t day = 0;
		uint32_t week = 0;
		uint32_t month = 0;
	};

	// A limit of 0 is disabled.
	struct Rule
	{
		Counts limits;
		int64_t duration = 0;

		bool isReachedBy(const Counts& kills) const;
	};

	struct Revenge
	{
		uint64_t id;
		uint32_t killerGuid;
		int64_t time;
		int64_t until; // first second it is no longer valid
	};

	using Clock = std::function<int64_t()>;
	// Hands a query to the database thread and reports the result back on the dispatcher. Returns false when it
	// could not even be queued.
	using Writer = std::function<bool(const std::string& query, std::function<void(bool success)> done)>;

	// True when red and black skulls follow the kills per day, week and month instead of the frag timer.
	static bool usesPeriods();
	static Rule getRedRule();
	static Rule getBlackRule();

	// Reads the kills of this world. Returns false when they cannot be read, and then nothing is recorded.
	bool load();
	// Writes what is still pending, waiting for the database. For the shutdown.
	void flush();

	void addKill(uint32_t killerGuid, const std::string& killerName, uint32_t victimGuid);
	// Also forgets the kills older than 30 days.
	Counts getCounts(uint32_t killerGuid);

	bool canTakeRevenge(uint32_t victimGuid, uint32_t killerGuid) const;
	// Uses the oldest valid revenge. Returns false when there is none.
	bool takeRevenge(uint32_t victimGuid, uint32_t killerGuid);
	// The valid ones, oldest first.
	std::vector<Revenge> getRevenges(uint32_t victimGuid) const;
	// Forgets the expired ones and returns them.
	std::vector<Revenge> removeExpiredRevenges(uint32_t victimGuid);

	// The kills belong to the GUID, the name is only shown and may change.
	void updateKillerName(uint32_t killerGuid, const std::string& name);
	const std::string& getKillerName(uint32_t killerGuid) const;

	int64_t now() const { return clock(); }
	size_t getPendingWrites() const { return writes.size(); }

private:
	void write(std::string query);
	void writeNext();
	void retryLater();

	std::unordered_map<uint32_t, std::deque<int64_t>> killTimes;    // by killer, oldest first
	std::unordered_map<uint32_t, std::vector<Revenge>> revenges;    // by victim, oldest first
	std::unordered_map<uint32_t, std::string> killerNames;
	std::deque<std::string> writes;
	bool loaded = false;
	bool writing = false;
	uint32_t failures = 0;
	uint64_t generation = 0;

	Clock clock = [] { return static_cast<int64_t>(time(nullptr)); };
	Writer writer;

	friend struct UnjustifiedKillsTestAccess;
};

extern UnjustifiedKills g_unjustifiedKills;

#endif // FS_UNJUSTIFIEDKILLS_H

// The kills table: migration of an existing database, reload after a restart, worlds kept apart, renamed and deleted
// characters, and a database that fails for a while. Needs a disposable database, see tools/test-disposable-mariadb.sh.

#include "../otpch.h"

#include "../databasemanager.h"
#include "../logger.h"
#include "../unjustifiedkills.h"
#include "disposable_database.h"

#include <filesystem>

struct UnjustifiedKillsTestAccess
{
	inline static int64_t now = 1'800'000'000;

	// A server that just started: nothing in memory, writes go straight to the database.
	static UnjustifiedKills start()
	{
		UnjustifiedKills kills;
		kills.clock = [] { return now; };
		kills.writer = [](const std::string& query, const std::function<void(bool)>& done) {
			done(Database::getInstance().executeQuery(query));
			return true;
		};
		return kills;
	}
	static void useWriter(UnjustifiedKills& kills, UnjustifiedKills::Writer writer) { kills.writer = std::move(writer); }
};

namespace {

using Access = UnjustifiedKillsTestAccess;
constexpr int64_t DAY = UnjustifiedKills::DAY;
constexpr uint32_t KILLER = 910001;
constexpr uint32_t VICTIM = 910002;

void sql(const std::string& query) { CHECK(Database::getInstance().executeQuery(query)); }

uint64_t number(const std::string& query)
{
	const auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return row->getNumber<uint64_t>("value");
}

uint64_t rows() { return number("SELECT COUNT(*) AS `value` FROM `player_unjustified_kills`"); }

// Columns and indexes, to compare a migrated table with a new one.
std::string structure()
{
	const auto row = Database::getInstance().storeQuery("SHOW CREATE TABLE `player_unjustified_kills`");
	CHECK(row != nullptr);
	return std::string(row->getString("Create Table"));
}

} // namespace

TEST_CASE(unjustified_kills_database)
{
	connectDisposableDatabase();
	CHECK(initLogger());
	std::filesystem::current_path(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path());
	ConfigManager::setBoolean(ConfigManager::UNJUSTIFIED_KILLS_BY_PERIOD, true);
	ConfigManager::setInteger(ConfigManager::REVENGE_TIME, 7 * DAY);

	// A database of the previous version gets the same table as a clean install, and running it again is harmless.
	const std::string clean = structure();
	sql("DROP TABLE `player_unjustified_kills`");
	for (int run = 0; run < 2; ++run) {
		DatabaseManager::registerDatabaseConfig("db_version", 75);
		DatabaseManager::updateDatabase();
		CHECK(number("SELECT `value` FROM `server_config` WHERE `config` = 'db_version'") == 76);
		CHECK(structure() == clean);
	}

	sql(fmt::format("DELETE FROM `players` WHERE `id` IN ({:d}, {:d})", KILLER, VICTIM));
	sql(fmt::format("INSERT INTO `players` (`id`, `name`, `account_id`, `town_id`) VALUES "
	                "({:d}, 'Kills Killer Test', 1, 1), ({:d}, 'Kills Victim Test', 1, 1)", KILLER, VICTIM));
	const uint64_t world = number("SELECT MIN(`id`) AS `value` FROM `worlds`");

	auto kills = Access::start();
	kills.addKill(KILLER, "Kills Killer Test", VICTIM); // not loaded: nothing is recorded
	CHECK(rows() == 0);
	CHECK(kills.load());
	kills.addKill(KILLER, "Kills Killer Test", VICTIM);
	Access::now += DAY;
	kills.addKill(KILLER, "Kills Killer Test", VICTIM);
	CHECK(kills.takeRevenge(VICTIM, KILLER));
	CHECK(rows() == 2 && kills.getPendingWrites() == 0);

	// Restart, with the character renamed in between.
	sql(fmt::format("UPDATE `players` SET `name` = 'Kills Renamed Test' WHERE `id` = {:d}", KILLER));
	kills = Access::start();
	CHECK(kills.load());
	CHECK(kills.getCounts(KILLER).day == 1 && kills.getCounts(KILLER).week == 2);
	CHECK(kills.getRevenges(VICTIM).size() == 1);
	CHECK(kills.getRevenges(VICTIM)[0].time == Access::now);
	CHECK(kills.getKillerName(KILLER) == "Kills Renamed Test");

	// Restart after everything expired.
	const int64_t before = Access::now;
	Access::now += 7 * DAY;
	kills = Access::start();
	CHECK(kills.load());
	CHECK(kills.getRevenges(VICTIM).empty() && kills.getCounts(KILLER).week == 0 && kills.getCounts(KILLER).month == 2);
	Access::now += 23 * DAY;
	kills = Access::start();
	CHECK(kills.load());
	CHECK(kills.getCounts(KILLER).month == 0);
	Access::now = before;

	// Kills of another world are not seen here.
	CHECK(number(fmt::format("SELECT COUNT(*) AS `value` FROM `player_unjustified_kills` WHERE `world_id` = {:d}",
	                         world)) == 2);
	sql("SET FOREIGN_KEY_CHECKS = 0");
	sql("UPDATE `player_unjustified_kills` SET `world_id` = 60000");
	kills = Access::start();
	CHECK(kills.load());
	CHECK(kills.getCounts(KILLER).month == 0 && kills.getRevenges(VICTIM).empty());
	sql(fmt::format("UPDATE `player_unjustified_kills` SET `world_id` = {:d}", world));
	sql("SET FOREIGN_KEY_CHECKS = 1");

	// The database fails while a player is killed and avenged; the shutdown stores both, once.
	kills = Access::start();
	CHECK(kills.load());
	Access::useWriter(kills, [](const std::string&, const std::function<void(bool)>&) { return true; }); // no answer
	Access::now += 60;
	kills.addKill(VICTIM, "Kills Victim Test", KILLER);
	CHECK(kills.takeRevenge(KILLER, VICTIM));
	CHECK(rows() == 2 && kills.getPendingWrites() == 2);
	kills.flush();
	kills.flush();
	CHECK(rows() == 3 && kills.getPendingWrites() == 0);
	CHECK(number(fmt::format("SELECT COUNT(*) AS `value` FROM `player_unjustified_kills` WHERE `killer_id` = {:d} "
	                         "AND `avenged_at` = {:d}", VICTIM, Access::now)) == 1);

	// A deleted character takes its kills along, and one that kills after that blocks nothing.
	sql(fmt::format("DELETE FROM `players` WHERE `id` = {:d}", KILLER));
	CHECK(rows() == 0);
	kills = Access::start();
	CHECK(kills.load());
	kills.addKill(KILLER, "Kills Renamed Test", VICTIM);
	CHECK(rows() == 0 && kills.getPendingWrites() == 0);

	// Without the table the load reports it, and nothing is recorded.
	sql("RENAME TABLE `player_unjustified_kills` TO `player_unjustified_kills_away`");
	kills = Access::start();
	CHECK(!kills.load());
	kills.addKill(KILLER, "Kills Renamed Test", VICTIM);
	CHECK(kills.getCounts(KILLER).day == 0);
	sql("RENAME TABLE `player_unjustified_kills_away` TO `player_unjustified_kills`");
	sql(fmt::format("DELETE FROM `players` WHERE `id` = {:d}", VICTIM));
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "SKIPPED: set TFS_TEST_DB_NAME to a disposable database\n";
		return 77;
	}
	return tfs::tests::run();
}

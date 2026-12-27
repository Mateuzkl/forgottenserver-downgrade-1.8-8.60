// Daily loyalty points, several worlds at once, and the migration sequence with its end marker.
// Needs a disposable database, see tools/test-disposable-mariadb.sh. The clock is a parameter.

#include "../otpch.h"

#include "../databasemanager.h"
#include "../iologindata.h"
#include "../logger.h"
#include "../loyalty.h"
#include "disposable_database.h"

#include <filesystem>
#include <fstream>
#include <thread>

namespace {

using Loyalty::Policy;
using Loyalty::Settlement;
using Result = Loyalty::Settlement::Result;

constexpr int64_t DAY = 86400;
constexpr int64_t D = 20'000; // the UTC day on which the tests start
const std::filesystem::path ROOT = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();

void sql(const std::string& query) { CHECK(Database::getInstance().executeQuery(query)); }

int64_t number(const std::string& query)
{
	const auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return row->getNumber<int64_t>("value");
}

int64_t marker() { return number("SELECT `value` FROM `server_config` WHERE `config` = 'loyalty_day'"); }
int64_t version() { return number("SELECT `value` FROM `server_config` WHERE `config` = 'db_version'"); }

void prepare()
{
	static const bool connected = [] {
		connectDisposableDatabase();
		CHECK(initLogger());
		std::filesystem::current_path(ROOT);
		CHECK(DatabaseManager::updateDatabase());
		return true;
	}();
	CHECK(connected);
	std::filesystem::current_path(ROOT);
	sql("DELETE FROM `server_config` WHERE `config` LIKE 'loyalty%'");
	sql("DELETE FROM `accounts` WHERE `id` >= 900000");
	sql("UPDATE `accounts` SET `loyalty_points` = 0, `premium_ends_at` = 0");
}

void account(uint32_t id, int64_t premiumEnd, int64_t creation = 1000)
{
	sql(fmt::format("INSERT INTO `accounts` (`id`, `name`, `password`, `premium_ends_at`, `creation`) "
	                "VALUES ({0:d}, 'loyalty {0:d}', '', {1:d}, {2:d})", id, premiumEnd, creation));
}

int64_t points(uint32_t id) { return number(fmt::format("SELECT `loyalty_points` AS `value` FROM `accounts` WHERE `id` = {:d}", id)); }

Policy on(uint32_t perDay = 1, bool everyone = false, uint16_t world = 1, bool multi = false)
{
	return {.enabled = true, .pointsPerDay = perDay, .everyone = everyone, .worldId = world, .multiWorld = multi};
}
Policy off(uint16_t world = 1, bool multi = false) { return {.enabled = false, .worldId = world, .multiWorld = multi}; }

// A private data/migrations folder.
struct Migrations
{
	Migrations()
	{
		folder = std::filesystem::temp_directory_path() / fmt::format("tfs-loyalty-migrations-{:d}", ::getpid());
		std::filesystem::remove_all(folder);
		std::filesystem::create_directories(folder / "data/migrations");
		std::filesystem::current_path(folder);
	}
	~Migrations()
	{
		std::filesystem::current_path(ROOT);
		std::filesystem::remove_all(folder);
		DatabaseManager::registerDatabaseConfig("db_version", 79);
	}
	void write(int number, const std::string& text) const
	{
		std::ofstream(folder / fmt::format("data/migrations/{:d}.lua", number), std::ios::binary) << text;
	}
	void copy(int number, int from) const
	{
		std::filesystem::copy_file(ROOT / fmt::format("data/migrations/{:d}.lua", from),
		                           folder / fmt::format("data/migrations/{:d}.lua", number));
	}
	void remove(int number) const { std::filesystem::remove(folder / fmt::format("data/migrations/{:d}.lua", number)); }

	std::filesystem::path folder;
};

const std::string MARKER = "function onUpdateDatabase()\n    return false\nend\n";

// Item columns of the tables that already have 32 bits, and those that do not.
int64_t itemColumns(bool wide)
{
	return number(fmt::format("SELECT COUNT(*) AS `value` FROM information_schema.columns WHERE table_schema=DATABASE() "
	                          "AND (column_name='itemtype' OR (table_name='player_weapon_proficiency' AND column_name='item_id')) "
	                          "AND column_type {} 'int%unsigned'", wide ? "LIKE" : "NOT LIKE"));
}

int64_t hasColumn()
{
	return number("SELECT COUNT(*) AS `value` FROM information_schema.columns WHERE table_schema=DATABASE() "
	              "AND table_name='accounts' AND column_name='loyalty_points' AND column_type LIKE 'int%unsigned' "
	              "AND is_nullable='NO' AND column_default='0'");
}

} // namespace

TEST_CASE(migration_sequence)
{
	prepare();
	CHECK(version() == 79 && hasColumn() == 1);

	// The requested case with the real files: 76 -> 77 -> 78 -> 79, and 79 stays on the next start.
	DatabaseManager::registerDatabaseConfig("db_version", 76);
	sql("ALTER TABLE `accounts` DROP COLUMN `loyalty_points`, DROP INDEX `idx_accounts_email`");
	CHECK(DatabaseManager::updateDatabase());
	CHECK(version() == 79 && hasColumn() == 1);
	sql("UPDATE `accounts` SET `loyalty_points` = 7 WHERE `id` = 1");
	CHECK(DatabaseManager::updateDatabase());
	CHECK(version() == 79 && points(1) == 7);

	// Again after the column was added but the version was not saved.
	DatabaseManager::registerDatabaseConfig("db_version", 77);
	CHECK(DatabaseManager::updateDatabase());
	CHECK(version() == 79 && points(1) == 7);

	// A column of another type is an error, not something to change silently.
	DatabaseManager::registerDatabaseConfig("db_version", 77);
	sql("ALTER TABLE `accounts` MODIFY COLUMN `loyalty_points` BIGINT NOT NULL DEFAULT 0");
	CHECK(!DatabaseManager::updateDatabase());
	CHECK(version() == 77);
	sql("ALTER TABLE `accounts` MODIFY COLUMN `loyalty_points` INT UNSIGNED NOT NULL DEFAULT 0");
	CHECK(DatabaseManager::updateDatabase());
	CHECK(version() == 79);
}

TEST_CASE(item_columns_grow_without_touching_the_values)
{
	prepare();
	CHECK(itemColumns(true) == 11 && itemColumns(false) == 0);
	sql("DELETE FROM `market_statistics`");
	sql("ALTER TABLE `market_statistics` MODIFY `itemtype` SMALLINT UNSIGNED NOT NULL");
	sql("ALTER TABLE `player_items` MODIFY `itemtype` SMALLINT UNSIGNED NOT NULL");
	sql("INSERT INTO `market_statistics` (`itemtype`, `world_id`, `sale`, `day`) VALUES (54751, 1, 0, 1)");
	CHECK(itemColumns(false) == 2);
	DatabaseManager::registerDatabaseConfig("db_version", 78);
	CHECK(DatabaseManager::updateDatabase());
	CHECK(version() == 79 && itemColumns(true) == 11);
	CHECK(number("SELECT `itemtype` AS `value` FROM `market_statistics`") == 54751);
	sql("UPDATE `market_statistics` SET `itemtype` = 70001");
	CHECK(number("SELECT `itemtype` AS `value` FROM `market_statistics`") == 70001);
	sql("DELETE FROM `market_statistics`");
}

TEST_CASE(migration_other_sequences_and_failures)
{
	prepare();
	Migrations files;

	// 75 was the last real one: loyalty is 76 and the marker 77.
	files.write(75, "function onUpdateDatabase() return db.query('CREATE TABLE IF NOT EXISTS `loyalty_test` (`n` int)') end");
	files.copy(76, 77);
	files.write(77, MARKER);
	sql("ALTER TABLE `accounts` DROP COLUMN `loyalty_points`");
	DatabaseManager::registerDatabaseConfig("db_version", 75);
	CHECK(DatabaseManager::updateDatabase() && version() == 77 && hasColumn() == 1);
	CHECK(DatabaseManager::updateDatabase() && version() == 77);
	sql("DROP TABLE `loyalty_test`");

	// Without a marker the end is still the missing file.
	files.remove(77);
	CHECK(DatabaseManager::updateDatabase() && version() == 77);

	// The marker with other line ends and spacing, and what is not the marker.
	files.write(77, "function onUpdateDatabase()\r\n\treturn false\r\nend\r\n\r\n");
	CHECK(DatabaseManager::updateDatabase() && version() == 77);
	for (const char* text : {
	         "function onUpdateDatabase()\n    db.query('UPDATE `missing_table` SET `a` = 1')\n    return false\nend\n",
	         "function onUpdateDatabase()\n    return db.query('UPDATE `missing_table` SET `a` = 1')\nend\n",
	         "-- return false\nfunction onUpdateDatabase()\n    return nil\nend\n",
	         "function onUpdateDatabase()\n    return false\n",
	         "function onUpdateDatabase()\n    return false\nend\nprint('more')\n",
	         "function onUpdateDatabase()\n    error('stop')\nend\n",
	         "",
	     }) {
		CHECK(!DatabaseManager::isEndMarker(text));
		files.write(77, text);
		CHECK(!DatabaseManager::updateDatabase());
		CHECK(version() == 77);
	}

	// A marker in front of a real migration.
	files.write(77, MARKER);
	files.write(79, "function onUpdateDatabase() return true end");
	CHECK(!DatabaseManager::updateDatabase() && version() == 77);
	files.remove(79);
	CHECK(DatabaseManager::updateDatabase() && version() == 77);
	std::filesystem::create_directory(files.folder / "data/migrations/78.lua.d");
	CHECK(DatabaseManager::updateDatabase());
}

TEST_CASE(first_start_restarts_and_eligibility)
{
	prepare();
	const int64_t cut = (D + 1) * DAY;
	account(900001, 2'000'000'000);       // Premium for years
	account(900002, 0);                   // free
	account(900003, cut - 1);             // ends before the cut
	account(900004, cut);                 // ends exactly on the cut
	account(900005, cut + 1);             // ends after it
	account(900006, 2'000'000'000, cut);     // created on the cut: exists
	account(900007, 2'000'000'000, cut + 1); // created after it
	account(900008, 2'000'000'000, 0);       // creation unknown

	auto done = Loyalty::settle(on(), D * DAY + 100);
	CHECK(done.result == Result::Settled && done.started && done.days == 0 && marker() == D);
	CHECK(number("SELECT SUM(`loyalty_points`) AS `value` FROM `accounts`") == 0);

	done = Loyalty::settle(on(), cut - 1);
	CHECK(done.days == 0 && points(900001) == 0);
	done = Loyalty::settle(on(), cut);
	CHECK(done.days == 1 && done.accounts == 4 && marker() == D + 1);
	for (int restart = 0; restart < 3; ++restart) {
		CHECK(Loyalty::settle(on(), cut + restart).days == 0);
	}
	CHECK(points(900001) == 1 && points(900002) == 0 && points(900003) == 0 && points(900004) == 0);
	CHECK(points(900005) == 1 && points(900006) == 1 && points(900007) == 0 && points(900008) == 1);

	// Three days without the server: each day is judged on its own.
	sql(fmt::format("UPDATE `accounts` SET `premium_ends_at` = {:d} WHERE `id` = 900005", (D + 3) * DAY + 1));
	sql(fmt::format("UPDATE `accounts` SET `creation` = {:d} WHERE `id` = 900007", (D + 4) * DAY - 5));
	done = Loyalty::settle(on(), (D + 4) * DAY + 5);
	CHECK(done.days == 3 && marker() == D + 4);
	CHECK(points(900001) == 4 && points(900005) == 3 && points(900007) == 1);

	// A clock that went back pays nothing and keeps the marker. Another rate counts from now on.
	CHECK(Loyalty::settle(on(), (D + 2) * DAY).days == 0 && marker() == D + 4);
	CHECK(Loyalty::settle(on(10), (D + 5) * DAY).days == 1 && points(900001) == 14);

	// Free Premium counts for every account.
	CHECK(Loyalty::settle(on(10, true), (D + 6) * DAY).days == 1);
	CHECK(points(900001) == 24 && points(900002) == 10 && points(900003) == 10);

	// The balance stops at its limit.
	sql("UPDATE `accounts` SET `loyalty_points` = 4294967290 WHERE `id` = 900001");
	Loyalty::settle(on(10), (D + 8) * DAY);
	CHECK(points(900001) == 4294967295);
	Loyalty::settle(on(10), (D + 9) * DAY);
	CHECK(points(900001) == 4294967295);
}

TEST_CASE(premium_change_pays_the_old_validity_first)
{
	prepare();
	const int64_t today = time(nullptr) / DAY;
	ConfigManager::setBoolean(ConfigManager::LOYALTY_SYSTEM_ENABLED, true);
	ConfigManager::setInteger(ConfigManager::LOYALTY_POINTS_PER_DAY, 1);
	account(900001, 0);                    // buys today: earlier days do not count
	account(900002, (today + 5) * DAY);    // gives up its Premium today: earlier days count
	account(900003, (today - 2) * DAY + 1); // expired, renews after a gap
	CHECK(Loyalty::settle(on(), (today - 3) * DAY).started);

	CHECK(IOLoginData::updatePremiumTime(900001, (today + 30) * DAY));
	CHECK(IOLoginData::updatePremiumTime(900002, 0));
	CHECK(IOLoginData::updatePremiumTime(900003, (today + 30) * DAY));
	CHECK(marker() == today && points(900001) == 0 && points(900002) == 3 && points(900003) == 1);
	ConfigManager::setBoolean(ConfigManager::LOYALTY_SYSTEM_ENABLED, false);
}

TEST_CASE(pause_is_not_paid_and_downtime_is)
{
	prepare();
	account(900001, 2'000'000'000);
	// Never used: switched off writes nothing.
	CHECK(Loyalty::settle(off(), D * DAY).result == Result::Disabled);
	CHECK(number("SELECT COUNT(*) AS `value` FROM `server_config` WHERE `config` LIKE 'loyalty%'") == 0);

	Loyalty::settle(on(), D * DAY);
	Loyalty::settle(on(), (D + 1) * DAY);
	CHECK(points(900001) == 1);
	CHECK(Loyalty::settle(off(), (D + 1) * DAY).result == Result::Disabled);
	CHECK(marker() == D + 1 && points(900001) == 1);
	const auto back = Loyalty::settle(on(), (D + 9) * DAY);
	CHECK(back.started && back.days == 0 && marker() == D + 9 && points(900001) == 1);
	CHECK(Loyalty::settle(on(), (D + 11) * DAY).days == 2 && points(900001) == 3);

	sql("UPDATE `server_config` SET `value` = 'broken' WHERE `config` = 'loyalty_day'");
	CHECK(Loyalty::settle(on(), (D + 12) * DAY).result == Result::Failed && points(900001) == 3);
}

TEST_CASE(several_worlds)
{
	prepare();
	sql("INSERT IGNORE INTO `worlds` (`id`, `name`) VALUES (2, 'Loyalty Second'), (3, 'Loyalty Third')");
	account(900001, 2'000'000'000);
	const auto together = [](int64_t now, uint32_t perDay) {
		std::vector<Settlement> results(8);
		std::vector<std::thread> threads;
		for (size_t i = 0; i < results.size(); ++i) {
			threads.emplace_back([&results, i, now, perDay] {
				results[i] = Loyalty::settle(on(perDay, false, static_cast<uint16_t>(1 + i % 2), true), now);
			});
		}
		for (auto& thread : threads) {
			thread.join();
		}
		return results;
	};

	// First activation and payment at the same moment: one of them does it, all see the day.
	for (const auto& result : together(D * DAY, 1)) {
		CHECK(result.result == Result::Settled && result.day == D);
	}
	for (int64_t day = D + 1; day <= D + 5; ++day) {
		int paid = 0;
		for (const auto& result : together(day * DAY, 1)) {
			CHECK(result.result == Result::Settled && result.day == day);
			paid += result.days > 0;
		}
		CHECK(paid == 1 && points(900001) == day - D);
	}

	// Different settings: neither world pays and the pending day survives until they agree.
	CHECK(Loyalty::settle(on(10, false, 1, true), (D + 6) * DAY).result == Result::Conflict);
	CHECK(Loyalty::settle(on(1, false, 2, true), (D + 6) * DAY).result == Result::Conflict);
	CHECK(marker() == D + 5 && points(900001) == 5);
	CHECK(Loyalty::settle(on(10, false, 2, true), (D + 6) * DAY).days == 1 && points(900001) == 15);

	// One world off: the other goes on. It comes back without touching the marker.
	CHECK(Loyalty::settle(off(2, true), (D + 6) * DAY).result == Result::Disabled);
	CHECK(Loyalty::settle(on(10, false, 1, true), (D + 7) * DAY).days == 1);
	CHECK(!Loyalty::settle(on(10, false, 2, true), (D + 7) * DAY).started && points(900001) == 25);
	// A third world joins.
	CHECK(!Loyalty::settle(on(10, false, 3, true), (D + 7) * DAY).started);
	sql("DELETE FROM `server_config` WHERE `config` LIKE 'loyalty%'");
	sql("DELETE FROM `worlds` WHERE `id` IN (2, 3) AND `name` LIKE 'Loyalty %'");
}

TEST_CASE(payment_and_marker_together_or_not_at_all)
{
	prepare();
	account(900001, 2'000'000'000);
	Loyalty::settle(on(), D * DAY);
	sql("CREATE TRIGGER `loyalty_test_fail` BEFORE UPDATE ON `server_config` FOR EACH ROW "
	    "BEGIN IF NEW.`config` = 'loyalty_day' AND NEW.`value` <> OLD.`value` THEN "
	    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'test'; END IF; END");
	const auto failed = Loyalty::settle(on(), (D + 1) * DAY);
	const int64_t after = points(900001);
	// The same inside a transaction that goes on and is committed by its owner.
	CHECK(DBTransaction::executeWithinTransactionRollbackOnFailure([] {
		CHECK(Loyalty::settle(on(), (D + 1) * DAY).result == Result::Failed);
		return Database::getInstance().executeQuery("UPDATE `accounts` SET `creation` = 1234 WHERE `id` = 900001");
	}));
	CHECK(marker() == D && points(900001) == 0);
	CHECK(number("SELECT `creation` AS `value` FROM `accounts` WHERE `id` = 900001") == 1234);
	sql("DROP TRIGGER `loyalty_test_fail`");
	CHECK(DBTransaction::executeWithinTransactionRollbackOnFailure([] {
		return Loyalty::settle(on(), D * DAY).result == Result::Settled;
	}));
	CHECK(failed.result == Result::Failed && after == 0 && marker() == D);
	CHECK(Loyalty::settle(on(), (D + 1) * DAY).days == 1 && points(900001) == 1);
}

// Printed, not asserted: the numbers of docs/loyalty.pt-BR.md.
TEST_CASE(cost_of_a_day)
{
	prepare();
	constexpr uint32_t ACCOUNTS = 50'000;
	std::string rows;
	for (uint32_t i = 0; i < ACCOUNTS; ++i) {
		rows += fmt::format("{}({}, 'load {}', '', {}, 1000)", i % 5000 == 0 ? "" : ",", 1'000'000 + i, i, i % 2 ? 2'000'000'000 : 0);
		if (i % 5000 == 4999) {
			sql("INSERT INTO `accounts` (`id`, `name`, `password`, `premium_ends_at`, `creation`) VALUES " + rows);
			rows.clear();
		}
	}
	Loyalty::settle(on(), D * DAY);
	for (const auto& [name, policy, day] : {std::tuple{"25000 of 50000 accounts, 1 day", on(), D + 1},
	                                        std::tuple{"50000 of 50000 accounts, 30 days", on(1, true), D + 31},
	                                        std::tuple{"nothing pending", on(1, true), D + 31}}) {
		const auto start = std::chrono::steady_clock::now();
		const auto done = Loyalty::settle(policy, day * DAY);
		const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		CHECK(done.result == Result::Settled);
		std::cout << "[cost] " << name << ": " << done.accounts << " changed in " << ms << " ms\n";
	}
	prepare();
	sql("DELETE FROM `accounts` WHERE `id` >= 1000000");
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "SKIPPED: set TFS_TEST_DB_NAME to a disposable database\n";
		return 77;
	}
	return tfs::tests::run();
}

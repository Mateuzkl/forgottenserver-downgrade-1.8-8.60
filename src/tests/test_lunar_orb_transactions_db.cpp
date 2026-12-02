#include "../otpch.h"

#include "../account_coins.h"
#include "../configmanager.h"
#include "../database.h"
#include "../databasetasks.h"
#include "../enums.h"
#include "../game.h"
#include "../iologindata.h"
#include "../item.h"
#include "../logger.h"
#include "../player.h"
#include "../save_manager.h"
#include "../scriptmanager.h"
#include "../store/store_repository.h"
#include "../thread_pool.h"
#include "../vocation.h"
#include "disposable_database.h"
#include "test_support.h"

#include <filesystem>

extern Game g_game;
extern Vocations g_vocations;

namespace {

constexpr uint32_t TEST_ACCOUNT_ID = 910001;
constexpr uint32_t TEST_PLAYER_GUID = 910001;
constexpr uint16_t TEST_WEAPON_ID = 2400; // Magic Sword (valid 8.60 weapon)

void sql(std::string_view query)
{
	CHECK(Database::getInstance().executeQuery(query));
}

int64_t queryInt(std::string_view query)
{
	auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return row->getNumber<int64_t>("value");
}

std::string queryStr(std::string_view query)
{
	auto row = Database::getInstance().storeQuery(query);
	CHECK(row != nullptr);
	return std::string(row->getString("value"));
}

} // namespace

TEST_CASE(lunar_orb_store_purchase_and_proficiency_consume_db_regressions)
{
	connectDisposableDatabase();
	CHECK(initLogger());
	g_threadPool.shutdown();

	const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
	std::filesystem::current_path(root);

	ConfigManager::setBoolean(ConfigManager::WEAPON_PROFICIENCY_SYSTEM_ENABLED, true);
	ConfigManager::setBoolean(ConfigManager::FORGE_SYSTEM_ENABLED, true);

	CHECK(ScriptingManager::getInstance().loadPreItems());
	CHECK(Item::items.loadFromOtb("data/items/items.otb"));
	CHECK(Item::items.loadFromXml());
	CHECK(g_game.groups.load());
	CHECK(g_vocations.loadFromXml());
	CHECK(g_game.map.towns.addTown(1, std::make_shared<Town>(1)));

	sql("DROP TRIGGER IF EXISTS orb_test_fail_history");
	sql("DROP TRIGGER IF EXISTS orb_test_fail_storage");
	sql("DROP TRIGGER IF EXISTS orb_test_fail_proficiency");
	sql(fmt::format("DELETE FROM `players` WHERE `id` = {:d}", TEST_PLAYER_GUID));
	sql(fmt::format("DELETE FROM `accounts` WHERE `id` = {:d}", TEST_ACCOUNT_ID));
	sql(fmt::format(
	    "INSERT INTO `accounts` (`id`, `name`, `password`, `email`, `tibia_coins`) "
	    "VALUES ({:d}, 'lunar_orb_test_acc', 'hash', 'lunar@test.local', 350)",
	    TEST_ACCOUNT_ID));
	sql(fmt::format(
	    "INSERT INTO `players` (`id`, `name`, `account_id`, `town_id`, `balance`) "
	    "VALUES ({:d}, 'Lunar Orb Tester', {:d}, 1, 0)",
	    TEST_PLAYER_GUID, TEST_ACCOUNT_ID));

	// 1. Atomic purchase commits coin debit, orb credit, and shop_history together.
	auto& repo = StoreRepository::getInstance();
	for (int64_t expectedOrbs = 1; expectedOrbs <= 3; ++expectedOrbs) {
		const auto res = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(res.status == StoreRepository::LunarOrbPurchaseStatus::Committed);
		CHECK(res.newBalance == expectedOrbs);
	}
	CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 50);
	CHECK(queryInt(fmt::format(
	          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
	          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 3);
	CHECK(queryInt(fmt::format(
	          "SELECT COUNT(*) AS `value` FROM `shop_history` WHERE `account` = {:d} AND `player` = {:d}",
	          TEST_ACCOUNT_ID, TEST_PLAYER_GUID)) == 3);

	// 2. Insufficient coins leaves coins, orbs, and history untouched.
	{
		const auto res = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(res.status == StoreRepository::LunarOrbPurchaseStatus::InsufficientCoins);
		CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 50);
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 3);
		CHECK(queryInt(fmt::format(
		          "SELECT COUNT(*) AS `value` FROM `shop_history` WHERE `account` = {:d}",
		          TEST_ACCOUNT_ID)) == 3);
	}

	// Top up coins for failure injection & cap checks.
	CHECK(AccountCoins::credit(TEST_ACCOUNT_ID, 500));
	CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 550);

	// 3. Injected failure on shop_history MUST roll back BOTH coin debit and orb credit.
	sql("CREATE TRIGGER orb_test_fail_history BEFORE INSERT ON `shop_history` FOR EACH ROW "
	    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='injected history failure'");
	{
		const auto res = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(res.status == StoreRepository::LunarOrbPurchaseStatus::DatabaseError);
		CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 550);
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 3);
	}
	sql("DROP TRIGGER orb_test_fail_history");

	// 4. Injected failure on player_storage MUST roll back coin debit.
	sql("CREATE TRIGGER orb_test_fail_storage BEFORE UPDATE ON `player_storage` FOR EACH ROW "
	    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='injected storage failure'");
	{
		const auto res = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(res.status == StoreRepository::LunarOrbPurchaseStatus::DatabaseError);
		CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 550);
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 3);
	}
	sql("DROP TRIGGER orb_test_fail_storage");

	// 5. Balance at max cap MUST fail with BalanceFull and roll back coin debit.
	sql(fmt::format(
	    "UPDATE `player_storage` SET `value` = {:d} WHERE `player_id` = {:d} AND `key` = {:d}",
	    MAX_LUNAR_ASCENSION_ORBS, TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS));
	{
		const auto res = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(res.status == StoreRepository::LunarOrbPurchaseStatus::BalanceFull);
		CHECK(res.newBalance == MAX_LUNAR_ASCENSION_ORBS);
		CHECK(AccountCoins::get(TEST_ACCOUNT_ID) == 550);
	}
	sql(fmt::format(
	    "UPDATE `player_storage` SET `value` = 2 WHERE `player_id` = {:d} AND `key` = {:d}",
	    TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS));

	// 6. Crash/restart reload without savePlayer still loads the committed Orb balance,
	//    and a later player save snapshot MUST NOT overwrite STORAGE_LUNAR_ASCENSION_ORBS.
	{
		Player reloaded(nullptr);
		CHECK(IOLoginData::loadPlayerById(&reloaded, TEST_PLAYER_GUID));
		CHECK(reloaded.getStorageValue(STORAGE_LUNAR_ASCENSION_ORBS).value_or(0) == 2);

		// Simulate stale dirty mutation in RAM (or removal) and flush a full player save snapshot.
		reloaded.setStorageValue(STORAGE_LUNAR_ASCENSION_ORBS, 999);
		auto snap = IOLoginData::buildPlayerSave(&reloaded);
		CHECK(snap.has_value());
		CHECK(IOLoginData::flushPlayerSave(*snap));
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 2);

		reloaded.setStorageValue(STORAGE_LUNAR_ASCENSION_ORBS, std::nullopt);
		auto snapDelete = IOLoginData::buildPlayerSave(&reloaded);
		CHECK(snapDelete.has_value());
		CHECK(IOLoginData::flushPlayerSave(*snapDelete));
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 2);
	}

	// 7. Atomic Orb consumption + Weapon Proficiency rank-10 commit.
	{
		const auto consume1 = IOLoginData::consumeLunarAscensionOrbForProficiency(
		    TEST_PLAYER_GUID, TEST_WEAPON_ID, 250000, "0:0,1:1,2:0", "0:0:281:10");
		CHECK(consume1.status == IOLoginData::LunarOrbConsumeStatus::Committed);
		CHECK(consume1.balance == 1);
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 1);
		CHECK(queryStr(fmt::format(
		          "SELECT `modifiers` AS `value` FROM `player_weapon_proficiency` "
		          "WHERE `player_id` = {:d} AND `item_id` = {:d}",
		          TEST_PLAYER_GUID, TEST_WEAPON_ID)) == "0:0:281:10");
	}

	// 8. Injected failure on player_weapon_proficiency MUST roll back the Orb debit!
	sql("CREATE TRIGGER orb_test_fail_proficiency BEFORE UPDATE ON `player_weapon_proficiency` FOR EACH ROW "
	    "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='injected proficiency failure'");
	{
		const auto failed = IOLoginData::consumeLunarAscensionOrbForProficiency(
		    TEST_PLAYER_GUID, TEST_WEAPON_ID, 250000, "0:0,1:1,2:0", "0:0:281:10,1:1:282:10");
		CHECK(failed.status == IOLoginData::LunarOrbConsumeStatus::DatabaseError);
		// Orb balance MUST still be 1 and modifiers MUST still have only the prior rank-10 slot.
		CHECK(queryInt(fmt::format(
		          "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d}",
		          TEST_PLAYER_GUID, STORAGE_LUNAR_ASCENSION_ORBS)) == 1);
		CHECK(queryStr(fmt::format(
		          "SELECT `modifiers` AS `value` FROM `player_weapon_proficiency` "
		          "WHERE `player_id` = {:d} AND `item_id` = {:d}",
		          TEST_PLAYER_GUID, TEST_WEAPON_ID)) == "0:0:281:10");
	}
	sql("DROP TRIGGER orb_test_fail_proficiency");

	// 9. Consume final Orb, then verify repeated consume fails with InsufficientOrbs.
	{
		const auto consume2 = IOLoginData::consumeLunarAscensionOrbForProficiency(
		    TEST_PLAYER_GUID, TEST_WEAPON_ID, 300000, "0:0,1:1,2:0", "0:0:281:10,1:1:282:10");
		CHECK(consume2.status == IOLoginData::LunarOrbConsumeStatus::Committed);
		CHECK(consume2.balance == 0);

		const auto consume3 = IOLoginData::consumeLunarAscensionOrbForProficiency(
		    TEST_PLAYER_GUID, TEST_WEAPON_ID, 300000, "0:0,1:1,2:0", "0:0:281:10,1:1:282:10");
		CHECK(consume3.status == IOLoginData::LunarOrbConsumeStatus::InsufficientOrbs);
		CHECK(consume3.balance == 0);
	}

	// 10. Real DatabaseTasks ordering: flush() drains queued async proficiency writes
	//     strictly before an atomic Lunar Orb proficiency commit executes, and shutdown
	//     causes addTask() to return false (triggering synchronous fallback).
	{
		// Credit 1 Orb for the ordering test.
		const auto buyAgain = repo.purchaseLunarAscensionOrb(
		    TEST_ACCOUNT_ID, TEST_PLAYER_GUID, 100, 1, MAX_LUNAR_ASCENSION_ORBS, "Lunar Ascension Orb");
		CHECK(buyAgain.status == StoreRepository::LunarOrbPurchaseStatus::Committed);
		CHECK(buyAgain.newBalance == 1);

		g_databaseTasks.start();
		CHECK(g_databaseTasks.addTask(fmt::format(
		    "INSERT INTO `player_weapon_proficiency` (`player_id`, `item_id`, `experience`, `perks`, `modifiers`) "
		    "VALUES ({:d}, {:d}, 310000, '0:0,1:1,2:0', '0:0:281:5') "
		    "ON DUPLICATE KEY UPDATE `experience` = VALUES(`experience`), `perks` = VALUES(`perks`), `modifiers` = VALUES(`modifiers`)",
		    TEST_PLAYER_GUID, TEST_WEAPON_ID)));
		g_databaseTasks.flush();

		const auto consumeAfterDrain = IOLoginData::consumeLunarAscensionOrbForProficiency(
		    TEST_PLAYER_GUID, TEST_WEAPON_ID, 320000, "0:0,1:1,2:0", "0:0:281:10");
		CHECK(consumeAfterDrain.status == IOLoginData::LunarOrbConsumeStatus::Committed);
		CHECK(consumeAfterDrain.balance == 0);
		CHECK(queryInt(fmt::format(
		          "SELECT `experience` AS `value` FROM `player_weapon_proficiency` "
		          "WHERE `player_id` = {:d} AND `item_id` = {:d}",
		          TEST_PLAYER_GUID, TEST_WEAPON_ID)) == 320000);
		CHECK(queryStr(fmt::format(
		          "SELECT `modifiers` AS `value` FROM `player_weapon_proficiency` "
		          "WHERE `player_id` = {:d} AND `item_id` = {:d}",
		          TEST_PLAYER_GUID, TEST_WEAPON_ID)) == "0:0:281:10");

		g_databaseTasks.shutdown();
		CHECK(!g_databaseTasks.addTask("SELECT 1"));
	}

	// 11. SaveManager quarantine integration: quarantining a GUID prevents future saves
	//     from overwriting the database and reports hasFailedRecovery(guid) == true.
	{
		g_saveManager.quarantinePlayer(TEST_PLAYER_GUID, "test-incomplete-rollback", false);
		CHECK(g_saveManager.hasFailedRecovery(TEST_PLAYER_GUID));
	}

	// Clean up fixture rows.
	sql(fmt::format("DELETE FROM `players` WHERE `id` = {:d}", TEST_PLAYER_GUID));
	sql(fmt::format("DELETE FROM `accounts` WHERE `id` = {:d}", TEST_ACCOUNT_ID));
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "[SKIP] TFS_TEST_DB_NAME is required for real MySQL integration tests\n";
		return 77;
	}
	return tfs::tests::run();
}

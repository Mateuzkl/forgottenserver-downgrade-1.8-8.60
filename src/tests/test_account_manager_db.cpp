// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "../otpch.h"
#include "../account.h"
#include "../game.h"
#include "../iologindata.h"
#include "../player.h"
#include "../tools.h"
#include "disposable_database.h"

extern Game g_game;

struct AccountManagerSecurityTestAccess
{
	static std::string reply(Player& player, const std::string& text)
	{
		std::ostringstream message;
		bool showHelp = false;
		if (player.getAccountManagerMode() == ACCOUNT_MANAGER_NEW) {
			player.handleNewAccountManager(text, message, showHelp);
		} else {
			player.handleAccountManager(text, message, showHelp);
		}
		return message.str();
	}
};

namespace {
std::string field(std::string_view query)
{
	const auto row = Database::getInstance().storeQuery(query);
	CHECK(row);
	return std::string{row->getString("value")};
}

std::string displayedCredential(Player& player, const std::string& input, std::string_view marker)
{
	const auto reply = AccountManagerSecurityTestAccess::reply(player, input);
	const auto offset = reply.find(marker);
	CHECK(offset != std::string::npos);
	const auto begin = offset + marker.size();
	const auto end = reply.find(". ", begin);
	CHECK(end != std::string::npos && end > begin);
	return reply.substr(begin, end - begin);
}
} // namespace

TEST_CASE(account_manager_mariadb_dialogues_and_ownership)
{
	connectDisposableDatabase();
	DBTransaction fixture;
	CHECK(fixture.begin());
	auto& db = Database::getInstance();
	using Auth = IOLoginData::AuthenticationResult;
	ConfigManager::setBoolean(ConfigManager::ACCOUNT_MANAGER, true);
	ConfigManager::setBoolean(ConfigManager::GENERATE_ACCOUNT_NUMBER, false);
	ConfigManager::setBoolean(ConfigManager::START_CHOOSEVOC, false);
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_LEVEL, 1);
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_TOWN_ID, 1);
	Account account;
	CHECK(IOLoginData::loginserverAuthentication("1", "1", account) == Auth::Success);
	CHECK(IOLoginData::gameworldAuthentication("1", "1", "Account Manager").characterId == 1);
	Player owner(nullptr);
	owner.setAccountManagerMode(ACCOUNT_MANAGER_NEW);
	for (const auto* line : {"account", "fixture-password", "yes", "FixtureOwner", "owner@example.test", "yes"}) {
		owner.manageAccount(line);
	}
	CHECK(owner.getAccountManagerMode() == ACCOUNT_MANAGER_ACCOUNT);
	const uint32_t ownerId = owner.getAccount();
	CHECK(ownerId > 1);
	CHECK(IOLoginData::loginserverAuthentication("OWNER@example.test", "fixture-password", account) == Auth::Success);
	CHECK(account.id == ownerId);
	CHECK(IOLoginData::loginserverAuthentication("FIXTUREOWNER", "fixture-password", account) == Auth::Success);
	CHECK(account.id == ownerId);
	CHECK(IOLoginData::accountNameExists("fixtureOWNER") && IOLoginData::accountEmailExists("OWNER@example.TEST"));
	CHECK(IOLoginData::accountLimiterKey("OWNER@example.test") == IOLoginData::accountLimiterKey("FixtureOwner"));
	// An account without email must never match an empty or blank identifier.
	CHECK(!IOLoginData::accountEmailExists("") && !IOLoginData::accountEmailExists(" "));
	CHECK(!IOLoginData::resolveAccountNameByIdentifier(" "));
	auto managed = IOLoginData::gameworldAuthentication("FixtureOwner", "fixture-password", "Account Manager");
	CHECK(managed.accountId == ownerId && managed.characterId == 1);
	for (const auto* line : {"character", "Fixture Hero", "yes", "male", "yes"}) {
		owner.manageAccount(line);
	}
	const auto hero = IOLoginData::getGuidByName("Fixture Hero");
	CHECK(hero > 1 && IOLoginData::getAccountIdByPlayerId(hero) == ownerId);
	auto normal = IOLoginData::gameworldAuthentication("FixtureOwner", "fixture-password", "Fixture Hero");
	CHECK(normal.characterId == hero && normal.accountId == ownerId);
	uint32_t other = 0;
	CHECK(IOLoginData::createAccount("FixtureOther", "other-password", other));
	CHECK(other != ownerId && other > 1);
	uint32_t duplicate = 0;
	CHECK(!IOLoginData::createAccount("FixtureDuplicate", "other-password", duplicate, "OWNER@example.test"));
	CHECK(duplicate == 0);
	CHECK(!IOLoginData::setAccountEmail(other, "owner@example.test"));
	CHECK(field("SELECT GET_LOCK('otc_account_registration',0) AS value") == "1");
	auto busyRegistration = std::async(std::launch::async, [] {
		uint32_t id = 0;
		return IOLoginData::createAccount("FixtureBusy", "fixture-password", id);
	});
	const bool createdWhileBusy = busyRegistration.get();
	CHECK(field("SELECT RELEASE_LOCK('otc_account_registration') AS value") == "1");
	CHECK(!createdWhileBusy);
	CHECK(field("SELECT COUNT(*) AS value FROM accounts WHERE name='FixtureBusy'") == "0");
	CHECK(IOLoginData::createPlayer(other, "Other Hero", 1, PLAYERSEX_FEMALE));
	const auto otherHero = IOLoginData::getGuidByName("Other Hero");
	CHECK(otherHero > 1);
	for (const auto* line : {"delete", "Other Hero", "yes"}) { owner.manageAccount(line); }
	CHECK(!IOLoginData::deletePlayer(otherHero, ownerId));
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE id={}", otherHero)) == "0");
	CHECK(g_game.reserveLogin(hero));
	CHECK(!IOLoginData::deletePlayer(hero, ownerId));
	g_game.releaseLogin(hero);
	CHECK(db.executeQuery(fmt::format("INSERT INTO character_auctions (player_id,player_name,seller_account_id,"
	    "created_at,end_at,status) VALUES ({},'Fixture Hero',{},1,2,1)", hero, ownerId)));
	CHECK(!IOLoginData::deletePlayer(hero, ownerId));
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE id={}", hero)) == "0");
	CHECK(db.executeQuery(fmt::format("DELETE FROM character_auctions WHERE player_id={}", hero)));
	for (const auto* line : {"delete", "Fixture Hero", "yes"}) { owner.manageAccount(line); }
	CHECK(std::stoll(field(fmt::format("SELECT deletion AS value FROM players WHERE id={}", hero))) > time(nullptr));
	CHECK(!IOLoginData::deletePlayer(hero, ownerId));
	for (const auto* line : {"password", "updated-password", "yes"}) { owner.manageAccount(line); }
	CHECK(IOLoginData::loginserverAuthentication("FixtureOwner", "updated-password", account) == Auth::Success);
	CHECK(!IOLoginData::setPassword(1, "test-password"));
	CHECK(!IOLoginData::setPassword(UINT32_MAX, "test-password"));
	CHECK(!IOLoginData::setRecoveryKey(1, "fixture-key"));
	CHECK(db.executeQuery(fmt::format("UPDATE accounts SET secret='ABCDEFGHIJKLMNOP' WHERE id={}", ownerId)));
	owner.manageAccount("recovery key");
	auto key = displayedCredential(owner, "yes", "Your recovery key is: ");
	CHECK(key.size() == 19);
	CHECK(IOLoginData::setRecoveryKey(ownerId, key));
	CHECK(!IOLoginData::setRecoveryKey(ownerId, "replacement"));
	CHECK(field(fmt::format("SELECT secret AS value FROM accounts WHERE id={}", ownerId)) == "ABCDEFGHIJKLMNOP");
	Player recovery(nullptr);
	recovery.setAccountManagerMode(ACCOUNT_MANAGER_NEW);
	for (const auto* line : {"recover", "owner@example.test", "typo", "cancel", "recover", "FixtureOwner"}) {
		recovery.manageAccount(line);
	}
	auto password = displayedCredential(recovery, key, "Your new password is: ");
	const auto verifiedHash = transformToSHA1Hex(key);
	CHECK(IOLoginData::resetPasswordWithRecoveryKey(ownerId, verifiedHash, password));
	CHECK(!IOLoginData::resetPasswordWithRecoveryKey(ownerId, transformToSHA1Hex("replacement"), password));
	CHECK(!IOLoginData::resetPasswordWithRecoveryKey(other, verifiedHash, password));
	CHECK(IOLoginData::loginserverAuthentication("FixtureOwner", password, account) == Auth::Success);
	CHECK(IOLoginData::loginserverAuthentication("FixtureOwner", "updated-password", account) == Auth::Rejected);
	ConfigManager::setBoolean(ConfigManager::GENERATE_ACCOUNT_NUMBER, true);
	Player generated(nullptr);
	generated.setAccountManagerMode(ACCOUNT_MANAGER_NEW);
	for (const auto* line : {"account", "generated-password", "yes", "cancel", "generated@example.test"}) {
		generated.manageAccount(line);
	}
	CHECK(generated.getAccountManagerMode() == ACCOUNT_MANAGER_ACCOUNT);
	CHECK(IOLoginData::loginserverAuthentication("generated@example.test", "generated-password", account) == Auth::Success);
	CHECK(account.id == generated.getAccount() && account.id != ownerId);
	ConfigManager::setBoolean(ConfigManager::ACCOUNT_MANAGER, false);
	CHECK(IOLoginData::gameworldAuthentication("1", "1", "Account Manager").status == Auth::Rejected);
	CHECK(IOLoginData::loginserverAuthentication("1", "1", account) == Auth::Rejected);
	CHECK(IOLoginData::gameworldAuthentication("FixtureOwner", password, "Account Manager").characterId == 0);
	CHECK(IOLoginData::gameworldAuthentication("FixtureOther", "other-password", "Other Hero").characterId == otherHero);
	CHECK(fixture.rollback());
}

TEST_CASE(account_manager_namelock_commits_both_changes)
{
	// Connection-local InnoDB tables exercise commit and rollback independently of the other fixtures.
	auto& db = Database::getInstance();
	CHECK(db.executeQuery("CREATE TEMPORARY TABLE players (id INT PRIMARY KEY, name VARCHAR(255) UNIQUE, "
	                      "account_id INT NOT NULL, deletion BIGINT NOT NULL DEFAULT 0) ENGINE=InnoDB"));
	CHECK(db.executeQuery("CREATE TEMPORARY TABLE player_namelocks (player_id INT PRIMARY KEY) ENGINE=InnoDB"));
	CHECK(db.executeQuery("INSERT INTO players (id,name,account_id) VALUES (100,'Old Hero',25),(101,'Other Hero',26)"));
	CHECK(db.executeQuery("INSERT INTO player_namelocks VALUES (100),(101)"));
	CHECK(!IOLoginData::renameNamelockedPlayer(100, 26, "New Hero"));
	CHECK(field("SELECT name AS value FROM players WHERE id=100") == "Old Hero");
	CHECK(IOLoginData::renameNamelockedPlayer(100, 25, "New Hero"));
	CHECK(!IOLoginData::renameNamelockedPlayer(100, 25, "Unrequested Hero"));
	CHECK(field("SELECT name AS value FROM players WHERE id=100") == "New Hero");
	CHECK(field("SELECT name AS value FROM players WHERE id=101") == "Other Hero");
	CHECK(field("SELECT COUNT(*) AS value FROM player_namelocks WHERE player_id=100") == "0");
	CHECK(field("SELECT COUNT(*) AS value FROM player_namelocks WHERE player_id=101") == "1");
	CHECK(db.executeQuery("DROP TEMPORARY TABLE player_namelocks, players"));
}

TEST_CASE(account_manager_multi_world_names_and_deletion)
{
	// One Account Manager per world: it creates and deletes characters of its own world.
	connectDisposableDatabase();
	DBTransaction fixture;
	CHECK(fixture.begin());
	auto& db = Database::getInstance();
	ConfigManager::setBoolean(ConfigManager::ACCOUNT_MANAGER, true);
	ConfigManager::setBoolean(ConfigManager::GENERATE_ACCOUNT_NUMBER, false);
	ConfigManager::setBoolean(ConfigManager::START_CHOOSEVOC, false);
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_LEVEL, 1);
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_TOWN_ID, 1);
	ConfigManager::setBoolean(ConfigManager::MULTI_WORLD_ENABLED, true);
	ConfigManager::setInteger(ConfigManager::ACCOUNT_MANAGER_WORLD, 0);
	CHECK(db.executeQuery("INSERT INTO worlds (id, name, type, motd, location, ip, port, port_status, creation) VALUES "
	                      "(1, 'Astra Server', 'pvp', '', '', '127.0.0.1', 7172, 7171, 1), "
	                      "(2, 'NexaServer 2', 'pvp', '', '', '127.0.0.1', 7272, 7271, 1) "
	                      "ON DUPLICATE KEY UPDATE name = VALUES(name), creation = VALUES(creation)"));
	CHECK(g_game.getWorlds().load());
	// Every world publishes its new character settings at startup.
	CHECK(IOLoginData::publishNewPlayerDefaults(1));
	CHECK(IOLoginData::publishNewPlayerDefaults(2));
	g_game.getWorlds().setCurrentWorld(1);

	Player owner(nullptr);
	owner.setAccountManagerMode(ACCOUNT_MANAGER_NEW);
	for (const auto* line : {"account", "world-password", "yes", "WorldOwner", "world@example.test", "yes"}) {
		owner.manageAccount(line);
	}
	CHECK(owner.getAccountManagerMode() == ACCOUNT_MANAGER_ACCOUNT);
	const uint32_t ownerId = owner.getAccount();
	CHECK(ownerId > 1);
	uint32_t other = 0;
	CHECK(IOLoginData::createAccount("WorldOther", "other-password", other));

	const auto worldOf = [](uint32_t accountId, const char* name) {
		return field(fmt::format("SELECT COALESCE(MAX(world_id), 0) AS value FROM players WHERE account_id = {} AND name = '{}'",
		                         accountId, name));
	};
	const auto say = [&owner](std::initializer_list<const char*> lines) {
		std::string last;
		for (const auto* line : lines) {
			last = AccountManagerSecurityTestAccess::reply(owner, line);
		}
		return last;
	};

	// Each world serves its own Account Manager: this one runs in world 2 and manages
	// the characters of world 2 only, without asking for a world.
	g_game.getWorlds().setCurrentWorld(2);

	// A name taken only in world 1 is created here, in world 2.
	CHECK(IOLoginData::createPlayer(other, "Shared Name", 1, PLAYERSEX_FEMALE, 1));
	const auto created = say({"character", "Shared Name", "yes", "male", "yes"});
	CHECK(created.find("In which world") == std::string::npos);
	CHECK(worldOf(ownerId, "Shared Name") == "2");

	// A name taken in world 2 is refused at once, and nothing is created.
	CHECK(IOLoginData::createPlayer(other, "Taken Twice", 1, PLAYERSEX_FEMALE, 2));
	CHECK(say({"character", "Taken Twice"}).find("already exists") != std::string::npos);
	say({"cancel"});
	CHECK(worldOf(ownerId, "Taken Twice") == "0");

	// The same name in two worlds of one account: only this world's character is deleted.
	CHECK(IOLoginData::createPlayer(ownerId, "Twin Hero", 1, PLAYERSEX_FEMALE, 1));
	CHECK(IOLoginData::createPlayer(ownerId, "Twin Hero", 1, PLAYERSEX_FEMALE, 2));
	CHECK(say({"delete", "Twin Hero", "yes"}).find("has been deleted") != std::string::npos);
	CHECK(field(fmt::format("SELECT deletion > 0 AS value FROM players WHERE account_id = {} AND name = 'Twin Hero' AND world_id = 2", ownerId)) == "1");
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE account_id = {} AND name = 'Twin Hero' AND world_id = 1", ownerId)) == "0");

	// A character of another world cannot be deleted from here.
	CHECK(IOLoginData::createPlayer(ownerId, "Far Hero", 1, PLAYERSEX_FEMALE, 1));
	CHECK(say({"delete", "Far Hero", "yes"}).find("error occurred") != std::string::npos);
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE account_id = {} AND name = 'Far Hero'", ownerId)) == "0");

	// A character online is not deleted.
	CHECK(IOLoginData::createPlayer(ownerId, "Busy Hero", 1, PLAYERSEX_FEMALE, 2));
	const auto busyHero = field(fmt::format("SELECT id AS value FROM players WHERE account_id = {} AND name = 'Busy Hero'", ownerId));
	CHECK(db.executeQuery(fmt::format("INSERT INTO players_online (player_id, world_id) VALUES ({}, 2)", busyHero)));
	const auto online = say({"delete", "Busy Hero", "yes"});
	CHECK(db.executeQuery(fmt::format("DELETE FROM players_online WHERE player_id = {}", busyHero)));
	CHECK(online.find("is currently online") != std::string::npos);
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE id = {}", busyHero)) == "0");
	CHECK(say({"delete", "Busy Hero", "yes"}).find("has been deleted") != std::string::npos);

	ConfigManager::setBoolean(ConfigManager::MULTI_WORLD_ENABLED, false);
	g_game.getWorlds().setCurrentWorld(1);
}

TEST_CASE(account_manager_shared_world_choice)
{
	// One Account Manager for every world (accountManagerWorld = 1), served by world 1: it
	// asks the world of each new character and manages the characters of every world.
	connectDisposableDatabase();
	DBTransaction fixture;
	CHECK(fixture.begin());
	auto& db = Database::getInstance();
	ConfigManager::setBoolean(ConfigManager::ACCOUNT_MANAGER, true);
	ConfigManager::setBoolean(ConfigManager::GENERATE_ACCOUNT_NUMBER, false);
	ConfigManager::setBoolean(ConfigManager::START_CHOOSEVOC, false);
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_TOWN_ID, 1);
	ConfigManager::setBoolean(ConfigManager::MULTI_WORLD_ENABLED, true);
	ConfigManager::setInteger(ConfigManager::ACCOUNT_MANAGER_WORLD, 1);
	CHECK(db.executeQuery("INSERT INTO worlds (id, name, type, motd, location, ip, port, port_status, creation) VALUES "
	                      "(1, 'Astra Server', 'pvp', '', '', '127.0.0.1', 7172, 7171, 1), "
	                      "(2, 'NexaServer 2', 'pvp', '', '', '127.0.0.1', 7272, 7271, 1) "
	                      "ON DUPLICATE KEY UPDATE name = VALUES(name), creation = VALUES(creation)"));
	CHECK(g_game.getWorlds().load());
	// World 2 publishes level 20, world 1 level 1: each from its own config.lua.
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_LEVEL, 20);
	CHECK(IOLoginData::publishNewPlayerDefaults(2));
	ConfigManager::setInteger(ConfigManager::NEW_PLAYER_LEVEL, 1);
	CHECK(IOLoginData::publishNewPlayerDefaults(1));
	g_game.getWorlds().setCurrentWorld(1);

	Player owner(nullptr);
	owner.setAccountManagerMode(ACCOUNT_MANAGER_NEW);
	for (const auto* line : {"account", "shared-password", "yes", "SharedOwner", "shared@example.test", "yes"}) {
		owner.manageAccount(line);
	}
	CHECK(owner.getAccountManagerMode() == ACCOUNT_MANAGER_ACCOUNT);
	const uint32_t ownerId = owner.getAccount();
	CHECK(ownerId > 1);
	const auto say = [&owner](std::initializer_list<const char*> lines) {
		std::string last;
		for (const auto* line : lines) {
			last = AccountManagerSecurityTestAccess::reply(owner, line);
		}
		return last;
	};
	const auto levelIn = [ownerId](const char* name, int world) {
		return field(fmt::format("SELECT COALESCE(MAX(level), 0) AS value FROM players WHERE account_id = {} AND "
		                         "name = '{}' AND world_id = {}",
		                         ownerId, name, world));
	};

	// The world question comes after the sex (no vocation choice here).
	const auto asked = say({"character", "Far Made", "yes", "male", "yes"});
	CHECK(asked.find("In which world should this character be created?") != std::string::npos);
	CHECK(asked.find("2 - 'NexaServer 2'") != std::string::npos);
	// A character of world 2 created by world 1's process starts with world 2's published
	// settings (the creation reply goes to the player, so the row is checked).
	say({"2"});
	CHECK(levelIn("Far Made", 2) == "20");
	say({"character", "Near Made", "yes", "male", "yes", "astra server"});
	CHECK(levelIn("Near Made", 1) == "1");

	// The same name is allowed in another world, refused in the same one.
	say({"character", "Far Made", "yes", "male", "yes", "1"});
	CHECK(levelIn("Far Made", 1) == "1");
	CHECK(say({"character", "Far Made", "yes", "male", "yes", "2"}).find("already exists in NexaServer 2") !=
	      std::string::npos);
	say({"cancel"});

	// A world that has not published its settings is not offered for creation.
	CHECK(db.executeQuery("DELETE FROM server_config WHERE config = 'new_player_2'"));
	CHECK(say({"character", "Early Made", "yes", "male", "yes", "2"}).find("is not ready for new characters") !=
	      std::string::npos);
	say({"cancel"});
	CHECK(levelIn("Early Made", 2) == "0");

	// A name in two worlds: it asks from which world, and deletes only that one.
	CHECK(say({"delete", "Far Made", "yes"}).find("in more than one world") != std::string::npos);
	CHECK(say({"2"}).find("has been deleted") != std::string::npos);
	CHECK(field(fmt::format("SELECT deletion > 0 AS value FROM players WHERE account_id = {} AND name = 'Far Made' "
	                        "AND world_id = 2",
	                        ownerId)) == "1");
	CHECK(field(fmt::format("SELECT deletion AS value FROM players WHERE account_id = {} AND name = 'Far Made' "
	                        "AND world_id = 1",
	                        ownerId)) == "0");

	ConfigManager::setInteger(ConfigManager::ACCOUNT_MANAGER_WORLD, 0);
	ConfigManager::setBoolean(ConfigManager::MULTI_WORLD_ENABLED, false);
	g_game.getWorlds().setCurrentWorld(1);
}

int main()
{
	if (!std::getenv("TFS_TEST_DB_NAME")) {
		std::cout << "[SKIP] Set TFS_TEST_DB_NAME to a disposable schema loaded from schema.sql\n";
		return 77;
	}
	return tfs::tests::run();
}

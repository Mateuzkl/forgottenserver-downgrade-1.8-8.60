// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.


#include "otpch.h"

#include "iologindata.h"

#include "character_bazaar.h"
#include "configmanager.h"
#include "stats.h"
#include "game.h"
#include "inbox.h"
#include "player.h"
#include "save_manager.h"
#include "stash.h"
#include "vocation.h"
#include "logger.h"
#include "loyalty.h"
#include "tools.h"
#include <fmt/format.h>
#include <charconv>
#include <limits>

extern Game g_game;
extern Vocations g_vocations;

namespace {

std::string worldFilter(std::string_view alias = {})
{
	if (!g_game.isMultiWorldEnabled()) {
		return {};
	}

	const auto worldId = g_game.getCurrentWorldId();
	if (alias.empty()) {
		return fmt::format(" AND `world_id` = {:d}", worldId);
	}
	return fmt::format(" AND `{}`.`world_id` = {:d}", alias, worldId);
}

} // namespace

Account IOLoginData::loadAccount(uint32_t accno)
{
	Account account;

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT `id`, `name`, `type`, `premium_ends_at`, `tibia_coins`, `loyalty_points` FROM `accounts` WHERE `id` = {:d}", accno));
	if (!result) {
		return account;
	}

	account.id = result->getNumber<uint32_t>("id");
	account.name = result->getString("name");
	account.accountType = static_cast<AccountType_t>(result->getNumber<int32_t>("type"));
	account.premiumEndsAt = result->getNumber<time_t>("premium_ends_at");
	account.loyaltyPoints = result->getNumber<uint32_t>("loyalty_points");
	account.tibiaCoins = result->getNumber<uint64_t>("tibia_coins");
	return account;
}

std::string decodeSecret(std::string_view secret)
{
	// simple base32 decoding
	std::string key;
	key.reserve(10);

	uint32_t buffer = 0, left = 0;
	for (const auto& ch : secret) {
		buffer <<= 5;
		if (ch >= 'A' && ch <= 'Z') {
			buffer |= (ch & 0x1F) - 1;
		} else if (ch >= '2' && ch <= '7') {
			buffer |= ch - 24;
		} else {
			// if a key is broken, return empty and the comparison
			// will always be false since the token must not be empty
			return {};
		}

		left += 5;
		if (left >= 8) {
			left -= 8;
			key.push_back(static_cast<char>(buffer >> left));
		}
	}

	return key;
}

namespace {

IOLoginData::AuthenticationResult failedQueryAuthenticationResult(const Database& db)
{
	return db.getLastErrno() == 0 ? IOLoginData::AuthenticationResult::Rejected
	                              : IOLoginData::AuthenticationResult::DatabaseError;
}

// The columns use a case-insensitive collation. Wrapping them in LOWER() would keep
// the server from using their indexes and scan every account on each login.
std::string accountIdentifierMatches(const Database& db, std::string_view identifier)
{
	const std::string escaped = db.escapeString(identifier);
	return fmt::format(
	    "(`name` = {:s} OR (`email` != '' AND `email` = {:s}))", escaped, escaped);
}

struct UniqueAccountIdentifierLookup
{
	enum class Outcome : uint8_t
	{
		Unique,
		NotFound,
		Ambiguous,
		DatabaseError,
	};

	Outcome outcome = Outcome::NotFound;
	uint32_t accountId = 0;
};

UniqueAccountIdentifierLookup lookupUniqueAccountId(Database& db, std::string_view identifier)
{
	DBResult_ptr result = db.storeQuery(
	    fmt::format("SELECT `id` FROM `accounts` WHERE {} LIMIT 2", accountIdentifierMatches(db, identifier)));
	if (!result) {
		return {db.getLastErrno() != 0 ? UniqueAccountIdentifierLookup::Outcome::DatabaseError
		                               : UniqueAccountIdentifierLookup::Outcome::NotFound,
		        0};
	}

	const uint32_t accountId = result->getNumber<uint32_t>("id");
	if (result->next()) {
		return {UniqueAccountIdentifierLookup::Outcome::Ambiguous, 0};
	}

	return {UniqueAccountIdentifierLookup::Outcome::Unique, accountId};
}

} // namespace

std::string IOLoginData::accountLimiterKey(std::string_view identifier)
{
	std::string fallback = asTrimmedString(identifier);
	if (fallback.empty()) {
		return {};
	}
	toLowerCaseString(fallback);

	Database& db = Database::getInstance();
	const auto lookup = lookupUniqueAccountId(db, identifier);
	if (lookup.outcome != UniqueAccountIdentifierLookup::Outcome::Unique) {
		return fallback;
	}

	DBResult_ptr result =
	    db.storeQuery(fmt::format("SELECT `name` FROM `accounts` WHERE `id` = {:d}", lookup.accountId));
	if (!result) {
		return fallback;
	}

	std::string canonical = std::string{result->getString("name")};
	toLowerCaseString(canonical);
	return canonical;
}

IOLoginData::AuthenticationResult IOLoginData::loginserverAuthentication(std::string_view name,
                                                                         std::string_view password,
                                                                         Account& account)
{
    Database& db = Database::getInstance();

	const auto lookup = lookupUniqueAccountId(db, name);
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::DatabaseError) {
		return AuthenticationResult::DatabaseError;
	}
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::Ambiguous) {
		return AuthenticationResult::Rejected;
	}
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::NotFound) {
		return failedQueryAuthenticationResult(db);
	}

    if (lookup.accountId == 1 && !ConfigManager::getBoolean(ConfigManager::ACCOUNT_MANAGER)) {
        return AuthenticationResult::Rejected;
    }

    DBResult_ptr result = db.storeQuery(fmt::format(
        "SELECT `id`, `name`, UNHEX(`password`) AS `password`, `secret`, `type`, `premium_ends_at`, `tibia_coins` FROM `accounts` WHERE `id` = {:d}",
        lookup.accountId));
    if (!result) {
		return failedQueryAuthenticationResult(db);
    }

    if (transformToSHA1(password) != result->getString("password")) {
		return AuthenticationResult::Rejected;
    }

	account.id = result->getNumber<uint32_t>("id");
	account.name = result->getString("name");
	account.key = decodeSecret(result->getString("secret"));
	account.accountType = static_cast<AccountType_t>(result->getNumber<int32_t>("type"));
	account.premiumEndsAt = result->getNumber<time_t>("premium_ends_at");
	account.tibiaCoins = result->getNumber<uint64_t>("tibia_coins");

    result = db.storeQuery(fmt::format(
        "SELECT `name` FROM `players` WHERE `account_id` = {:d} AND `deletion` = 0 "
        "AND NOT EXISTS (SELECT 1 FROM `character_auctions` WHERE `character_auctions`.`player_id` = `players`.`id` "
        "AND `character_auctions`.`status` = {:d}) ORDER BY `name` ASC", account.id,
        CharacterBazaar::AUCTION_STATUS_ACTIVE));
    if (result) {
        do {
            std::string charName = std::string{result->getString("name")};
            account.characters.push_back(charName);
        } while (result->next());
	} else if (db.getLastErrno() != 0) {
		return AuthenticationResult::DatabaseError;
    }
    return AuthenticationResult::Success;
}

IOLoginData::GameworldAuthenticationResult IOLoginData::gameworldAuthentication(std::string_view accountName,
                                                                                std::string_view password,
                                                                                std::string_view characterName)
{
	if (accountName.empty()) {
		return {AuthenticationResult::Success, 0, 0, true};
	}

    Database& db = Database::getInstance();

	const auto lookup = lookupUniqueAccountId(db, accountName);
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::DatabaseError) {
		return {AuthenticationResult::DatabaseError};
	}
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::Ambiguous) {
		return {AuthenticationResult::Rejected};
	}
	if (lookup.outcome == UniqueAccountIdentifierLookup::Outcome::NotFound) {
		return {failedQueryAuthenticationResult(db)};
	}

	const uint32_t resolvedAccountId = lookup.accountId;
	if (resolvedAccountId == 1 && !ConfigManager::getBoolean(ConfigManager::ACCOUNT_MANAGER)) {
		return {AuthenticationResult::Rejected};
	}

    std::string query = fmt::format(
        "SELECT `a`.`id` AS `account_id`, UNHEX(`a`.`password`) AS `password`, `a`.`secret`, `p`.`id` AS `character_id` FROM `accounts` `a` JOIN `players` `p` ON `a`.`id` = `p`.`account_id` WHERE `a`.`id` = {:d} AND LOWER(`p`.`name`) = LOWER({:s}) AND `p`.`deletion` = 0{:s}",
        resolvedAccountId, db.escapeString(characterName), worldFilter("p"));
    DBResult_ptr result = db.storeQuery(query);
    if (!result) {
		if (db.getLastErrno() != 0) {
			return {AuthenticationResult::DatabaseError};
		}

        // Fallback path: validate account and use the first available character of the account
        DBResult_ptr accountCheck = db.storeQuery(fmt::format(
            "SELECT `id`, `name`, UNHEX(`password`) AS `password`, `secret` FROM `accounts` WHERE `id` = {:d}",
            resolvedAccountId));
        if (!accountCheck) {
			return {failedQueryAuthenticationResult(db)};
        }

        uint32_t fallbackAccountId = accountCheck->getNumber<uint32_t>("id");
        if (transformToSHA1(password) != accountCheck->getString("password")) {
			return {AuthenticationResult::Rejected};
        }

        // Special-case: Account Manager selection from non-1 account
        if (ConfigManager::getBoolean(ConfigManager::ACCOUNT_MANAGER) && characterName == "Account Manager" && fallbackAccountId != 1) {
            DBResult_ptr accMgrRes = db.storeQuery("SELECT `id` FROM `players` WHERE `name` = 'Account Manager' AND `account_id` = 1 AND `deletion` = 0" + worldFilter());
            if (!accMgrRes) {
				return {failedQueryAuthenticationResult(db)};
            }
            uint32_t accountManagerId = accMgrRes->getNumber<uint32_t>("id");
			return {AuthenticationResult::Success, fallbackAccountId, accountManagerId};
        }

        // The credentials are good but the requested character did not resolve: it
        // does not exist, was deleted, was renamed, or belongs to another account.
        // Report the account as authenticated with no character rather than
        // substituting one, so the player is told instead of silently landing on a
        // different character of theirs.
        //
        // Still a Success, not a Rejected - the password was correct, and counting
        // it would burn a login attempt on a mistyped character name.
        return {AuthenticationResult::Success, fallbackAccountId, 0};
    }

    if (transformToSHA1(password) != result->getString("password")) {
		return {AuthenticationResult::Rejected};
    }

	uint32_t accountId = result->getNumber<uint32_t>("account_id");
	uint32_t characterId = result->getNumber<uint32_t>("character_id");
	if (accountId == 1 && !caseInsensitiveEqual(characterName, "Account Manager")) {
		return {AuthenticationResult::Success, accountId, 0};
	}

	if (ConfigManager::getBoolean(ConfigManager::ACCOUNT_MANAGER) && characterName == "Account Manager" && accountId != 1) {
        result = db.storeQuery("SELECT `id` FROM `players` WHERE `name` = 'Account Manager' AND `account_id` = 1 AND `deletion` = 0" + worldFilter());
        if (!result) {
			return {failedQueryAuthenticationResult(db)};
        }
        uint32_t accountManagerId = result->getNumber<uint32_t>("id");
        // Return the user's authenticated account id with the Account Manager character id
        return {AuthenticationResult::Success, accountId, accountManagerId};
    }

	return {AuthenticationResult::Success, accountId, characterId};
}

uint32_t IOLoginData::getAccountIdByPlayerName(std::string_view playerName)
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(
	    fmt::format("SELECT `account_id` FROM `players` WHERE `name` = {:s}{:s}", db.escapeString(playerName), worldFilter()));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("account_id");
}

uint32_t IOLoginData::getAccountIdByPlayerId(uint32_t playerId)
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `account_id` FROM `players` WHERE `id` = {:d}", playerId));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("account_id");
}

AccountType_t IOLoginData::getAccountType(uint32_t accountId)
{
	DBResult_ptr result =
	    Database::getInstance().storeQuery(fmt::format("SELECT `type` FROM `accounts` WHERE `id` = {:d}", accountId));
	if (!result) {
		return ACCOUNT_TYPE_NORMAL;
	}
	return static_cast<AccountType_t>(result->getNumber<uint16_t>("type"));
}

void IOLoginData::setAccountType(uint32_t accountId, AccountType_t accountType)
{
	Database::getInstance().executeQuery(fmt::format("UPDATE `accounts` SET `type` = {:d} WHERE `id` = {:d}",
	                                                 static_cast<uint16_t>(accountType), accountId));
}

void IOLoginData::updateOnlineStatus(uint32_t guid, bool login, bool broadcasting, const std::string& cast_password, const std::string& cast_description, uint32_t spectators)
{
	if (guid == 1) {
		return;
	}

	if (getBoolean(ConfigManager::ALLOW_CLONES)) {
		return;
	}

	Database& db = Database::getInstance();
	std::ostringstream query;
	if (login) {
		query << "INSERT INTO `players_online` (`player_id`, `broadcasting`, `password`, `description`, `spectators";
		if (g_game.isMultiWorldEnabled()) {
			query << "`, `world_id";
		}
		query << "`) VALUES (" << guid << ", " << broadcasting << ", " << db.escapeString(cast_password) << ", " << db.escapeString(cast_description) << ", " << spectators;
		if (g_game.isMultiWorldEnabled()) {
			query << ", " << g_game.getCurrentWorldId();
		}
		query << ')';
	} else {
		query << "UPDATE `players_online` SET "
			"`broadcasting` = " << broadcasting << ", "
			"`password` = " << db.escapeString(cast_password) << ", "
			"`description` = " << db.escapeString(cast_description) << ", "
			"`spectators` = " << spectators << " "
			" WHERE `player_id` = " << guid << worldFilter();
	}
	db.executeQuery(query.str());
}

void IOLoginData::removeOnlineStatus(uint32_t guid)
{
	if (ConfigManager::getBoolean(ConfigManager::ALLOW_CLONES)) {
		return;
	}
	Database::getInstance().executeQuery(fmt::format("DELETE FROM `players_online` WHERE `player_id` = {:d}{:s}", guid, worldFilter()));
}

bool IOLoginData::preloadPlayer(Player* player)
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(fmt::format(
	    "SELECT `p`.`name`, `p`.`account_id`, `p`.`group_id`, `a`.`type`, `a`.`premium_ends_at`{:s} FROM `players` as `p` JOIN `accounts` as `a` ON `a`.`id` = `p`.`account_id` WHERE `p`.`id` = {:d} AND `p`.`deletion` = 0{:s}",
	    g_game.isMultiWorldEnabled() ? ", `p`.`world_id`" : "", player->getGUID(), worldFilter("p")));
	if (!result) {
		return false;
	}

	player->setName(result->getString("name"));
	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));
	if (!group) {
		LOG_ERROR(fmt::format("[Error - IOLoginData::preloadPlayer] {} has Group ID {} which doesn't exist.", player->name, result->getNumber<uint16_t>("group_id")));
		return false;
	}
	player->setGroup(g_game.groups.getSharedGroup(result->getNumber<uint16_t>("group_id")));
	player->accountNumber = result->getNumber<uint32_t>("account_id");
	player->accountType = static_cast<AccountType_t>(result->getNumber<uint16_t>("type"));
	player->premiumEndsAt = result->getNumber<time_t>("premium_ends_at");
	if (g_game.isMultiWorldEnabled()) {
		player->setWorldId(result->getNumber<uint16_t>("world_id"));
	}
	return true;
}

bool IOLoginData::loadPlayerById(Player* player, uint32_t id, bool deferWorldData, bool requireActive)
{
	Database& db = Database::getInstance();
	return loadPlayer(
	    player,
	    db.storeQuery(fmt::format(
	        "SELECT `id`, `name`, `account_id`, `group_id`, `sex`, `vocation`, `experience`, `level`, `reset`, `maglevel`, `health`, `healthmax`, `blessings`, `blessings1`, `blessings2`, `blessings3`, `blessings4`, `blessings5`, `blessings6`, `blessings7`, `blessings8`, `mana`, `manamax`, `manaspent`, `soul`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `lookmount`, `currentmount`, `randomizemount`, `posx`, `posy`, `posz`, `cap`, `lastlogin`, `onlinetime`, `lastlogout`, `lastip`, `conditions`, `skulltime`, `skull`, `town_id`, `balance`, `bonus_rerolls`, `charmpoints`, `task_hunting_points`, `bounty_points`, `soulseals_points`, `has_weekly_expansion`, `xpboost_value`, `xpboost_stamina`, `stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, `skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, `skill_fishing`, `skill_fishing_tries`, `direction`, `protection_time`, `offlinetraining_time`, `offlinetraining_skill`, `token_protected`, `token_hash`, `save`{:s} FROM `players` WHERE `id` = {:d}{:s}{:s}",
	        g_game.isMultiWorldEnabled() ? ", `world_id`" : "", id, requireActive ? " AND `deletion` = 0" : "",
	        worldFilter())), deferWorldData);
}

bool IOLoginData::loadPlayerByName(Player* player, std::string_view name)
{
	Database& db = Database::getInstance();
	return loadPlayer(
	    player,
	    db.storeQuery(fmt::format(
	        "SELECT `id`, `name`, `account_id`, `group_id`, `sex`, `vocation`, `experience`, `level`, `reset`, `maglevel`, `health`, `healthmax`, `blessings`, `blessings1`, `blessings2`, `blessings3`, `blessings4`, `blessings5`, `blessings6`, `blessings7`, `blessings8`, `mana`, `manamax`, `manaspent`, `soul`, `lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `lookmount`, `currentmount`, `randomizemount`, `posx`, `posy`, `posz`, `cap`, `lastlogin`, `onlinetime`, `lastlogout`, `lastip`, `conditions`, `skulltime`, `skull`, `town_id`, `balance`, `bonus_rerolls`, `charmpoints`, `task_hunting_points`, `bounty_points`, `soulseals_points`, `has_weekly_expansion`, `xpboost_value`, `xpboost_stamina`, `stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, `skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, `skill_fishing`, `skill_fishing_tries`, `direction`, `protection_time`, `offlinetraining_time`, `offlinetraining_skill`, `token_protected`, `token_hash`, `save`{:s} FROM `players` WHERE `name` = {:s}{:s}",
	        g_game.isMultiWorldEnabled() ? ", `world_id`" : "", db.escapeString(name), worldFilter())));
}

GuildWarVector IOLoginData::getWarList(uint32_t guildId)
{
	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT `guild1`, `guild2` FROM `guild_wars` WHERE (`guild1` = {:d} OR `guild2` = {:d}) AND `status` = 1{:s}",
	    guildId, guildId, worldFilter()));
	if (!result) {
		return {};
	}

	GuildWarVector guildWarVector;
	do {
		uint32_t guild1 = result->getNumber<uint32_t>("guild1");
		if (guildId != guild1) {
			guildWarVector.push_back(guild1);
		} else {
			guildWarVector.push_back(result->getNumber<uint32_t>("guild2"));
		}
	} while (result->next());
	return guildWarVector;
}

void IOLoginData::loadPlayerGuild(Player* player)
{
	if (!player) {
		return;
	}

	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(
	    fmt::format("SELECT `guild_id`, `rank_id`, `nick` FROM `guild_membership` WHERE `player_id` = {:d}",
	                player->getGUID()));
	if (!result) {
		return;
	}

	uint32_t guildId = result->getNumber<uint32_t>("guild_id");
	uint32_t playerRankId = result->getNumber<uint32_t>("rank_id");
	player->guildNick = result->getString("nick");

	bool guildLoadedHere = false;
	auto guild = g_game.getGuild(guildId);
	if (!guild) {
		guild = IOGuild::loadGuild(guildId);
		if (guild) {
			g_game.addGuild(guild);
			guildLoadedHere = true;
		} else {
			LOG_WARN(fmt::format("[Warning - IOLoginData::loadPlayerGuild] {} has Guild ID {} which doesn't exist",
			                     player->name, guildId));
		}
	}

	if (!guild) {
		return;
	}

	player->guild = guild;
	auto rank = guild->getRankById(playerRankId);
	if (!rank) {
		result = db.storeQuery(fmt::format("SELECT `id`, `name`, `level` FROM `guild_ranks` WHERE `id` = {:d}",
		                                   playerRankId));
		if (result) {
			guild->addRank(result->getNumber<uint32_t>("id"), result->getString("name"),
			               result->getNumber<uint16_t>("level"));
		}

		rank = guild->getRankById(playerRankId);
		if (!rank) {
			player->guild.reset();
			if (guildLoadedHere) {
				g_game.removeGuild(guildId);
			}
			LOG_WARN(fmt::format("[Warning - IOLoginData::loadPlayerGuild] {} has invalid rank ID {} for Guild ID {}",
			                     player->name, playerRankId, guildId));
			return;
		}
	}

	player->guildRank = rank;
	player->guildWarVector = getWarList(guildId);

	result = db.storeQuery(fmt::format("SELECT COUNT(*) AS `members` FROM `guild_membership` WHERE `guild_id` = {:d}",
	                                   guildId));
	if (result) {
		guild->setMemberCount(result->getNumber<uint32_t>("members"));
	}
}

void IOLoginData::loadPlayerWorldData(Player* player)
{
	if (!player) {
		return;
	}

	loadPlayerGuild(player);

	// Inventory ownership is established by the login worker, but notification
	// side effects can execute Lua and therefore belong to the dispatcher.
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = player->getInventoryItem(static_cast<slots_t>(slot));
		if (item) {
			player->postAddNotification(item, nullptr, slot);
		}
	}
}

bool IOLoginData::loadPlayer(Player* player, DBResult_ptr result, bool deferWorldData)
{
	if (!result) {
		return false;
	}

	player->setLoading(true);

	Database& db = Database::getInstance();

	uint32_t accno = result->getNumber<uint32_t>("account_id");
	Account acc = loadAccount(accno);

	player->setGUID(result->getNumber<uint32_t>("id"));
	if (g_game.isMultiWorldEnabled()) {
		player->setWorldId(result->getNumber<uint16_t>("world_id"));
	}
	player->name = result->getString("name");
	player->accountNumber = accno;

	player->accountType = acc.accountType;

	player->premiumEndsAt = acc.premiumEndsAt;
	player->loyaltyPoints = acc.loyaltyPoints;

	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));
	if (!group) {
		LOG_ERROR(fmt::format("[Error - IOLoginData::loadPlayer] {} has Group ID {} which doesn't exist", player->name, result->getNumber<uint16_t>("group_id")));
		return false;
	}
	player->setGroup(g_game.groups.getSharedGroup(result->getNumber<uint16_t>("group_id")));
	player->setSaveFlag(result->getNumber<uint16_t>("save") != 0);

	player->bankBalance = result->getNumber<uint64_t>("balance");
	player->preyWildcards = result->getNumber<uint64_t>("bonus_rerolls");
	player->bestiaryCharmPoints = result->getNumber<uint32_t>("charmpoints");
	player->taskHuntingPoints = result->getNumber<uint64_t>("task_hunting_points");
	player->bountyPoints = result->getNumber<uint64_t>("bounty_points");
	player->soulsealsPoints = result->getNumber<uint64_t>("soulseals_points");
	player->m_hasWeeklyExpansion = result->getNumber<uint16_t>("has_weekly_expansion") != 0;

	player->setSex(static_cast<PlayerSex_t>(result->getNumber<uint16_t>("sex")));
	player->level = std::max<uint32_t>(1, result->getNumber<uint32_t>("level"));
	player->reset = std::max<uint32_t>(0, result->getNumber<uint32_t>("reset"));

	uint64_t experience = result->getNumber<uint64_t>("experience");

	uint64_t currExpCount = Player::getExpForLevel(player->level);
	uint64_t nextExpCount = Player::getExpForLevel(player->level + 1);
	if (experience < currExpCount || experience > nextExpCount) {
		experience = currExpCount;
	}

	player->experience = experience;

	if (currExpCount < nextExpCount) {
		player->levelPercent = static_cast<uint8_t>(
		    Player::getBasisPointLevel(player->experience - currExpCount, nextExpCount - currExpCount) / 100);
	} else {
		player->levelPercent = 0;
	}

	player->soul = result->getNumber<uint16_t>("soul");
	player->capacity = result->getNumber<uint32_t>("cap") * 100;
	// Load blessings: try individual columns first, fall back to old bitmask
	uint16_t oldBlessMask = result->getNumber<uint16_t>("blessings");
	for (int i = 1; i <= 8; i++) {
		auto colName = fmt::format("blessings{}", i);
		player->blessings[i] = result->getNumber<uint16_t>(colName.c_str());
	}
	// If new columns are all 0 but old bitmask has values, migrate from bitmask
	if (oldBlessMask > 0) {
		bool hasNewBlessings = false;
		for (int i = 1; i <= 8; i++) {
			if (player->blessings[i] > 0) { hasNewBlessings = true; break; }
		}
		if (!hasNewBlessings) {
			for (int i = 1; i <= 5; i++) {
				if (oldBlessMask & (1 << (i - 1))) {
					player->blessings[i] = 1;
				}
			}
		}
	}

	auto conditions = result->getString("conditions");
	PropStream propStream;
	propStream.init(conditions.data(), conditions.size());

	Condition_ptr condition = Condition::createCondition(propStream);
	while (condition) {
		if (condition->unserialize(propStream)) {
			player->storedConditionList.push_front(std::move(condition));
		}
		condition = Condition::createCondition(propStream);
	}

	if (!player->setVocation(result->getNumber<uint16_t>("vocation"))) {
		LOG_ERROR(fmt::format("[Error - IOLoginData::loadPlayer] {} has Vocation ID {} which doesn't exist", player->name, result->getNumber<uint16_t>("vocation")));
		return false;
	}

	player->mana = result->getNumber<uint32_t>("mana");
	player->manaMax = result->getNumber<uint32_t>("manamax");
	player->magLevel = result->getNumber<uint32_t>("maglevel");

	uint64_t nextManaCount = player->vocation->getReqMana(player->magLevel + 1);
	uint64_t manaSpent = result->getNumber<uint64_t>("manaspent");
	if (manaSpent > nextManaCount) {
		manaSpent = 0;
	}

	player->manaSpent = manaSpent;

	player->magLevelPercent = Player::getBasisPointLevel(player->manaSpent, nextManaCount) / 100;

	player->health = result->getNumber<int32_t>("health");
	player->healthMax = result->getNumber<int32_t>("healthmax");

	player->defaultOutfit.lookType = result->getNumber<uint16_t>("looktype");
	player->defaultOutfit.lookHead = result->getNumber<uint16_t>("lookhead");
	player->defaultOutfit.lookBody = result->getNumber<uint16_t>("lookbody");
	player->defaultOutfit.lookLegs = result->getNumber<uint16_t>("looklegs");
	player->defaultOutfit.lookFeet = result->getNumber<uint16_t>("lookfeet");
	player->defaultOutfit.lookAddons = result->getNumber<uint16_t>("lookaddons");
	player->defaultOutfit.lookMount = result->getNumber<uint16_t>("lookmount");
	player->currentOutfit = player->defaultOutfit;
	player->currentMount = result->getNumber<uint16_t>("currentmount");
	player->randomizeMount = result->getNumber<uint8_t>("randomizemount") != 0;
	player->direction = static_cast<Direction>(result->getNumber<uint16_t>("direction"));
	player->protectionTime = result->getNumber<uint16_t>("protection_time");
	
	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		const time_t skullSeconds = result->getNumber<time_t>("skulltime") - time(nullptr);
		if (skullSeconds > 0) {
			// ensure that we round up the number of ticks
			player->skullTicks = (skullSeconds + 2);

			uint16_t skull = result->getNumber<uint16_t>("skull");
			if (skull == SKULL_RED) {
				player->skull = SKULL_RED;
			} else if (skull == SKULL_BLACK) {
				player->skull = SKULL_BLACK;
			}
		}
	}

	player->loginPosition.x = result->getNumber<uint16_t>("posx");
	player->loginPosition.y = result->getNumber<uint16_t>("posy");
	player->loginPosition.z = result->getNumber<uint16_t>("posz");

	player->lastLoginSaved = result->getNumber<time_t>("lastlogin");
	player->onlineTimeAtLogin = result->getNumber<uint64_t>("onlinetime");
	player->onlineTimeSessionStart = 0;
	player->lastLogout = result->getNumber<time_t>("lastlogout");

	player->offlineTrainingTime = result->getNumber<int32_t>("offlinetraining_time") * 1000;
	player->offlineTrainingSkill = result->getNumber<int32_t>("offlinetraining_skill");

	player->setTokenProtected(result->getNumber<uint8_t>("token_protected") != 0);
	player->setTokenHash(result->getString("token_hash"));

	const uint32_t townId = result->getNumber<uint32_t>("town_id");
	auto town = g_game.map.towns.getSharedTown(townId);
	if (!town) {
		LOG_WARN(fmt::format("[Warning - IOLoginData::loadPlayer] {} has Town ID {} which doesn't exist; using Town ID 1", player->name, townId));
		town = g_game.map.towns.getSharedTown(1);
		if (!town) {
			LOG_ERROR("[Error - IOLoginData::loadPlayer] Town ID 1 doesn't exist");
			return false;
		}

		// Also reset the login position so the player is sent to Town 1's temple.
		player->loginPosition = town->getTemplePosition();
	}

	player->town = std::move(town);

	const Position& loginPos = player->loginPosition;
	if (loginPos.x == 0 && loginPos.y == 0 && loginPos.z == 0) {
		player->loginPosition = player->getTemplePosition();
	}

	player->staminaMinutes = result->getNumber<uint16_t>("stamina");
	player->setXpBoostPercent(result->getNumber<uint16_t>("xpboost_value"));
	player->setXpBoostTime(result->getNumber<uint16_t>("xpboost_stamina"));

	static const std::string skillNames[] = {"skill_fist", "skill_club",      "skill_sword",  "skill_axe",
	                                         "skill_dist", "skill_shielding", "skill_fishing"};
	static const std::string skillNameTries[] = {"skill_fist_tries",   "skill_club_tries", "skill_sword_tries",
	                                             "skill_axe_tries",    "skill_dist_tries", "skill_shielding_tries",
	                                             "skill_fishing_tries"};
	static constexpr size_t size = sizeof(skillNames) / sizeof(std::string);
	for (uint8_t i = 0; i < size; ++i) {
		uint16_t skillLevel = result->getNumber<uint16_t>(skillNames[i]);
		uint64_t skillTries = result->getNumber<uint64_t>(skillNameTries[i]);
		uint64_t nextSkillTries = player->vocation->getReqSkillTries(static_cast<skills_t>(i), skillLevel + 1);
		if (skillTries > nextSkillTries) {
			skillTries = 0;
		}

		player->skills[i].level = skillLevel;
		player->skills[i].tries = skillTries;

		player->skills[i].percent = Player::getBasisPointLevel(skillTries, nextSkillTries) / 100;
	}
	player->refreshLoyalty(false);

	if (!deferWorldData) {
		loadPlayerGuild(player);
	}

	if ((result = db.storeQuery(fmt::format("SELECT `player_id`, `name` FROM `player_spells` WHERE `player_id` = {:d}",
	                                        player->getGUID())))) {
		do {
			player->learnedInstantSpellList.emplace_front(result->getString("name"));
		} while (result->next());
	}

	struct ItemMapGuard {
		ItemMap& itemMap;

		~ItemMapGuard()
		{
			for (auto& entry : itemMap) {
				entry.second.first.reset();
			}
		}
	};

	const auto transferLoadedItem = [](Cylinder* cylinder, std::shared_ptr<Item>& item) {
		if (!cylinder || !item) {
			return false;
		}

		Item* rawItem = item.get();
		cylinder->internalAddThing(rawItem);
		if (rawItem->getParent() != cylinder || cylinder->getThingIndex(rawItem) == -1) {
			return false;
		}

		item.reset();
		return true;
	};

	const auto transferLoadedItemAt = [](Cylinder* cylinder, uint32_t index, std::shared_ptr<Item>& item) {
		if (!cylinder || !item) {
			return false;
		}

		Item* rawItem = item.get();
		cylinder->internalAddThing(index, rawItem);
		if (rawItem->getParent() != cylinder || cylinder->getThingIndex(rawItem) == -1) {
			return false;
		}

		item.reset();
		return true;
	};

	// load inventory items
	{
		ItemMap itemMap;
		[[maybe_unused]] ItemMapGuard itemMapGuard{itemMap};

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_items` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
		         player->getGUID())))) {
			loadItems(itemMap, result);

			for (ItemMap::reverse_iterator it = itemMap.rbegin(), end = itemMap.rend(); it != end; ++it) {
				auto item = std::move(it->second.first);
				if (!item) {
					continue;
				}

				Item* rawItem = item.get();
				int32_t pid = it->second.second;
				if (pid >= CONST_SLOT_FIRST && pid <= CONST_SLOT_LAST) {
					if (transferLoadedItemAt(player, pid, item)) {
						player->postAddNotification(rawItem, nullptr, pid);
					}
					continue;
				}

				ItemMap::const_iterator parentIt = itemMap.find(pid);
				if (parentIt == itemMap.end() || !parentIt->second.first) {
					continue;
				}

				Container* container = parentIt->second.first->getContainer();
				transferLoadedItem(container, item);
			}
		}
	}


	// load depot items
	{
		ItemMap itemMap;
		[[maybe_unused]] ItemMapGuard itemMapGuard{itemMap};

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_depotitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
		         player->getGUID())))) {
			loadItems(itemMap, result);

			for (ItemMap::reverse_iterator it = itemMap.rbegin(), end = itemMap.rend(); it != end; ++it) {
				auto item = std::move(it->second.first);
				if (!item || (item->getID() >= ITEM_DEPOT_BOX_1 && item->getID() <= ITEM_DEPOT_BOX_17)) {
					continue;
				}

				int32_t pid = it->second.second;
				if (pid >= 0 && pid < 100) {
					transferLoadedItem(player->getDepotChest(pid, true), item);
					continue;
				}

				if (pid < 0) {
					int32_t depotTownId = ((-pid) - 1) / 20;
					int32_t boxIndex = ((-pid) - 1) % 20;
					if (boxIndex >= 0 && boxIndex < 17) {
						DepotChest* chest = player->getDepotChest(depotTownId, true);
						for (const auto& boxItem : chest->getItemList()) {
							if (boxItem->getID() == static_cast<uint16_t>(ITEM_DEPOT_BOX_1 + boxIndex)) {
								transferLoadedItem(boxItem->getContainer(), item);
								break;
							}
						}
					}
					continue;
				}

				ItemMap::const_iterator parentIt = itemMap.find(pid);
				if (parentIt == itemMap.end() || !parentIt->second.first) {
					continue;
				}

				Container* container = parentIt->second.first->getContainer();
				transferLoadedItem(container, item);
			}
		}
	}

	// load inbox items
	{
		ItemMap itemMap;
		[[maybe_unused]] ItemMapGuard itemMapGuard{itemMap};

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_inboxitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
		         player->getGUID())))) {
			loadItems(itemMap, result);

			for (ItemMap::reverse_iterator it = itemMap.rbegin(), end = itemMap.rend(); it != end; ++it) {
				auto item = std::move(it->second.first);
				if (!item) {
					continue;
				}

				int32_t pid = it->second.second;
				if (pid >= 0 && pid < 100) {
					DepotLocker* depotLocker = player->getDepotLocker(pid);
					if (!depotLocker) {
						continue;
					}

					Item* inbox = nullptr;
					for (const auto& depotItem : depotLocker->getItemList()) {
						if (depotItem->getID() == ITEM_INBOX) {
							inbox = depotItem.get();
							break;
						}
					}

					Container* inboxContainer = inbox ? inbox->getContainer() : nullptr;
					transferLoadedItem(inboxContainer, item);
					continue;
				}

				ItemMap::const_iterator parentIt = itemMap.find(pid);
				if (parentIt == itemMap.end() || !parentIt->second.first) {
					continue;
				}

				Container* container = parentIt->second.first->getContainer();
				transferLoadedItem(container, item);
			}
		}
	}

	// load store inbox items
	{
		ItemMap itemMap;
		[[maybe_unused]] ItemMapGuard itemMapGuard{itemMap};

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `pid`, `sid`, `itemtype`, `count`, `attributes` FROM `player_storeinboxitems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
		         player->getGUID())))) {
			loadItems(itemMap, result);

			for (ItemMap::reverse_iterator it = itemMap.rbegin(), end = itemMap.rend(); it != end; ++it) {
				auto item = std::move(it->second.first);
				if (!item) {
					continue;
				}

				int32_t pid = it->second.second;
				if (pid >= 0 && pid < 100) {
					transferLoadedItem(player->getStoreInbox(), item);
					continue;
				}

				ItemMap::const_iterator parentIt = itemMap.find(pid);
				if (parentIt == itemMap.end() || !parentIt->second.first) {
					continue;
				}

				Container* container = parentIt->second.first->getContainer();
				transferLoadedItem(container, item);
			}
		}
	}

	// Load reward items
	{
		ItemMap itemMap;
		[[maybe_unused]] ItemMapGuard itemMapGuard{itemMap};

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `sid`, `pid`, `itemtype`, `count`, `attributes` FROM `player_rewarditems` WHERE `player_id` = {:d} ORDER BY `sid` DESC",
		         player->getGUID())))) {
			loadItems(itemMap, result);

			std::unordered_map<int64_t, std::shared_ptr<Item>> rewardContainers;

			time_t now = std::time(nullptr);
			int expireDays = ConfigManager::getInteger(ConfigManager::REWARD_CHEST_EXPIRE_DAYS);
			time_t expire_cutoff = now - (static_cast<time_t>(expireDays) * 24 * 60 * 60);

			for (ItemMap::reverse_iterator it = itemMap.rbegin(), end = itemMap.rend(); it != end; ++it) {
				auto item = std::move(it->second.first);
				if (!item) {
					continue;
				}

				int64_t rewardDate = item->getIntAttr(ITEM_ATTRIBUTE_DATE);
				if (rewardDate < static_cast<int64_t>(expire_cutoff)) {
					continue;
				}

				Container* container = nullptr;
				auto rewardContainerIt = rewardContainers.find(rewardDate);
				if (rewardContainerIt != rewardContainers.end()) {
					container = rewardContainerIt->second->getContainer();
				} else {
					auto containerItem = Item::CreateItem(ITEM_REWARD_CONTAINER);
					if (!containerItem) {
						continue;
					}

					container = containerItem->getContainer();
					if (!container) {
						continue;
					}

					container->setIntAttr(ITEM_ATTRIBUTE_DATE, rewardDate);
					container->setIntAttr(ITEM_ATTRIBUTE_REWARDID, item->getIntAttr(ITEM_ATTRIBUTE_REWARDID));
					rewardContainers.emplace(rewardDate, std::move(containerItem));
				}

				transferLoadedItem(container, item);
			}

			for (auto& [rewardDate, containerItem] : rewardContainers) {
				(void)rewardDate;
				transferLoadedItem(&player->getRewardChest(), containerItem);
			}
		}
	}

	// load auto loot config
	if (!loadAutoLootConfig(player)) {
		return false;
	}

	// load storage map
	if ((result = db.storeQuery(
	         fmt::format("SELECT `key`, `value` FROM `player_storage` WHERE `player_id` = {:d}", player->getGUID())))) {
		do {
			player->loadStorageValue(result->getNumber<uint32_t>("key"), result->getNumber<int64_t>("value"));
		} while (result->next());
	}

	// Bestiary and Bosstiary kills stay in the Player object while online. This mirrors
	// the Crystal design and keeps database reads out of the creature death pipeline.
	if (ConfigManager::getBoolean(ConfigManager::BESTIARY_SYSTEM_ENABLED)) {
		if ((result = db.storeQuery(fmt::format(
		         "SELECT `raceid`, `kills` FROM `player_bestiary_kills` WHERE `player_id` = {:d}", player->getGUID())))) {
			do {
				player->setBestiaryKillCount(result->getNumber<uint16_t>("raceid"), result->getNumber<uint32_t>("kills"));
			} while (result->next());
		}
		player->clearBestiaryDirty();

		if ((result = db.storeQuery(fmt::format(
		         "SELECT `points` FROM `player_bosstiary` WHERE `player_id` = {:d}", player->getGUID())))) {
			player->bosstiaryPoints = result->getNumber<uint32_t>("points");
		}
	}

	// load vip list
	if ((result = db.storeQuery(fmt::format("SELECT `player_id` FROM `account_viplist` WHERE `account_id` = {:d}{:s}",
	                                        player->getAccount(), worldFilter())))) {
		do {
			player->addVIPInternal(result->getNumber<uint32_t>("player_id"));
		} while (result->next());
	}

	// load outfits & addons
	if ((result = db.storeQuery(fmt::format(
	         "SELECT `outfit_id`, `addons` FROM `player_outfits` WHERE `player_id` = {:d}", player->getGUID())))) {
		do {
			player->addOutfit(result->getNumber<uint16_t>("outfit_id"),
			                  static_cast<uint8_t>(result->getNumber<uint16_t>("addons")));
		} while (result->next());
	}

	// load mounts
	if ((result = db.storeQuery(
	         fmt::format("SELECT `mount_id` FROM `player_mounts` WHERE `player_id` = {:d}", player->getGUID())))) {
		do {
			player->tameMount(result->getNumber<uint16_t>("mount_id"));
		} while (result->next());
	}

	player->updateBaseSpeed();
	player->updateInventoryWeight();
	player->updateItemsLight(true);

	player->setLoading(false);
	return true;
}

void IOLoginData::collectInboxItems(const Player* player, ItemBlockList& itemList)
{
	// Each town locker holds one inbox, and its contents are keyed by that locker's depot id so
	// the loader can put them back under the right town.
	//
	// There is deliberately no item cap here. The rows produced replace everything previously
	// stored for this player, and the inbox legitimately receives whole houses at once through
	// House::transferToDepot, which moves items with FLAG_NOLIMIT. Truncating here silently
	// destroyed anything past the limit. How many entries a client can display is a separate
	// concern, handled by container pagination in the protocol.
	for (const auto& [depotId, locker] : player->depotLockerMap) {
		if (!locker) {
			continue;
		}

		for (const auto& item : locker->getItemList()) {
			if (!item || item->getID() != ITEM_INBOX) {
				continue;
			}

			const Container* inbox = item->getContainer();
			if (!inbox) {
				continue;
			}

			for (const auto& subItem : inbox->getItemList()) {
				if (subItem) {
					itemList.emplace_back(static_cast<int32_t>(depotId), subItem.get());
				}
			}
		}
	}
}

bool IOLoginData::saveItems(const Player* player, const ItemBlockList& itemList, DBInsert& query_insert,
                            PropWriteStream& propWriteStream)
{
	using ContainerBlock = std::pair<Container*, int32_t>;
	std::vector<ContainerBlock> containers;
	containers.reserve(32);

	int32_t runningId = 100;

	Database& db = Database::getInstance();
	for (const auto& it : itemList) {
		int32_t pid = it.first;
		Item* item = it.second;
		++runningId;

		propWriteStream.clear();
		item->serializeAttr(propWriteStream);

		if (!query_insert.addRow(fmt::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), pid, runningId,
		                                     item->getID(), item->getSubType(),
		                                     db.escapeString(propWriteStream.getStream())))) {
			return false;
		}

		if (Container* container = item->getContainer()) {
			containers.emplace_back(container, runningId);
		}
	}

	for (size_t i = 0; i < containers.size(); i++) {
		const ContainerBlock& cb = containers[i];
		Container* container = cb.first;
		int32_t parentId = cb.second;

		for (const auto& item : container->getItemList()) {
			++runningId;

			Container* subContainer = item->getContainer();
			if (subContainer) {
				containers.emplace_back(subContainer, runningId);
			}

			propWriteStream.clear();
			item->serializeAttr(propWriteStream);

			if (!query_insert.addRow(fmt::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", player->getGUID(), parentId,
			                                     runningId, item->getID(), item->getSubType(),
			                                     db.escapeString(propWriteStream.getStream())))) {
				return false;
			}
		}
	}

	return query_insert.execute();
}

bool IOLoginData::addRewardItems(uint32_t playerId, const ItemBlockList& itemList, DBInsert& query_insert, PropWriteStream& propWriteStream)
{
    using ContainerBlock = std::pair<Container*, int32_t>;
    std::list<ContainerBlock> queue;
    Database& db = Database::getInstance();
    if (!db.executeQuery(fmt::format("DELETE FROM `player_rewarditems` WHERE `player_id` = {:d}", playerId))) {
        return false;
    }

    int32_t runningId = 1;
    int32_t pidCounter = 1;
    int32_t parentPid = pidCounter;
    for (const auto& it : itemList) {
        Item* item = it.second;
        propWriteStream.clear();
        item->serializeAttr(propWriteStream);

        if (!query_insert.addRow(fmt::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", 
            playerId, parentPid, runningId, item->getID(), item->getSubType(), db.escapeString(propWriteStream.getStream())))) {
            return false;
        }

        if (Container* container = item->getContainer()) {
            queue.emplace_back(container, runningId);
        }
        ++runningId; // Always increment SID upwards
    }
    while (!queue.empty()) {
        const ContainerBlock& cb = queue.front();
        Container* container = cb.first;
        int32_t parentId = cb.second;
        queue.pop_front();
        for (const auto& item : container->getItemList()) {
            propWriteStream.clear();
            item->serializeAttr(propWriteStream);

            if (!query_insert.addRow(fmt::format("{:d}, {:d}, {:d}, {:d}, {:d}, {:s}", 
                playerId, parentId, runningId, item->getID(), item->getSubType(), db.escapeString(propWriteStream.getStream())))) {
                return false;
            }
            Container* subContainer = item->getContainer();
            if (subContainer) {
                queue.emplace_back(subContainer, runningId);
            }
            ++runningId; // Always increment SID upwards
        }
    }
    return query_insert.execute();
}

std::optional<IOLoginData::PlayerSaveSnapshot> IOLoginData::buildPlayerSave(Player* player)
{
	if (!player || Stash::isMutating(*player)) {
		return std::nullopt;
	}

	const Player::StorageDirtySnapshot storageSnapshot = player->getStorageDirtySnapshot();
	const Player::BestiaryDirtySnapshot bestiarySnapshot =
	    ConfigManager::getBoolean(ConfigManager::BESTIARY_SYSTEM_ENABLED)
	        ? player->getBestiaryDirtySnapshot()
	        : Player::BestiaryDirtySnapshot{};
	std::vector<std::string> queries;
	(void)Database::takeEscapeFailure();
	try {
		QueryCaptureScope capture{queries};
		if (!savePlayerQueries(player, bestiarySnapshot) || !Stash::captureSave(*player)) {
			return std::nullopt;
		}
	} catch (const std::exception& e) {
		LOG_ERROR(fmt::format("[IOLoginData::buildPlayerSave] Exception: {}", e.what()));
		return std::nullopt;
	}
	if (Database::takeEscapeFailure()) {
		// A value became '' (no connection, charset not known to be safe): this snapshot
		// would erase data (item attributes, names) when applied. Never hand it on.
		LOG_ERROR(fmt::format("[IOLoginData::buildPlayerSave] guid={} snapshot refused: a value could not be escaped",
		                      player->getGUID()));
		return std::nullopt;
	}

	return PlayerSaveSnapshot{
		std::move(queries),
		storageSnapshot.snapshotId,
		storageSnapshot.modifiedKeys,
		storageSnapshot.removedKeys,
		bestiarySnapshot.snapshotId,
		bestiarySnapshot.modifiedRaceIds,
		{}, // walClearQuery and walHeader are assigned when the SaveManager records this generation.
		player->supplyStashRevision,
		{}
	};
}

bool IOLoginData::flushPlayerSave(const PlayerSaveSnapshot& snapshot)
{
	return flushPlayerSaveChecked(snapshot) == FlushResult::Committed;
}

IOLoginData::FlushResult IOLoginData::flushPlayerSaveChecked(const PlayerSaveSnapshot& snapshot, uint32_t noWaitGuid)
{
	Database& db = Database::getInstance();
	for (uint8_t attempt = 0; attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS; ++attempt) {
		DBTransaction transaction;
		// READ COMMITTED: the snapshot's deletes (and the WAL clear) take no gap locks,
		// so this transaction cannot stall a WAL insert of another player.
		if (!transaction.begin(true)) {
			return FlushResult::Failed;
		}
		if (noWaitGuid != 0) {
			// Take the player's row first, without waiting: the dispatcher must
			// never sit behind another transaction's lock on it.
			Database::QuietLockBusyScope quiet;
			if (!db.executeQuery(fmt::format("SELECT `id` FROM `players` WHERE `id`={} FOR UPDATE NOWAIT", noWaitGuid))) {
				const bool busy = db.lastQueryWasLockBusy();
				if (!transaction.rollback()) {
					return FlushResult::Indeterminate;
				}
				return busy ? FlushResult::Busy : FlushResult::Failed;
			}
		}
		bool executed = true;
		for (const auto& query : snapshot.queries) {
			if (!db.executeQuery(query)) {
				executed = false;
				break;
			}
		}
		if (executed && !snapshot.walClearQuery.empty()) {
			executed = db.executeQuery(snapshot.walClearQuery);
		}
		if (!executed) {
			const bool retryable = db.lastQueryWasDeadlock();
			if (!transaction.rollback()) {
				return FlushResult::Indeterminate;
			}
			if (retryable && attempt + 1 < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
				continue;
			}
			return FlushResult::Failed;
		}
		// Never retry a lost COMMIT acknowledgement on the worker.
		if (transaction.commit()) {
			return FlushResult::Committed;
		}
		return db.lastFailureIndeterminate() ? FlushResult::Indeterminate : FlushResult::Failed;
	}
	return FlushResult::Failed;
}

bool IOLoginData::savePlayer(Player* player)
{
	auto queries = buildPlayerSave(player);
	if (!queries) {
		return false;
	}

	const bool success = flushPlayerSave(*queries);
	if (success) {
		player->acknowledgeStorageDirty(Player::StorageDirtySnapshot{
			queries->storageSnapshotId,
			queries->snapshotModifiedKeys,
			queries->snapshotRemovedKeys
		});
		player->acknowledgeBestiaryDirty(Player::BestiaryDirtySnapshot{
			queries->bestiarySnapshotId,
			queries->snapshotModifiedBestiaryRaceIds
		});
		Stash::acknowledgeSaved(*player, queries->supplyStashRevision);
	}
	return success;
}

bool IOLoginData::savePlayerQueries(Player* player, const Player::BestiaryDirtySnapshot& bestiarySnapshot)
{
	AutoStat stat("savePlayer", "full");

	if (player->isDead()) {
		player->changeHealth(1);
	}

	Database& db = Database::getInstance();

	if (!player->getSaveFlag()) {
		return db.executeQuery(fmt::format("UPDATE `players` SET `lastlogin` = {:d}, `lastip` = {:d} WHERE `id` = {:d}{:s}",
		                                   player->lastLoginSaved, player->lastIP, player->getGUID(), worldFilter()));
	}

	// serialize conditions
	PropWriteStream propWriteStream;
	for (const auto& condition : player->conditions) {
		if (condition->isPersistent() || condition->isConstant()) {
			condition->serialize(propWriteStream);
			propWriteStream.write<uint8_t>(CONDITIONATTR_END);
		}
	}

	// First, an UPDATE query to write the player itself
	std::ostringstream query;
	query << "UPDATE `players` SET ";
	query << "`level` = " << player->level << ',';
	query << "`reset` = " << player->getResetCount() << ',';
	query << "`group_id` = " << player->group->id << ',';
	query << "`vocation` = " << player->getVocationId() << ',';
	query << "`health` = " << player->health << ',';
	query << "`healthmax` = " << player->healthMax << ',';
	query << "`experience` = " << player->experience << ',';
	query << "`lookbody` = " << static_cast<uint32_t>(player->defaultOutfit.lookBody) << ',';
	query << "`lookfeet` = " << static_cast<uint32_t>(player->defaultOutfit.lookFeet) << ',';
	query << "`lookhead` = " << static_cast<uint32_t>(player->defaultOutfit.lookHead) << ',';
	query << "`looklegs` = " << static_cast<uint32_t>(player->defaultOutfit.lookLegs) << ',';
	query << "`looktype` = " << player->defaultOutfit.lookType << ',';
	query << "`lookaddons` = " << static_cast<uint32_t>(player->defaultOutfit.lookAddons) << ',';
	query << "`lookmount` = " << player->defaultOutfit.lookMount << ',';
	query << "`currentmount` = " << static_cast<uint16_t>(player->currentMount) << ',';
	query << "`randomizemount` = " << player->randomizeMount << ",";
	query << "`maglevel` = " << player->magLevel << ',';
	query << "`mana` = " << player->mana << ',';
	query << "`manamax` = " << player->manaMax << ',';
	query << "`manaspent` = " << player->manaSpent << ',';
	query << "`soul` = " << static_cast<uint16_t>(player->soul) << ',';
	query << "`town_id` = " << player->town->getID() << ',';

	const Position& loginPosition = player->getLoginPosition();
	query << "`posx` = " << loginPosition.getX() << ',';
	query << "`posy` = " << loginPosition.getY() << ',';
	query << "`posz` = " << loginPosition.getZ() << ',';

	query << "`cap` = " << (player->capacity / 100) << ',';
	query << "`sex` = " << static_cast<uint16_t>(player->sex) << ',';

	if (player->lastLoginSaved != 0) {
		query << "`lastlogin` = " << player->lastLoginSaved << ',';
	}

	if (player->lastIP != 0) {
		query << "`lastip` = " << player->lastIP << ",";
	}

	query << "`conditions` = " << db.escapeString(propWriteStream.getStream()) << ',';

	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		int64_t skullTime = 0;

		if (player->skullTicks > 0) {
			skullTime = time(nullptr) + player->skullTicks;
		}
		query << "`skulltime` = " << skullTime << ',';

		Skulls_t skull = SKULL_NONE;
		if (player->skull == SKULL_RED) {
			skull = SKULL_RED;
		} else if (player->skull == SKULL_BLACK) {
			skull = SKULL_BLACK;
		}
		query << "`skull` = " << static_cast<int64_t>(skull) << ',';
	}

	query << "`lastlogout` = " << player->getLastLogout() << ',';
	query << "`balance` = " << player->bankBalance << ',';
	query << "`bonus_rerolls` = " << player->preyWildcards << ',';
	query << "`charmpoints` = " << player->bestiaryCharmPoints << ',';
	query << "`task_hunting_points` = " << player->taskHuntingPoints << ',';
	query << "`bounty_points` = " << player->bountyPoints << ',';
	query << "`soulseals_points` = " << player->soulsealsPoints << ',';
	query << "`has_weekly_expansion` = " << (player->m_hasWeeklyExpansion ? 1 : 0) << ',';
	query << "`xpboost_value` = " << player->getXpBoostPercent() << ',';
	query << "`xpboost_stamina` = " << player->getXpBoostTime() << ',';
	query << "`offlinetraining_time` = " << player->getOfflineTrainingTime() / 1000 << ',';
	query << "`offlinetraining_skill` = " << player->getOfflineTrainingSkill() << ',';
	query << "`stamina` = " << player->getStaminaMinutes() << ',';

	query << "`skill_fist` = " << player->skills[SKILL_FIST].level << ',';
	query << "`skill_fist_tries` = " << player->skills[SKILL_FIST].tries << ',';
	query << "`skill_club` = " << player->skills[SKILL_CLUB].level << ',';
	query << "`skill_club_tries` = " << player->skills[SKILL_CLUB].tries << ',';
	query << "`skill_sword` = " << player->skills[SKILL_SWORD].level << ',';
	query << "`skill_sword_tries` = " << player->skills[SKILL_SWORD].tries << ',';
	query << "`skill_axe` = " << player->skills[SKILL_AXE].level << ',';
	query << "`skill_axe_tries` = " << player->skills[SKILL_AXE].tries << ',';
	query << "`skill_dist` = " << player->skills[SKILL_DISTANCE].level << ',';
	query << "`skill_dist_tries` = " << player->skills[SKILL_DISTANCE].tries << ',';
	query << "`skill_shielding` = " << player->skills[SKILL_SHIELD].level << ',';
	query << "`skill_shielding_tries` = " << player->skills[SKILL_SHIELD].tries << ',';
	query << "`skill_fishing` = " << player->skills[SKILL_FISHING].level << ',';
	query << "`skill_fishing_tries` = " << player->skills[SKILL_FISHING].tries << ',';
	query << "`direction` = " << static_cast<uint16_t>(player->getDirection()) << ',';
	query << "`protection_time` = " << ConfigManager::getInteger(ConfigManager::PROTECTION_TIME) << ',';

	if (!player->isOffline()) {
		// A captured snapshot must be replayable without adding session time twice.
		query << "`onlinetime` = " << player->getOnlineTimeAt(time(nullptr)) << ',';
	}
	for (int i = 1; i <= 8; i++) {
		query << "`blessings" << i << "` = " << static_cast<uint16_t>(player->getBlessingCount(i)) << ',';
	}
	query << "`blessings` = " << static_cast<uint16_t>(0) << ',';
	query << "`token_protected` = " << (player->isTokenProtected() ? 1 : 0) << ',';
	query << "`token_hash` = " << db.escapeString(player->getTokenHash());
	query << " WHERE `id` = " << player->getGUID() << worldFilter();

	if (!db.executeQuery(query.str())) {
		return false;
	}

	// learned spells
	{
		AutoStat statSpells("savePlayer", "spells");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_spells` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert spellsQuery("INSERT INTO `player_spells` (`player_id`, `name` ) VALUES ");
		for (std::string_view spellName : player->learnedInstantSpellList) {
			if (!spellsQuery.addRow(fmt::format("{:d}, {:s}", player->getGUID(), db.escapeString(spellName)))) {
				return false;
			}
		}

		if (!spellsQuery.execute()) {
			return false;
		}
	}

	// item saving
	{
		AutoStat statItems("savePlayer", "items_inventory");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_items` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert itemsQuery(
		    "INSERT INTO `player_items` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");

		ItemBlockList itemList;
		for (int32_t slotId = CONST_SLOT_FIRST; slotId <= CONST_SLOT_LAST; ++slotId) {
			Item* item = player->inventory[slotId].get();
			if (item) {
				itemList.emplace_back(slotId, item);
			}
		}

		if (!saveItems(player, itemList, itemsQuery, propWriteStream)) {
			return false;
		}
	}

	// save depot items
	bool needsSave = false;

	for (const auto& it : player->depotLockerMap) {
		if (it.second->needsSave()) {
			needsSave = true;
			break;
		}
	}

	if (!needsSave) {
		for (const auto& it : player->depotChests) {
			if (it.second->needsSave()) {
				needsSave = true;
				break;
			}
		}
	}

	if (needsSave) {
		AutoStat statDepot("savePlayer", "items_depot");
		if (!db.executeQuery(
		        fmt::format("DELETE FROM `player_depotitems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert depotQuery(
		    "INSERT INTO `player_depotitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		ItemBlockList itemList;

		for (const auto& it : player->depotChests) {
			for (const auto& item : it.second->getItemList()) {
				if (item->getID() >= ITEM_DEPOT_BOX_1 && item->getID() <= ITEM_DEPOT_BOX_17) {
					if (Container* box = item->getContainer()) {
						int32_t boxIndex = item->getID() - ITEM_DEPOT_BOX_1;
						int32_t specialPid = -static_cast<int32_t>(it.first * 20 + boxIndex + 1);
						for (const auto& subItem : box->getItemList()) {
							itemList.emplace_back(specialPid, subItem.get());
						}
					}
					continue;
				}
				itemList.emplace_back(it.first, item.get());
			}
		}

		if (!saveItems(player, itemList, depotQuery, propWriteStream)) {
			return false;
		}
	}

	// save inbox items
	{
		AutoStat statInbox("savePlayer", "items_inbox");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_inboxitems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

	DBInsert inboxQuery(
		    "INSERT INTO `player_inboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		ItemBlockList itemList;
		collectInboxItems(player, itemList);

		if (!saveItems(player, itemList, inboxQuery, propWriteStream)) {
			return false;
		}
	}

	// save reward items
	{
		AutoStat statReward("savePlayer", "items_reward");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_rewarditems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert rewardQuery("INSERT INTO `player_rewarditems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		ItemBlockList itemList;

		int32_t pidCounter = 1;

		// Snapshot before iterating: Lua scripts fired during logout
		// (auto-loot, reward events) can modify the reward chest's
		// itemlist deque, invalidating the range-for end() iterator
		// and causing SIGSEGV (__for_end points to freed memory).
		const auto& rewardItems = player->getRewardChest().getItemList();
		const std::vector<std::shared_ptr<Item>> rewardSnapshot(rewardItems.begin(), rewardItems.end());

		for (const auto& item : rewardSnapshot) {
			if (Container* container = item->getContainer()) {
				int32_t currentPid = pidCounter++;
				// Snapshot inner container — same re-entrancy risk.
				const auto& subItems = container->getItemList();
				const std::vector<std::shared_ptr<Item>> subSnapshot(subItems.begin(), subItems.end());
				for (const auto& subItem : subSnapshot) {
					itemList.emplace_back(currentPid, subItem.get());
				}
			}
			else {
				itemList.emplace_back(0, item.get());
			}
		}

		if (!saveItems(player, itemList, rewardQuery, propWriteStream)) {
			return false;
		}
	}

	// save store inbox items
	{
		AutoStat statStoreInbox("savePlayer", "items_storeinbox");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_storeinboxitems` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert storeInboxQuery(
		    "INSERT INTO `player_storeinboxitems` (`player_id`, `pid`, `sid`, `itemtype`, `count`, `attributes`) VALUES ");
		ItemBlockList itemList;

		for (const auto& item : player->getStoreInbox()->getItemList()) {
			itemList.emplace_back(0, item.get());
		}

		if (!saveItems(player, itemList, storeInboxQuery, propWriteStream)) {
			return false;
		}
	}

	// save auto loot
	if (!saveAutoLootConfig(player)) {
		return false;
	}

	{
		AutoStat statStorage("savePlayer", "storage");
		if (player->hasStorageDirty()) {
			const uint32_t playerId = player->getGUID();
			const auto& removedStorageKeys = player->getRemovedStorageKeys();
			if (!removedStorageKeys.empty()) {
				std::ostringstream deleteQuery;
				deleteQuery << "DELETE FROM `player_storage` WHERE `player_id` = " << playerId << " AND `key` IN (";

				bool first = true;
				for (const uint32_t key : removedStorageKeys) {
					// Lunar Ascension Orbs are exclusively persisted via atomic SQL transactions
					// (Store purchase and Weapon Proficiency maximise). Never overwrite or delete
					// this key from asynchronous/periodic player save snapshots.
					if (key == STORAGE_LUNAR_ASCENSION_ORBS) {
						continue;
					}
					if (!first) {
						deleteQuery << ',';
					}
					first = false;
					deleteQuery << key;
				}
				deleteQuery << ')';

				if (!first && !db.executeQuery(deleteQuery.str())) {
					return false;
				}
			}

			const auto& modifiedStorageKeys = player->getModifiedStorageKeys();
			if (!modifiedStorageKeys.empty()) {
				DBInsert storageQuery("INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ");
				storageQuery.upsert(std::vector<std::string>{"value"});

				const auto& storageMap = player->getStorageMap();
				bool hasRows = false;
				for (const uint32_t key : modifiedStorageKeys) {
					if (key == STORAGE_LUNAR_ASCENSION_ORBS) {
						continue;
					}
					const auto it = storageMap.find(key);
					if (it == storageMap.end()) {
						continue;
					}

					if (!storageQuery.addRow(fmt::format("{:d}, {:d}, {:d}", playerId, key, it->second))) {
						return false;
					}
					hasRows = true;
				}

				if (hasRows && !storageQuery.execute()) {
					return false;
				}
			}
		}
	}

	// Persist the in-memory Bestiary map in the same captured player-save transaction.
	// No SQL is executed by onDeath/onKill.
	if (ConfigManager::getBoolean(ConfigManager::BESTIARY_SYSTEM_ENABLED)) {
		if (!bestiarySnapshot.modifiedRaceIds.empty()) {
			const auto& bestiaryKills = player->getBestiaryKillMap();
			DBInsert bestiaryQuery("INSERT INTO `player_bestiary_kills` (`player_id`, `raceid`, `kills`) VALUES ");
			bestiaryQuery.upsert(std::vector<std::string>{"kills"});
			for (const uint16_t raceId : bestiarySnapshot.modifiedRaceIds) {
				const auto killIt = bestiaryKills.find(raceId);
				if (killIt == bestiaryKills.end()) {
					continue;
				}
				if (!bestiaryQuery.addRow(fmt::format("{:d}, {:d}, {:d}", player->getGUID(), raceId, killIt->second))) {
					return false;
				}
			}
			if (!bestiaryQuery.execute()) {
				return false;
			}
		}

		if (!db.executeQuery(fmt::format(
		        "INSERT INTO `player_bosstiary` (`player_id`, `points`) VALUES ({:d}, {:d}) "
		        "ON DUPLICATE KEY UPDATE `points` = VALUES(`points`)",
		        player->getGUID(), player->bosstiaryPoints))) {
			return false;
		}
	}

	// save outfits & addons
	{
		AutoStat statOutfits("savePlayer", "outfits");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_outfits` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert outfitQuery("INSERT INTO `player_outfits` (`player_id`, `outfit_id`, `addons`) VALUES ");

		for (const auto& [lookType, addon] : player->outfits) {
			if (!outfitQuery.addRow(fmt::format("{:d}, {:d}, {:d}", player->getGUID(), lookType, addon))) {
				return false;
			}
		}

		if (!outfitQuery.execute()) {
			return false;
		}
	}

	// save mounts
	{
		AutoStat statMounts("savePlayer", "mounts");
		if (!db.executeQuery(fmt::format("DELETE FROM `player_mounts` WHERE `player_id` = {:d}", player->getGUID()))) {
			return false;
		}

		DBInsert mountQuery("INSERT INTO `player_mounts` (`player_id`, `mount_id`) VALUES ");

		for (const auto& it : player->mounts) {
			if (!mountQuery.addRow(fmt::format("{:d}, {:d}", player->getGUID(), it))) {
				return false;
			}
		}

		if (!mountQuery.execute()) {
			return false;
		}
	}

	return true;
}

bool IOLoginData::savePlayerDailyRewardStorages(Player* player)
{
	if (!player || player->getGUID() == 0) {
		return false;
	}

	static constexpr std::array<uint32_t, 6> DAILY_REWARD_STORAGE_KEYS = {
	    STORAGE_DAILY_REWARD_LAST_DAY,
	    STORAGE_DAILY_REWARD_INDEX,
	    STORAGE_DAILY_REWARD_STREAK,
	    STORAGE_DAILY_REWARD_JOKER_TOKENS,
	    STORAGE_DAILY_REWARD_INSTANT_TOKENS,
	    STORAGE_DAILY_REWARD_JOKER_MONTH,
	};

	const uint32_t playerId = player->getGUID();
	if (g_saveManager.hasFailedRecovery(playerId)) {
		return false;
	}
	if (g_saveManager.hasPendingPlayerSave(playerId)) {
		// Never write directly to player_storage or clear dirty flags while an older async save
		// is in flight: that worker could overwrite these rows with stale values.
		return !player->isOffline() && g_saveManager.savePlayer(player);
	}
	const Player::StorageDirtySnapshot storageSnapshot = player->getStorageDirtySnapshot();

	DBInsert storageQuery("INSERT INTO `player_storage` (`player_id`, `key`, `value`) VALUES ");
	storageQuery.upsert(std::vector<std::string>{"value"});

	for (const uint32_t key : DAILY_REWARD_STORAGE_KEYS) {
		const int64_t value = player->getStorageValue(key).value_or(0);
		if (!storageQuery.addRow(fmt::format("{:d}, {:d}, {:d}", playerId, key, value))) {
			return false;
		}
	}

	if (!storageQuery.execute()) {
		return false;
	}

	Player::StorageDirtySnapshot acknowledgedSnapshot;
	acknowledgedSnapshot.snapshotId = storageSnapshot.snapshotId;
	for (const uint32_t key : DAILY_REWARD_STORAGE_KEYS) {
		if (storageSnapshot.modifiedKeys.count(key)) {
			acknowledgedSnapshot.modifiedKeys.insert(key);
		}
		if (storageSnapshot.removedKeys.count(key)) {
			acknowledgedSnapshot.removedKeys.insert(key);
		}
	}
	player->acknowledgeStorageDirty(acknowledgedSnapshot);
	return true;
}

IOLoginData::LunarOrbConsumeResult IOLoginData::consumeLunarAscensionOrbForProficiency(
    uint32_t playerGuid, uint16_t itemId, uint32_t experience, std::string_view perks, std::string_view modifiers)
{
	LunarOrbConsumeResult outcome;
	if (playerGuid == 0 || itemId == 0) {
		return outcome;
	}

	Database& db = Database::getInstance();
	if (db.isInTransaction()) {
		LOG_ERROR("[IOLoginData::consumeLunarAscensionOrbForProficiency] Refused nested transaction.");
		return outcome;
	}

	const std::string escapedPerks = db.escapeString(perks);
	const std::string escapedModifiers = db.escapeString(modifiers);

	for (uint8_t attempt = 1; attempt <= DBTransaction::TRANSACTION_MAX_ATTEMPTS; ++attempt) {
		DBTransaction transaction;
		if (!transaction.begin()) {
			return outcome;
		}

		bool retryable = false;
		outcome = {};

		auto balanceRow = db.storeQuery(fmt::format(
		    "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d} FOR UPDATE",
		    playerGuid, STORAGE_LUNAR_ASCENSION_ORBS));
		if (!balanceRow && db.getLastErrno() != 0) {
			retryable = db.lastQueryWasDeadlock();
		} else {
			const int64_t currentBalance =
			    balanceRow ? std::max<int64_t>(0, balanceRow->getNumber<int64_t>("value")) : 0;
			outcome.balance = currentBalance;

			if (currentBalance < 1) {
				outcome.status = LunarOrbConsumeStatus::InsufficientOrbs;
			} else if (!db.executeQuery(fmt::format(
			               "UPDATE `player_storage` SET `value` = `value` - 1 "
			               "WHERE `player_id` = {:d} AND `key` = {:d} AND `value` >= 1",
			               playerGuid, STORAGE_LUNAR_ASCENSION_ORBS)) ||
			           db.getAffectedRows() != 1) {
				retryable = db.lastQueryWasDeadlock();
				if (!retryable && db.getLastErrno() == 0) {
					outcome.status = LunarOrbConsumeStatus::InsufficientOrbs;
					outcome.balance = 0;
				}
			} else if (!db.executeQuery(fmt::format(
			               "INSERT INTO `player_weapon_proficiency` "
			               "(`player_id`, `item_id`, `experience`, `perks`, `modifiers`) "
			               "VALUES ({:d}, {:d}, {:d}, {:s}, {:s}) "
			               "ON DUPLICATE KEY UPDATE `experience` = VALUES(`experience`), "
			               "`perks` = VALUES(`perks`), `modifiers` = VALUES(`modifiers`)",
			               playerGuid, itemId, experience, escapedPerks, escapedModifiers))) {
				retryable = db.lastQueryWasDeadlock();
			} else {
				if (transaction.commit()) {
					outcome.status = LunarOrbConsumeStatus::Committed;
					outcome.balance = currentBalance - 1;
					return outcome;
				}
				if (db.lastQueryWasDeadlock() && attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
					LOG_WARN(fmt::format(
					    "[IOLoginData::consumeLunarAscensionOrbForProficiency] Commit deadlock, retrying ({}/{})",
					    attempt, DBTransaction::TRANSACTION_MAX_ATTEMPTS));
					continue;
				}
				outcome.status = LunarOrbConsumeStatus::Indeterminate;
				return outcome;
			}
		}

		if (!transaction.rollback()) {
			outcome.status = LunarOrbConsumeStatus::Indeterminate;
			return outcome;
		}
		if (retryable && attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
			LOG_WARN(fmt::format(
			    "[IOLoginData::consumeLunarAscensionOrbForProficiency] Deadlock/lock timeout, retrying ({}/{})",
			    attempt, DBTransaction::TRANSACTION_MAX_ATTEMPTS));
			continue;
		}
		return outcome;
	}

	return outcome;
}

bool IOLoginData::loadAutoLootConfig(Player* player)
{
	Database& db = Database::getInstance();
	std::ostringstream query;
	query << "SELECT `config` FROM `player_autolootconfig` WHERE `player_id` = " << player->getGUID();
	if (DBResult_ptr result = db.storeQuery(query.str())) {
		unsigned long size;
		std::string_view config = result->getStream("config", size);
		PropStream propStream;
		propStream.init(config.data(), size);

		uint16_t itemListSize;
		if (!propStream.read<uint16_t>(itemListSize)) {
			return false;
		}

		uint16_t itemId;
		uint16_t backpackId;
		uint8_t enabled;
		for (int i = 0; i < itemListSize; i++) {
			if (!propStream.read<uint16_t>(itemId)) {
				return false;
			}

			if (!propStream.read<uint16_t>(backpackId)) {
				return false;
			}

			if (!propStream.read<uint8_t>(enabled)) {
				return false;
			}

			player->autolootConfig.itemList.insert(std::make_pair(itemId, std::make_pair(backpackId, enabled != 0)));
		}

		std::pair<std::string_view, bool> res = propStream.readString();
		if (!res.second) {
			return false;
		}
		std::string text(res.first);

		player->autolootConfig.text = text;

		uint8_t lootAnything;
		if (!propStream.read<uint8_t>(lootAnything)) {
			return false;
		}

		player->autolootConfig.lootAnything = lootAnything != 0;

		uint8_t goldEnabled;
		if (propStream.read<uint8_t>(goldEnabled)) {
			player->autolootConfig.goldEnabled = goldEnabled != 0;
		}

		uint8_t autoLootEnabled;
		if (propStream.read<uint8_t>(autoLootEnabled)) {
			player->autolootConfig.enabled = autoLootEnabled != 0;
		}
	}

	return true;
}

bool IOLoginData::saveAutoLootConfig(Player* player)
{
	Database& db = Database::getInstance();
	std::ostringstream query;
	query.str(std::string());
	query << "DELETE FROM `player_autolootconfig` WHERE `player_id` = " << player->getGUID();

	if (!db.executeQuery(query.str())) {
		return false;
	}

	query.str(std::string());
	query << "INSERT INTO `player_autolootconfig` (`player_id`, `config`) VALUES (";

	query << player->getGUID() << ',';

	PropWriteStream propWriteStream;
	propWriteStream.write<uint16_t>(player->autolootConfig.itemList.size());
	for (const auto& it : player->autolootConfig.itemList) {
		propWriteStream.write<uint16_t>(it.first);
		propWriteStream.write<uint16_t>(it.second.first);
		propWriteStream.write<uint8_t>(it.second.second);
	}
	propWriteStream.writeString(player->autolootConfig.text);
	propWriteStream.write<uint8_t>(player->autolootConfig.lootAnything);
	propWriteStream.write<uint8_t>(player->autolootConfig.goldEnabled);
	propWriteStream.write<uint8_t>(player->autolootConfig.enabled ? 1 : 0);

	std::string_view config = propWriteStream.getStream();
	query << db.escapeBlob(config.data(), config.size()) << ')';

	if (!db.executeQuery(query.str())) {
		return false;
	}

	return true;
}

std::string_view IOLoginData::getNameByGuid(uint32_t guid)
{
	DBResult_ptr result =
	    Database::getInstance().storeQuery(fmt::format("SELECT `name` FROM `players` WHERE `id` = {:d}{:s}", guid, worldFilter()));
	if (!result) {
		return {};
	}
	return result->getString("name");
}

uint32_t IOLoginData::getGuidByName(std::string_view name)
{
	Database& db = Database::getInstance();

	DBResult_ptr result =
	    db.storeQuery(fmt::format("SELECT `id` FROM `players` WHERE `name` = {:s}{:s}", db.escapeString(name), worldFilter()));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("id");
}

bool IOLoginData::getGuidByNameEx(uint32_t& guid, bool& specialVip, std::string& name)
{
	Database& db = Database::getInstance();

	DBResult_ptr result = db.storeQuery(fmt::format(
	    "SELECT `name`, `id`, `group_id`, `account_id` FROM `players` WHERE `name` = {:s}{:s}", db.escapeString(name), worldFilter()));
	if (!result) {
		return false;
	}

	name = result->getString("name");
	guid = result->getNumber<uint32_t>("id");
	Group* group = g_game.groups.getGroup(result->getNumber<uint16_t>("group_id"));

	uint64_t flags;
	if (group) {
		flags = group->flags;
	} else {
		flags = 0;
	}

	specialVip = (flags & PlayerFlag_SpecialVIP) != 0;
	return true;
}

bool IOLoginData::formatPlayerName(std::string& name)
{
	Database& db = Database::getInstance();

	DBResult_ptr result =
	    db.storeQuery(fmt::format("SELECT `name` FROM `players` WHERE `name` = {:s}{:s}", db.escapeString(name), worldFilter()));
	if (!result) {
		return false;
	}

	name = result->getString("name");
	return true;
}

void IOLoginData::loadItems(ItemMap& itemMap, DBResult_ptr result)
{
	do {
		uint32_t sid = result->getNumber<uint32_t>("sid");
		uint32_t pid = result->getNumber<uint32_t>("pid");
		uint16_t type = result->getNumber<uint16_t>("itemtype");
		uint16_t count = result->getNumber<uint16_t>("count");

		auto attr = result->getString("attributes");
		PropStream propStream;
		propStream.init(attr.data(), attr.size());

		auto item = Item::CreateItem(type, count);
		if (item) {
			if (!item->unserializeAttr(propStream)) {
				LOG_WARN("WARNING: Serialize error in IOLoginData::loadItems");
			}

			auto it = itemMap.find(sid);
			if (it != itemMap.end()) {
				LOG_WARN(fmt::format("WARNING: Duplicate sid {} found in IOLoginData::loadItems. Replacing earlier item.", sid));
			}

			itemMap[sid] = std::pair<std::shared_ptr<Item>, uint32_t>(std::move(item), pid);
		}
	} while (result->next());
}

void IOLoginData::cleanupItemMap(ItemMap& itemMap)
{
	for (auto& entry : itemMap) {
		auto& item = entry.second.first;
		if (!item || item->getParent() != nullptr) {
			continue;
		}

		item.reset();
	}
	itemMap.clear();
}

void IOLoginData::increaseBankBalance(uint32_t guid, uint64_t bankBalance)
{
	Database::getInstance().executeQuery(
	    fmt::format("UPDATE `players` SET `balance` = `balance` + {:d} WHERE `id` = {:d}{:s}", bankBalance, guid, worldFilter()));
}

bool IOLoginData::hasBiddedOnHouse(uint32_t guid_guild)
{
	Database& db = Database::getInstance();
	return db.storeQuery(fmt::format("SELECT `id` FROM `houses` WHERE `highest_bidder` = {:d}{:s} LIMIT 1", guid_guild, worldFilter())).get() !=
	       nullptr;
}

std::forward_list<VIPEntry> IOLoginData::getVIPEntries(uint32_t accountId)
{
	std::forward_list<VIPEntry> entries;

	DBResult_ptr result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT `v`.`player_id`, (SELECT `name` FROM `players` WHERE `id` = `v`.`player_id`{:s}) AS `name` FROM `account_viplist` `v` WHERE `v`.`account_id` = {:d}{:s}",
	    worldFilter(), accountId, worldFilter("v")));
	if (result) {
		do {
			entries.emplace_front(result->getNumber<uint32_t>("player_id"), result->getString("name"));
		} while (result->next());
	}
	return entries;
}

void IOLoginData::addVIPEntry(uint32_t accountId, uint32_t guid)
{
	Database& db = Database::getInstance();
	db.executeQuery(
	    fmt::format("INSERT INTO `account_viplist` (`account_id`, `player_id`{:s}) VALUES ({:d}, {:d}{:s})",
	                g_game.isMultiWorldEnabled() ? ", `world_id`" : "", accountId, guid,
	                g_game.isMultiWorldEnabled() ? fmt::format(", {:d}", g_game.getCurrentWorldId()) : ""));
}

void IOLoginData::removeVIPEntry(uint32_t accountId, uint32_t guid)
{
	Database::getInstance().executeQuery(
	    fmt::format("DELETE FROM `account_viplist` WHERE `account_id` = {:d} AND `player_id` = {:d}{:s}", accountId, guid, worldFilter()));
}

bool IOLoginData::updatePremiumTime(uint32_t accountId, time_t endTime)
{
	Loyalty::beforePremiumChange();
	return Database::getInstance().executeQuery(
	    fmt::format("UPDATE `accounts` SET `premium_ends_at` = {:d} WHERE `id` = {:d}", endTime, accountId));
}

uint64_t IOLoginData::getTibiaCoins(uint32_t accountId)
{
	DBResult_ptr result = Database::getInstance().storeQuery(
	    fmt::format("SELECT `tibia_coins` FROM `accounts` WHERE `id` = {:d}", accountId));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint64_t>("tibia_coins");
}

void IOLoginData::updateTibiaCoins(uint32_t accountId, uint64_t tibiaCoins)
{
	Database::getInstance().executeQuery(
	    fmt::format("UPDATE `accounts` SET `tibia_coins` = {:d} WHERE `id` = {:d}", tibiaCoins, accountId));
}

namespace {
// The HTTP registration service uses the same MariaDB connection lock. A busy
// registration can be retried without waiting on the game dispatcher.
class RegistrationLock
{
public:
	explicit RegistrationLock(Database& db) : db(db)
	{
		auto result = db.storeQuery("SELECT GET_LOCK('otc_account_registration', 0) AS acquired");
		acquired = result && result->getNumber<uint32_t>("acquired") == 1;
	}
	~RegistrationLock()
	{
		if (acquired) {
			db.storeQuery("SELECT RELEASE_LOCK('otc_account_registration')");
		}
	}
	bool acquired = false;
private:
	Database& db;
};
} // namespace

bool IOLoginData::setAccountEmail(uint32_t accountId, const std::string& email)
{
	if (accountId <= 1) {
		LOG_WARN("[Security] Blocked attempt to set email on protected account (account={}).", accountId);
		return false;
	}

	Database& db = Database::getInstance();
	RegistrationLock lock(db);
	if (!lock.acquired) {
		return false;
	}
	const auto matches = db.storeQuery(fmt::format("SELECT COUNT(*) AS used FROM `accounts` WHERE `id` <> {} AND {}",
	                                               accountId, accountIdentifierMatches(db, email)));
	if (!matches || matches->getNumber<uint32_t>("used") != 0) {
		return false;
	}
	// A reconnect loses the advisory lock. Verify ownership in the write itself.
	return db.executeQuery(fmt::format("UPDATE `accounts` SET `email` = {} WHERE `id` = {} "
	                                   "AND IS_USED_LOCK('otc_account_registration') = CONNECTION_ID()",
	                                   db.escapeString(email), accountId)) && db.getAffectedRows() == 1;
}

bool IOLoginData::accountEmailExists(std::string_view email)
{
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format(
	    "SELECT `id` FROM `accounts` WHERE `email` != '' AND `email` = {:s}", db.escapeString(email)));
	return result != nullptr;
}

bool IOLoginData::createAccount(const std::string& name, const std::string& password, uint32_t& accountId,
                                std::string_view email)
{
	Database& db = Database::getInstance();
	accountId = 0;
	RegistrationLock lock(db);
	if (!lock.acquired) {
		return false;
	}
	auto identifiers = accountIdentifierMatches(db, name);
	if (!email.empty()) {
		identifiers += " OR " + accountIdentifierMatches(db, email);
	}
	if (!db.executeQuery(fmt::format(
	        "INSERT INTO `accounts` (`name`, `password`, `type`, `premium_ends_at`, `email`, `creation`) "
	        "SELECT {}, {}, 1, 0, {}, {} FROM DUAL WHERE IS_USED_LOCK('otc_account_registration') = CONNECTION_ID() "
	        "AND NOT EXISTS (SELECT 1 FROM `accounts` WHERE {})",
	        db.escapeString(name), db.escapeString(transformToSHA1Hex(password)), db.escapeString(email), time(nullptr),
	        identifiers)) || db.getAffectedRows() != 1) {
		return false;
	}
	accountId = static_cast<uint32_t>(db.getLastInsertId());
	return accountId > 1;
}

bool IOLoginData::setPassword(uint32_t accountId, const std::string& newPassword)
{
	if (accountId <= 1) {
		LOG_WARN("[Security] Blocked attempt to change password on protected account (account={}).", accountId);
		return false;
	}

	Database& db = Database::getInstance();
	std::string hashedPassword = transformToSHA1Hex(newPassword);
	if (!db.executeQuery(fmt::format("UPDATE `accounts` SET `password` = {:s} WHERE `id` = {:d}",
	                                 db.escapeString(hashedPassword), accountId))) {
		return false;
	}
	// MariaDB also reports zero changed rows when the existing password already matches.
	return db.getAffectedRows() == 1 || db.storeQuery(fmt::format(
	    "SELECT 1 FROM `accounts` WHERE `id` = {} AND `password` = {}", accountId, db.escapeString(hashedPassword)));
}

bool IOLoginData::setRecoveryKey(uint32_t accountId, const std::string& recoveryKey)
{
	if (recoveryKey.empty()) {
		return false;
	}
	if (accountId <= 1) {
		LOG_WARN("[Security] Blocked attempt to set recovery key on protected account (account={}).", accountId);
		return false;
	}

	Database& db = Database::getInstance();
	const auto hashedKey = db.escapeString(transformToSHA1Hex(recoveryKey));
	if (!db.executeQuery(fmt::format(
	        "UPDATE `accounts` SET `recovery_key_hash` = {:s} WHERE `id` = {:d} AND `recovery_key_hash` IS NULL",
	        hashedKey, accountId))) {
		return false;
	}
	return db.getAffectedRows() == 1 || db.storeQuery(fmt::format(
	    "SELECT 1 FROM `accounts` WHERE `id` = {} AND `recovery_key_hash` = {}", accountId, hashedKey));
}

bool IOLoginData::resetPasswordWithRecoveryKey(uint32_t accountId, std::string_view verifiedHash, std::string_view password)
{
	if (accountId <= 1 || verifiedHash.size() != 40 || password.empty()) {
		return false;
	}
	Database& db = Database::getInstance();
	const auto hashedPassword = db.escapeString(transformToSHA1Hex(password));
	const auto recoveryHash = db.escapeString(verifiedHash);
	if (!db.executeQuery(fmt::format(
	        "UPDATE `accounts` SET `password` = {} WHERE `id` = {} AND `recovery_key_hash` = {}",
	        hashedPassword, accountId, recoveryHash))) {
		return false;
	}
	return db.getAffectedRows() == 1 || db.storeQuery(fmt::format(
	    "SELECT 1 FROM `accounts` WHERE `id` = {} AND `recovery_key_hash` = {} AND `password` = {}",
	    accountId, recoveryHash, hashedPassword));
}

IOLoginData::NewPlayerDefaults IOLoginData::getLocalNewPlayerDefaults()
{
	NewPlayerDefaults defaults;
	defaults.level = static_cast<uint16_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_LEVEL));
	defaults.magicLevel = static_cast<uint16_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_MAGIC_LEVEL));
	defaults.townId = static_cast<uint32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_TOWN_ID));
	defaults.posX = static_cast<int32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_SPAWN_POS_X));
	defaults.posY = static_cast<int32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_SPAWN_POS_Y));
	defaults.posZ = static_cast<int32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_SPAWN_POS_Z));
	defaults.health = static_cast<uint32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_HEALTH));
	defaults.mana = static_cast<uint32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_MANA));
	defaults.cap = static_cast<uint32_t>(ConfigManager::getInteger(ConfigManager::NEW_PLAYER_CAP));
	return defaults;
}

namespace {
constexpr std::string_view NEW_PLAYER_DEFAULTS_FORMAT = "v1";
std::string newPlayerDefaultsKey(uint16_t worldId) { return fmt::format("new_player_{:d}", worldId); }
} // namespace

bool IOLoginData::publishNewPlayerDefaults(uint16_t worldId)
{
	const auto d = getLocalNewPlayerDefaults();
	Database& db = Database::getInstance();
	return db.executeQuery(fmt::format(
	    "REPLACE INTO `server_config` (`config`, `value`) VALUES ({:s}, {:s})", db.escapeString(newPlayerDefaultsKey(worldId)),
	    db.escapeString(fmt::format("{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", NEW_PLAYER_DEFAULTS_FORMAT, d.level, d.magicLevel,
	                                d.townId, d.posX, d.posY, d.posZ, d.health, d.mana, d.cap))));
}

std::optional<IOLoginData::NewPlayerDefaults> IOLoginData::getNewPlayerDefaults(uint16_t worldId)
{
	Database& db = Database::getInstance();
	const auto result = db.storeQuery(fmt::format("SELECT `value` FROM `server_config` WHERE `config` = {:s}",
	                                              db.escapeString(newPlayerDefaultsKey(worldId))));
	if (!result) {
		return std::nullopt;
	}

	const std::string value{result->getString("value")};
	std::vector<int64_t> fields;
	size_t start = 0;
	bool first = true;
	while (start <= value.size()) {
		const size_t end = std::min(value.find('|', start), value.size());
		const std::string_view field{value.data() + start, end - start};
		if (first) {
			if (field != NEW_PLAYER_DEFAULTS_FORMAT) {
				return std::nullopt;
			}
			first = false;
		} else {
			int64_t number = 0;
			const auto [ptr, ec] = std::from_chars(field.data(), field.data() + field.size(), number);
			if (ec != std::errc{} || ptr != field.data() + field.size()) {
				return std::nullopt;
			}
			fields.push_back(number);
		}
		start = end + 1;
	}
	if (fields.size() != 9) {
		return std::nullopt;
	}

	const auto inRange = [](int64_t v, int64_t lo, int64_t hi) { return v >= lo && v <= hi; };
	if (!inRange(fields[0], 1, std::numeric_limits<uint16_t>::max()) ||
	    !inRange(fields[1], 0, std::numeric_limits<uint16_t>::max()) ||
	    !inRange(fields[2], 0, std::numeric_limits<uint32_t>::max()) ||
	    !inRange(fields[3], 0, std::numeric_limits<uint16_t>::max()) ||
	    !inRange(fields[4], 0, std::numeric_limits<uint16_t>::max()) || !inRange(fields[5], 0, MAP_MAX_LAYERS - 1) ||
	    !inRange(fields[6], 0, std::numeric_limits<uint32_t>::max()) ||
	    !inRange(fields[7], 0, std::numeric_limits<uint32_t>::max()) ||
	    !inRange(fields[8], 0, std::numeric_limits<uint32_t>::max())) {
		return std::nullopt;
	}

	NewPlayerDefaults defaults;
	defaults.level = static_cast<uint16_t>(fields[0]);
	defaults.magicLevel = static_cast<uint16_t>(fields[1]);
	defaults.townId = static_cast<uint32_t>(fields[2]);
	defaults.posX = static_cast<int32_t>(fields[3]);
	defaults.posY = static_cast<int32_t>(fields[4]);
	defaults.posZ = static_cast<int32_t>(fields[5]);
	defaults.health = static_cast<uint32_t>(fields[6]);
	defaults.mana = static_cast<uint32_t>(fields[7]);
	defaults.cap = static_cast<uint32_t>(fields[8]);
	return defaults;
}

bool IOLoginData::createPlayer(uint32_t accountId, const std::string& name, uint16_t vocationId, PlayerSex_t sex,
                               uint16_t worldId)
{
	if (accountId <= 1) {
		LOG_WARN("[Security] Blocked attempt to create character on protected account (account={}).", accountId);
		return false;
	}

	Database& db = Database::getInstance();

	// With multi-world the character may be created in a world other than the one
	// running this process (the Account Manager lives in one world and the player
	// picks another). worldId == 0 means the world of this process. Names are unique
	// per (name, world_id), so the existence check targets the chosen world.
	const uint16_t targetWorldId =
	    g_game.isMultiWorldEnabled() ? (worldId != 0 ? worldId : g_game.getCurrentWorldId()) : 0;

	if (caseInsensitiveEqual(name, "Account Manager")) {
		return false;
	}
	if (g_game.isMultiWorldEnabled()) {
		if (db.storeQuery(fmt::format("SELECT `id` FROM `players` WHERE `name` = {:s} AND `world_id` = {:d}",
		                              db.escapeString(name), targetWorldId)) ||
		    db.getLastErrno() != 0) {
			return false;
		}
	} else if (playerNameExists(name)) {
		return false;
	}

	// The starting town, position, level and stats of the world the character goes to:
	// another world's come from what it published at startup (its own config and map).
	std::optional<NewPlayerDefaults> defaults;
	if (g_game.isMultiWorldEnabled() && targetWorldId != g_game.getCurrentWorldId()) {
		defaults = getNewPlayerDefaults(targetWorldId);
		if (!defaults) {
			LOG_WARN("[World] World {} has not published its new character settings; start it once.", targetWorldId);
			return false;
		}
	} else {
		defaults = getLocalNewPlayerDefaults();
	}

	const uint16_t level = defaults->level;
	const uint16_t magicLevel = defaults->magicLevel;
	const uint32_t townId = defaults->townId;
	const int32_t posX = defaults->posX;
	const int32_t posY = defaults->posY;
	const int32_t posZ = defaults->posZ;
	if (posZ < 0 || posZ >= MAP_MAX_LAYERS) {
		LOG_ERROR("Invalid newPlayerSpawnPosZ: {}", posZ);
		return false;
	}

	uint64_t experience = Player::getExpForLevel(level);

	const uint32_t health = defaults->health;
	const uint32_t mana = defaults->mana;
	const uint32_t cap = defaults->cap;

	uint16_t lookType = (sex == PLAYERSEX_FEMALE) ? 136 : 128;

	std::ostringstream query;
	query << "INSERT INTO `players` (`name`, `group_id`, `account_id`, `level`, `vocation`, `health`, `healthmax`, `experience`, "
		  << "`lookbody`, `lookfeet`, `lookhead`, `looklegs`, `looktype`, `lookaddons`, `direction`, `maglevel`, `mana`, `manamax`, "
		  << "`manaspent`, `soul`, `town_id`, `posx`, `posy`, `posz`, `cap`, `sex`, `lastlogin`, `lastip`, `save`, `skull`, "
		  << "`skulltime`, `lastlogout`, `blessings`, `blessings1`, `blessings2`, `blessings3`, `blessings4`, `blessings5`, `blessings6`, `blessings7`, `blessings8`, `onlinetime`, `deletion`, `balance`, `offlinetraining_time`, `offlinetraining_skill`, "
		  << "`stamina`, `skill_fist`, `skill_fist_tries`, `skill_club`, `skill_club_tries`, `skill_sword`, `skill_sword_tries`, "
		  << "`skill_axe`, `skill_axe_tries`, `skill_dist`, `skill_dist_tries`, `skill_shielding`, `skill_shielding_tries`, "
		  << "`skill_fishing`, `skill_fishing_tries`";
	if (g_game.isMultiWorldEnabled()) {
		query << ", `world_id`";
	}
	query << ") VALUES (";

	query << db.escapeString(name) << ", 1, " << accountId << ", " << level << ", " << vocationId << ", "
		  << health << ", " << health << ", " << experience << ", 0, 0, 0, 0, " << lookType << ", 0, 2, " << magicLevel << ", "
		  << mana << ", " << mana << ", 0, 0, " << townId << ", " << posX << ", " << posY << ", " << posZ
		  << ", " << cap << ", " << static_cast<uint16_t>(sex) << ", 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 43200, -1, 2520, "
		  << "10, 0, 10, 0, 10, 0, 10, 0, 10, 0, 10, 0, 10, 0";
	if (g_game.isMultiWorldEnabled()) {
		query << ", " << targetWorldId;
	}
	query << ')';

	return db.executeQuery(query.str());
}

bool IOLoginData::deletePlayer(uint32_t playerId, uint32_t accountId, std::string_view expectedName)
{
	if (playerId <= 1 || accountId <= 1) {
		LOG_WARN("[Security] Blocked attempt to delete protected character (guid={}, account={}).", playerId,
		         accountId);
		return false;
	}

	if (g_game.isLoginPending(playerId) || g_game.getPlayerByGUID(playerId)) {
		return false;
	}
	if (getBoolean(ConfigManager::ALLOW_CLONES)) {
		for (const auto& online : g_game.getPlayers()) {
			if (online->getGUID() == playerId) {
				return false;
			}
		}
	}

	Database& db = Database::getInstance();
	// Another world keeps no players_online row for clones, so this process cannot tell
	// whether that world has the character online: refuse instead of guessing.
	if (g_game.isMultiWorldEnabled() && getBoolean(ConfigManager::ALLOW_CLONES)) {
		const auto world = db.storeQuery(fmt::format("SELECT `world_id` FROM `players` WHERE `id` = {:d}", playerId));
		if (!world || world->getNumber<uint16_t>("world_id") != g_game.getCurrentWorldId()) {
			return false;
		}
	}

	if (!db.executeQuery(fmt::format(
	        "UPDATE `players` SET `deletion` = {:d} "
	        "WHERE `id` = {:d} AND `account_id` = {:d} AND `deletion` = 0 AND `name` != 'Account Manager'{:s} "
	        "AND NOT EXISTS (SELECT 1 FROM `players_online` WHERE `players_online`.`player_id` = `players`.`id`) "
	        "AND NOT EXISTS (SELECT 1 FROM `character_auctions` "
	        "WHERE `character_auctions`.`player_id` = `players`.`id` AND `character_auctions`.`status` = {:d})",
	        static_cast<uint64_t>(time(nullptr) + 86400), playerId, accountId,
	        expectedName.empty() ? std::string{} : fmt::format(" AND `name` = {:s}", db.escapeString(expectedName)),
	        CharacterBazaar::AUCTION_STATUS_ACTIVE))) {
		return false;
	}

	return db.getAffectedRows() == 1;
}

bool IOLoginData::renameNamelockedPlayer(uint32_t playerId, uint32_t accountId, std::string_view newName)
{
	if (playerId <= 1 || accountId <= 1 || caseInsensitiveEqual(newName, "Account Manager")) {
		return false;
	}
	Database& db = Database::getInstance();
	return DBTransaction::executeWithinTransactionRollbackOnFailure([&] {
		return db.executeQuery(fmt::format(
		    "UPDATE `players` SET `name` = {} WHERE `id` = {} AND `account_id` = {} AND `deletion` = 0",
		    db.escapeString(newName), playerId, accountId)) && db.getAffectedRows() == 1 &&
		    db.executeQuery(fmt::format("DELETE FROM `player_namelocks` WHERE `player_id` = {}", playerId)) &&
		    db.getAffectedRows() == 1;
	});
}

uint32_t IOLoginData::countAccountCharacters(uint32_t accountId, uint16_t worldId)
{
	Database& db = Database::getInstance();
	const auto result = db.storeQuery(fmt::format(
	    "SELECT COUNT(*) AS `count` FROM `players` WHERE `account_id` = {:d} AND `deletion` = 0 "
	    "AND `name` != 'Account Manager'{:s}",
	    accountId, worldId != 0 ? fmt::format(" AND `world_id` = {:d}", worldId) : std::string{}));
	return result ? result->getNumber<uint32_t>("count") : std::numeric_limits<uint32_t>::max();
}

std::vector<std::string> IOLoginData::getPlayersByAccountId(uint32_t accountId)
{
	std::vector<std::string> players;
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `name` FROM `players` WHERE `account_id` = {:d} AND `deletion` = 0 AND `name` != 'Account Manager'{:s} ORDER BY `name` ASC", accountId, worldFilter()));
	if (result) {
		do {
			players.push_back(std::string{result->getString("name")});
		} while (result->next());
	}
	return players;
}

bool IOLoginData::playerNameExists(const std::string& name, uint16_t worldId)
{
	Database& db = Database::getInstance();
	const std::string world = worldId != 0 && g_game.isMultiWorldEnabled()
	                              ? fmt::format(" AND `world_id` = {:d}", worldId)
	                              : worldFilter();
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `id` FROM `players` WHERE `name` = {:s}{:s}", db.escapeString(name), world));
	return result != nullptr;
}

std::vector<std::pair<uint32_t, uint16_t>> IOLoginData::getAccountCharactersByName(uint32_t accountId,
                                                                                   std::string_view name,
                                                                                   bool everyWorld)
{
	std::vector<std::pair<uint32_t, uint16_t>> characters;
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format(
	    "SELECT `id`, `world_id` FROM `players` WHERE `account_id` = {:d} AND `name` = {:s}{:s} ORDER BY `world_id`",
	    accountId, db.escapeString(name), everyWorld ? std::string{} : worldFilter()));
	if (result) {
		do {
			characters.emplace_back(result->getNumber<uint32_t>("id"), result->getNumber<uint16_t>("world_id"));
		} while (result->next());
	}
	return characters;
}

bool IOLoginData::accountNameExists(const std::string& name)
{
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `id` FROM `accounts` WHERE `name` = {:s}", db.escapeString(name)));
	return result != nullptr;
}

std::optional<std::string> IOLoginData::resolveAccountNameByIdentifier(std::string_view identifier)
{
	Database& db = Database::getInstance();
	const auto lookup = lookupUniqueAccountId(db, identifier);
	if (lookup.outcome != UniqueAccountIdentifierLookup::Outcome::Unique) {
		return std::nullopt;
	}

	DBResult_ptr result =
	    db.storeQuery(fmt::format("SELECT `name` FROM `accounts` WHERE `id` = {:d}", lookup.accountId));
	if (!result) {
		return std::nullopt;
	}

	return std::string{result->getString("name")};
}

std::vector<std::pair<std::string, std::string>> IOLoginData::getCastList(const std::string& password)
{
	Database& db = Database::getInstance();
	std::vector<std::pair<std::string, std::string>> vec;
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `players`.`name`, `players`.`level`, `players`.`vocation`, `players_online`.`description` FROM `players` LEFT JOIN `players_online` ON `players`.`id` = `players_online`.`player_id` WHERE `players_online`.`broadcasting` = 1 AND `players_online`.`password` = {:s}{:s}{:s}", db.escapeString(password), worldFilter("players"), worldFilter("players_online")));
	if (result) {
		do {
			std::string description = std::string{result->getString("description")};
			if (description.empty()) {
				description = fmt::format("Lvl: {:d}, {:s}", result->getNumber<uint32_t>("level"), getVocationShortName(result->getNumber<uint8_t>("vocation")));
			}
			vec.emplace_back(std::string{result->getString("name")}, description);
		} while (result->next());
	}
	if (password.empty() && !vec.empty()) {
		vec.push_back(std::make_pair("--", "CAST WITH PASSWORDS)---"));
	}
	return vec;
}

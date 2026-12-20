// Copyright 2026 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "store/store_repository.h"

#include "database.h"
#include "enums.h"
#include "game.h"
#include "logger.h"

#include <algorithm>
#include <fmt/core.h>
#include <limits>

extern Game g_game;

StoreRepository& StoreRepository::getInstance()
{
	static StoreRepository instance;
	return instance;
}

std::vector<StoreHistoryEntry> StoreRepository::loadHistory(uint32_t accountId, size_t limit)
{
	std::vector<StoreHistoryEntry> history;
	if (accountId == 0 || limit == 0) {
		return history;
	}

	auto result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT `date`, `price`, `costSecond`, `title`, `count` FROM `shop_history` "
	    "WHERE `account` = {:d} ORDER BY `id` DESC LIMIT {:d}",
	    accountId, limit));
	if (!result) {
		return history;
	}

	do {
		StoreHistoryEntry entry;
		entry.date = result->getString("date");
		entry.price = result->getNumber<int64_t>("price");
		entry.costSecond = result->getNumber<int32_t>("costSecond");
		entry.title = result->getString("title");
		entry.count = static_cast<uint16_t>(std::clamp<int64_t>(
		    result->getNumber<int64_t>("count"), 0, std::numeric_limits<uint16_t>::max()));
		history.push_back(std::move(entry));
	} while (result->next());

	return history;
}

bool StoreRepository::addHistory(uint32_t accountId, uint32_t playerGuid,
                                 std::string_view title, int64_t price,
                                 uint16_t count, std::string_view target)
{
	if (accountId == 0) {
		return false;
	}

	Database& db = Database::getInstance();
	const std::string safeTitle = std::string(title).substr(0, 100);

	std::string targetSql = "NULL";
	if (!target.empty()) {
		targetSql = db.escapeString(std::string(target));
	}

	return db.executeQuery(fmt::format(
	    "INSERT INTO `shop_history` (`account`, `player`, `date`, `title`, `price`, `costSecond`, `count`, `target`) "
	    "VALUES ({:d}, {:d}, NOW(), {:s}, {:d}, 0, {:d}, {:s})",
	    accountId, playerGuid, db.escapeString(safeTitle), price, count, targetSql));
}

StoreRepository::LunarOrbPurchaseResult StoreRepository::purchaseLunarAscensionOrb(
    uint32_t accountId, uint32_t playerGuid, uint32_t price, int64_t orbAmount,
    int64_t maxBalance, std::string_view offerTitle)
{
	LunarOrbPurchaseResult outcome;
	if (accountId == 0 || playerGuid == 0 || price == 0 || orbAmount <= 0 || maxBalance < orbAmount) {
		return outcome;
	}

	Database& db = Database::getInstance();
	if (db.isInTransaction()) {
		LOG_ERROR("[StoreRepository::purchaseLunarAscensionOrb] Refused nested transaction.");
		return outcome;
	}

	const std::string safeTitle = std::string(offerTitle).substr(0, 100);
	const std::string escapedTitle = db.escapeString(safeTitle);
	const int64_t historyPrice = -static_cast<int64_t>(price);
	const uint16_t historyCount = static_cast<uint16_t>(std::clamp<int64_t>(
	    orbAmount, 1, std::numeric_limits<uint16_t>::max()));

	for (uint8_t attempt = 1; attempt <= DBTransaction::TRANSACTION_MAX_ATTEMPTS; ++attempt) {
		DBTransaction transaction;
		if (!transaction.begin()) {
			return outcome;
		}

		bool retryable = false;
		outcome = {};

		// 1. Lock and debit account coins atomically.
		if (!db.executeQuery(fmt::format(
		        "UPDATE `accounts` SET `tibia_coins` = `tibia_coins` - {:d} "
		        "WHERE `id` = {:d} AND `tibia_coins` >= {:d}",
		        price, accountId, price))) {
			retryable = db.lastQueryWasDeadlock();
		} else if (db.getAffectedRows() != 1) {
			outcome.status = LunarOrbPurchaseStatus::InsufficientCoins;
		} else {
			// 2. Lock and verify current Lunar Ascension Orb balance.
			auto balanceRow = db.storeQuery(fmt::format(
			    "SELECT `value` FROM `player_storage` WHERE `player_id` = {:d} AND `key` = {:d} FOR UPDATE",
			    playerGuid, STORAGE_LUNAR_ASCENSION_ORBS));
			if (!balanceRow && db.getLastErrno() != 0) {
				retryable = db.lastQueryWasDeadlock();
			} else {
				const int64_t currentBalance =
				    balanceRow ? std::max<int64_t>(0, balanceRow->getNumber<int64_t>("value")) : 0;
				if (currentBalance > maxBalance - orbAmount) {
					outcome.status = LunarOrbPurchaseStatus::BalanceFull;
					outcome.newBalance = currentBalance;
				} else {
					const int64_t nextBalance = currentBalance + orbAmount;
					// 3. Persist updated Orb balance and purchase history in the same transaction.
					if (!db.executeQuery(fmt::format(
					        "INSERT INTO `player_storage` (`player_id`, `key`, `value`) "
					        "VALUES ({:d}, {:d}, {:d}) "
					        "ON DUPLICATE KEY UPDATE `value` = VALUES(`value`)",
					        playerGuid, STORAGE_LUNAR_ASCENSION_ORBS, nextBalance))) {
						retryable = db.lastQueryWasDeadlock();
					} else if (!db.executeQuery(fmt::format(
					               "INSERT INTO `shop_history` "
					               "(`account`, `player`, `date`, `title`, `price`, `costSecond`, `count`, `target`) "
					               "VALUES ({:d}, {:d}, NOW(), {:s}, {:d}, 0, {:d}, NULL)",
					               accountId, playerGuid, escapedTitle, historyPrice, historyCount))) {
						retryable = db.lastQueryWasDeadlock();
					} else {
						if (transaction.commit()) {
							outcome.status = LunarOrbPurchaseStatus::Committed;
							outcome.newBalance = nextBalance;
							return outcome;
						}
						if (db.lastQueryWasDeadlock() && attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
							LOG_WARN(fmt::format(
							    "[StoreRepository::purchaseLunarAscensionOrb] Commit deadlock, retrying ({}/{})",
							    attempt, DBTransaction::TRANSACTION_MAX_ATTEMPTS));
							continue;
						}
						outcome.status = LunarOrbPurchaseStatus::Indeterminate;
						return outcome;
					}
				}
			}
		}

		if (!transaction.rollback()) {
			outcome.status = LunarOrbPurchaseStatus::Indeterminate;
			return outcome;
		}
		if (retryable && attempt < DBTransaction::TRANSACTION_MAX_ATTEMPTS) {
			LOG_WARN(fmt::format(
			    "[StoreRepository::purchaseLunarAscensionOrb] Deadlock/lock timeout, retrying ({}/{})",
			    attempt, DBTransaction::TRANSACTION_MAX_ATTEMPTS));
			continue;
		}
		return outcome;
	}

	return outcome;
}

bool StoreRepository::renameCharacter(uint32_t playerId, std::string_view oldName,
                                       std::string_view newName, std::string& reason)
{
	if (playerId == 0 || oldName.empty() || newName.empty()) {
		reason = "Invalid rename parameters.";
		return false;
	}

	Database& db = Database::getInstance();
	const std::string escapedOld = db.escapeString(std::string(oldName));
	const std::string escapedNew = db.escapeString(std::string(newName));

	// Names are unique only within a world: rewrite the deaths of this world only.
	const std::string deathsWorld =
	    g_game.isMultiWorldEnabled() ? fmt::format(" AND `world_id` = {:d}", g_game.getCurrentWorldId()) : std::string{};
	const bool success = DBTransaction::executeWithinTransactionRollbackOnFailure([&]() {
		if (!db.executeQuery(fmt::format(
		        "UPDATE `players` SET `name` = {:s} WHERE `id` = {:d}",
		        escapedNew, playerId)) ||
		    db.getAffectedRows() != 1) {
			return false;
		}

		if (!db.executeQuery(fmt::format(
		        "UPDATE `player_deaths` SET "
		        "`killed_by` = CASE WHEN `killed_by` = {:s} THEN {:s} ELSE `killed_by` END, "
		        "`mostdamage_by` = CASE WHEN `mostdamage_by` = {:s} THEN {:s} ELSE `mostdamage_by` END "
		        "WHERE (`killed_by` = {:s} OR `mostdamage_by` = {:s}){:s}",
		        escapedOld, escapedNew, escapedOld, escapedNew, escapedOld, escapedOld, deathsWorld))) {
			return false;
		}

		if (!db.executeQuery(fmt::format(
		        "UPDATE `player_deaths_backup` SET "
		        "`killed_by` = CASE WHEN `killed_by` = {:s} THEN {:s} ELSE `killed_by` END, "
		        "`mostdamage_by` = CASE WHEN `mostdamage_by` = {:s} THEN {:s} ELSE `mostdamage_by` END "
		        "WHERE (`killed_by` = {:s} OR `mostdamage_by` = {:s}){:s}",
		        escapedOld, escapedNew, escapedOld, escapedNew, escapedOld, escapedOld, deathsWorld))) {
			return false;
		}

		return true;
	});

	if (!success) {
		reason = "Character name already taken or database update failed.";
		return false;
	}

	reason.clear();
	return true;
}

void StoreRepository::recordNameChange(uint32_t playerId, std::string_view oldName, std::string_view newName)
{
	Database& db = Database::getInstance();

	// Check if table exists by attempting a lightweight query.
	auto tableCheck = db.storeQuery(
	    "SELECT 1 FROM `information_schema`.`TABLES` WHERE `TABLE_SCHEMA` = DATABASE() "
	    "AND `TABLE_NAME` = 'change_name_history' LIMIT 1");
	if (!tableCheck) {
		return;
	}

	db.executeQuery(fmt::format(
	    "INSERT INTO `change_name_history` (`player_id`, `last_name`, `current_name`, `changed_name_in`) "
	    "VALUES ({:d}, {:s}, {:s}, {:d})",
	    playerId, db.escapeString(std::string(oldName)), db.escapeString(std::string(newName)),
	    static_cast<uint32_t>(time(nullptr))));
}

// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "stash.h"

#include "database.h"
#include "depotchest.h"
#include "game.h"
#include "house.h"
#include "player.h"
#include "save_manager.h"
#include "tasks.h"

#include <limits>

extern Game g_game;

namespace {
struct StashMutation
{
	explicit StashMutation(bool& active) : active(active) { active = true; }
	~StashMutation() { active = false; }
	bool& active;
};
} // namespace

uint8_t Stash::normalizeTier(uint32_t tier)
{
	return static_cast<uint8_t>(std::min<uint32_t>(tier, MAX_ITEM_TIER));
}

bool Stash::load(Player& player)
{
	if (player.supplyStash) {
		return true;
	}
	// The player row provides a result even for an empty stash. A failed read
	// must never initialize an empty cache that would overwrite stored items.
	const auto result = Database::getInstance().storeQuery(fmt::format(
	    "SELECT s.`itemtype`, s.`tier`, s.`amount` FROM `players` p LEFT JOIN `player_supplystash` s "
	    "ON s.`player_id` = p.`id` AND s.`amount` > 0 WHERE p.`id` = {}", player.getGUID()));
	if (!result) {
		return false;
	}

	decltype(player.supplyStash)::value_type rows;
	do {
		const auto amount = result->getNumber<uint32_t>("amount");
		if (amount != 0) {
			rows[{result->getNumber<uint16_t>("itemtype"), result->getNumber<uint8_t>("tier")}] = amount;
		}
	} while (result->next());
	player.supplyStash = std::move(rows);
	return true;
}

std::vector<StashRecord> Stash::getRows(uint32_t playerId)
{
	std::vector<StashRecord> rows;
	const auto player = g_game.getPlayerByGUID(playerId);
	if (!player || !load(*player)) {
		return rows;
	}
	rows.reserve(player->supplyStash->size());
	for (const auto& [key, amount] : *player->supplyStash) {
		rows.push_back({key.first, normalizeTier(key.second), amount});
	}
	return rows;
}

bool Stash::canMutate(const Player& player)
{
	return g_dispatcher.isDispatcherThread() && player.getGUID() != 0 && player.getSaveFlag() &&
	       !player.isOffline() && !player.isRemoved() && !player.isPersistenceQuarantined() &&
	       !player.supplyStashMutating && !g_saveManager.hasFailedRecovery(player.getGUID()) &&
	       !Database::getInstance().isInTransaction();
}

bool Stash::isMutating(const Player& player) { return player.supplyStashMutating; }

void Stash::acknowledgeSaved(Player& player, uint64_t revision)
{
	if (revision == player.supplyStashRevision) {
		player.supplyStashSavedRevision = revision;
	}
}

bool Stash::save(Player& player)
{
	++player.supplyStashRevision;
	// savePlayer returns success only after recording this snapshot in the WAL.
	if (g_saveManager.savePlayer(&player)) {
		return true;
	}
	if (!g_saveManager.hasFailedRecovery(player.getGUID())) {
		g_saveManager.quarantinePlayer(player.getGUID(), "supply-stash-wal", false);
	}
	return false;
}

ReturnValue Stash::stow(Player& player, const std::vector<Item*>& items)
{
	if (items.empty() || !canMutate(player) || !load(player)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	auto amounts = *player.supplyStash;
	std::unordered_set<Item*> seen;
	std::unordered_set<DepotChest*> affectedDepots;
	for (Item* item : items) {
		if (!item || item->isRemoved() || item->getContainer() || !seen.insert(item).second) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
		const Cylinder* parent = item->getParent();
		for (; parent && parent != &player; parent = parent->getParent()) {
			const auto depot = std::find_if(player.depotChests.begin(), player.depotChests.end(),
			                                [parent](const auto& entry) { return entry.second.get() == parent; });
			if (depot != player.depotChests.end()) {
				affectedDepots.insert(depot->second.get());
				break;
			}
		}
		if (!parent) {
			return RETURNVALUE_NOTPOSSIBLE;
		}

		auto& amount = amounts[{item->getID(), normalizeTier(item->getTier())}];
		const uint32_t count = item->isStackable() ? item->getItemCount() : 1;
		if (count == 0 || count > std::numeric_limits<uint32_t>::max() - amount) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
		amount += count;
	}

	StashMutation mutation(player.supplyStashMutating);
	HouseItemMoves moves;
	for (Item* item : items) {
		if (moves.remove(item, item->getItemCount()) != RETURNVALUE_NOERROR) {
			return RETURNVALUE_NOTPOSSIBLE;
		}
	}
	// Staged removals defer notifications until after the WAL is durable.
	// Include the source depots in that snapshot without firing callbacks.
	for (DepotChest* depot : affectedDepots) {
		depot->markForSave();
	}
	player.supplyStash->swap(amounts);
	player.supplyStashMutating = false;
	if (!save(player)) {
		// A WAL write with a lost acknowledgement may already be durable.
		// Keep the in-memory state aligned with the retained snapshot.
		moves.discard();
		return RETURNVALUE_NOTPOSSIBLE;
	}
	moves.commit();
	return RETURNVALUE_NOERROR;
}

ReturnValue Stash::withdraw(Player& player, uint16_t itemId, uint32_t amount, uint8_t tier)
{
	if (itemId == 0 || amount == 0 || !canMutate(player) || !load(player)) {
		return RETURNVALUE_NOTPOSSIBLE;
	}
	const auto entry = player.supplyStash->find({itemId, normalizeTier(tier)});
	if (entry == player.supplyStash->end() || entry->second < amount) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	{
		StashMutation mutation(player.supplyStashMutating);
		const auto result = g_game.internalPlayerAddItemsExact(&player, itemId, amount, -1, tier);
		if (result != RETURNVALUE_NOERROR) {
			return result;
		}
		entry->second -= amount;
		if (entry->second == 0) {
			player.supplyStash->erase(entry);
		}
	}
	return save(player) ? RETURNVALUE_NOERROR : RETURNVALUE_NOTPOSSIBLE;
}

bool Stash::captureSave(const Player& player)
{
	if (player.supplyStashRevision == player.supplyStashSavedRevision) {
		return true;
	}
	auto& db = Database::getInstance();
	// Absolute values make replay idempotent, including a withdrawal that
	// removes the last row. The same snapshot contains inventory and depot.
	if (!db.executeQuery(fmt::format("DELETE FROM `player_supplystash` WHERE `player_id` = {}", player.getGUID()))) {
		return false;
	}
	DBInsert insert("INSERT INTO `player_supplystash` (`player_id`, `itemtype`, `tier`, `amount`) VALUES ");
	for (const auto& [key, amount] : *player.supplyStash) {
		if (!insert.addRow(fmt::format("{},{},{},{}", player.getGUID(), key.first, key.second, amount))) {
			return false;
		}
	}
	return insert.execute();
}

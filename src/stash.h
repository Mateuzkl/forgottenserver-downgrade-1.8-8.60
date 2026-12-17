// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_STASH_H
#define FS_STASH_H

#include <cstdint>
#include <vector>

#include "enums.h"

class Item;
class Player;

struct StashRecord
{
	uint16_t itemId = 0;
	uint8_t tier = 0;
	uint32_t amount = 0;
};

class Stash
{
public:
	static constexpr uint8_t MAX_ITEM_TIER = 10;

	[[nodiscard]] static uint8_t normalizeTier(uint32_t tier);
	[[nodiscard]] static std::vector<StashRecord> getRows(uint32_t playerId);
	[[nodiscard]] static ReturnValue stow(Player& player, const std::vector<Item*>& items);
	[[nodiscard]] static ReturnValue withdraw(Player& player, uint16_t itemId, uint32_t amount, uint8_t tier);
	[[nodiscard]] static bool captureSave(const Player& player);
	[[nodiscard]] static bool isMutating(const Player& player);
	static void acknowledgeSaved(Player& player, uint64_t revision);

private:
	static bool load(Player& player);
	static bool canMutate(const Player& player);
	// Durable: in the WAL. Busy: nothing written (rows locked); the caller undoes its change.
	// Failed: the player is quarantined.
	enum class SaveResult { Durable, Busy, Failed };
	static SaveResult save(Player& player);
};

#endif // FS_STASH_H

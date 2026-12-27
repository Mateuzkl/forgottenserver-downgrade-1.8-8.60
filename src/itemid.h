// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_ITEMID_H
#define FS_ITEMID_H

#include <cstddef>
#include <cstdint>

// Item ids have 32 bits in memory, in Lua and in the database. Packets, maps and saved
// items keep the two bytes they always had for every id up to 65535. A larger id is
// written as WIDE_ITEM_ID followed by four bytes. Values from WIDE_ITEM_ID to 65535 are
// never items: clients read 0xFF00 and above as the end of a tile, and the market and the
// browse field use the last ones as commands. See docs/item-ids.pt-BR.md.
using ItemId = uint32_t;

inline constexpr uint16_t WIDE_ITEM_ID = 0xFEFF;
inline constexpr ItemId FIRST_WIDE_ITEM_ID = 0x10000;

// Item types live in a table indexed by id, so this is a guard for memory, not for the format.
inline constexpr ItemId MAX_ITEM_ID = 1000000;

[[nodiscard]] constexpr bool isReservedItemId(ItemId id) { return id >= WIDE_ITEM_ID && id < FIRST_WIDE_ITEM_ID; }

// Bytes used by an id in a packet or a file.
[[nodiscard]] constexpr std::size_t getItemIdSize(ItemId id)
{
	return id < FIRST_WIDE_ITEM_ID && id != WIDE_ITEM_ID ? sizeof(uint16_t) : sizeof(uint16_t) + sizeof(uint32_t);
}

template <typename Stream>
void writeItemId(Stream& stream, ItemId id)
{
	if (getItemIdSize(id) == sizeof(uint16_t)) {
		stream.template write<uint16_t>(static_cast<uint16_t>(id));
	} else {
		stream.template write<uint16_t>(WIDE_ITEM_ID);
		stream.template write<uint32_t>(id);
	}
}

template <typename Stream>
[[nodiscard]] bool readItemId(Stream& stream, ItemId& id)
{
	uint16_t value;
	if (!stream.template read<uint16_t>(value)) {
		return false;
	}
	if (value != WIDE_ITEM_ID) {
		id = value;
		return true;
	}
	return stream.template read<uint32_t>(id);
}

#endif // FS_ITEMID_H

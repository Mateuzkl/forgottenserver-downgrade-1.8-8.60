// Item ids above 65535: packets, saved items, items.otb and map models. No database.

#include "../otpch.h"

#include "../condition.h"
#include "../fileloader.h"
#include "../item.h"
#include "../itemid.h"
#include "../mapcache.h"
#include "../networkmessage.h"
#include "test_support.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

constexpr ItemId WIDE = 70001;

struct TempItemsOtb
{
	std::filesystem::path path = std::filesystem::temp_directory_path() / "tfs_item_id.otb";
	std::vector<uint8_t> bytes{0, 0, 0, 0, 0xFE, 0};

	TempItemsOtb()
	{
		data<uint32_t>(0); // flags
		raw(0x01);
		data<uint16_t>(140);
		data<uint32_t>(3);
		data<uint32_t>(20);
		data<uint32_t>(1);
		for (int i = 0; i < 128; ++i) {
			raw(0);
		}
	}

	~TempItemsOtb()
	{
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}

	void raw(uint8_t value)
	{
		if (value >= 0xFD) {
			bytes.push_back(0xFD);
		}
		bytes.push_back(value);
	}

	template <typename T>
	void data(T value)
	{
		uint8_t buffer[sizeof(T)];
		std::memcpy(buffer, &value, sizeof(T));
		for (const uint8_t byte : buffer) {
			raw(byte);
		}
	}

	template <typename T>
	void item(T id)
	{
		bytes.push_back(0xFE);
		bytes.push_back(0); // group
		data<uint32_t>(0);  // flags
		for (const uint8_t attribute : {0x10, 0x11}) {
			raw(attribute);
			data<uint16_t>(sizeof(T));
			data<T>(id);
		}
		bytes.push_back(0xFF);
	}

	bool load()
	{
		bytes.push_back(0xFF);
		{
			std::ofstream out{path, std::ios::binary | std::ios::trunc};
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		}
		Item::items.clear();
		return Item::items.loadFromOtb(path.string());
	}
};

} // namespace

TEST_CASE(ids_in_use_today_keep_their_two_bytes)
{
	for (const ItemId id : {0u, 100u, 54751u, 65278u, 65534u, 65535u}) {
		NetworkMessage msg;
		msg.addRawItemId(id);
		CHECK(msg.getLength() == 2);
		PropWriteStream stream;
		writeItemId(stream, id);
		CHECK(stream.getStream().size() == 2);
		uint16_t value;
		std::memcpy(&value, stream.getStream().data(), sizeof(value));
		CHECK(value == id);
	}
}

TEST_CASE(large_ids_survive_packets_and_streams)
{
	for (const ItemId id : {65536u, WIDE, 65536u + 100u, 1000000u}) {
		NetworkMessage msg;
		msg.addRawItemId(id);
		msg.addByte(7);
		CHECK(msg.getLength() == 7);
		msg.setBufferPosition(0);
		CHECK(msg.getItemId() == id);
		CHECK(msg.getByte() == 7);

		PropWriteStream out;
		writeItemId(out, id);
		PropStream in;
		in.init(out.getStream().data(), out.getStream().size());
		ItemId read = 0;
		CHECK(readItemId(in, read));
		CHECK(read == id);
		CHECK(in.size() == 0);

		in.init(out.getStream().data(), out.getStream().size() - 1);
		CHECK(!readItemId(in, read));
	}
}

TEST_CASE(items_otb_takes_two_and_four_byte_ids)
{
	{
		TempItemsOtb file;
		file.item<uint16_t>(2148);
		CHECK(file.load());
		CHECK(!Item::items.hasWideIds());
	}
	TempItemsOtb file;
	file.item<uint16_t>(2148);
	file.item<uint32_t>(WIDE);
	CHECK(file.load());
	CHECK(Item::items.hasWideIds());
	CHECK(Item::items[2148].id == 2148);
	CHECK(Item::items[WIDE].id == WIDE);
	CHECK(Item::items[WIDE & 0xFFFF].id == 0);
}

TEST_CASE(the_size_of_an_id_matches_what_is_written)
{
	for (const uint32_t id : {100u, 65278u, 65279u, 65280u, 65535u, 65536u, WIDE}) {
		NetworkMessage msg;
		const auto before = msg.getLength();
		msg.addRawItemId(id);
		CHECK(static_cast<std::size_t>(msg.getLength() - before) == getItemIdSize(id));
	}
}

TEST_CASE(reserved_and_absurd_ids_are_refused)
{
	for (const uint32_t id : {65279u, 65280u, 65535u, MAX_ITEM_ID + 1, 0xFFFFFFFFu}) {
		TempItemsOtb file;
		file.item<uint32_t>(id);
		CHECK(!file.load());
	}
}

TEST_CASE(a_large_id_is_not_cut_in_items_wraps_and_map_models)
{
	TempItemsOtb file;
	file.item<uint16_t>(static_cast<uint16_t>(WIDE & 0xFFFF));
	file.item<uint32_t>(WIDE);
	CHECK(file.load());

	auto item = Item::CreateItem(WIDE);
	CHECK(item != nullptr);
	CHECK(item->getID() == WIDE);
	CHECK(item->getClientID() == WIDE);
	item->setIntAttr(ITEM_ATTRIBUTE_WRAPID, WIDE);

	PropWriteStream out;
	item->serializeAttr(out);
	auto copy = Item::CreateItem(WIDE);
	PropStream in;
	in.init(out.getStream().data(), out.getStream().size());
	CHECK(copy->unserializeAttr(in));
	CHECK(copy->getIntAttr(ITEM_ATTRIBUTE_WRAPID) == static_cast<int64_t>(WIDE));

	NetworkMessage msg;
	msg.addItem(item.get());
	msg.setBufferPosition(0);
	CHECK(msg.getItemId() == WIDE);

	BasicItem small;
	small.id = WIDE & 0xFFFF;
	BasicItem large;
	large.id = WIDE;
	CHECK(small != large);
}

TEST_CASE(saved_outfit_condition_keeps_its_length)
{
	Outfit_t outfit;
	outfit.lookType = 130;
	outfit.lookMount = 7;
	outfit.lookHead = 1;
	outfit.lookBody = 2;
	outfit.lookLegs = 3;
	outfit.lookFeet = 4;
	outfit.lookAddons = 3;
	size_t length = 0;
	for (const ItemId id : {ItemId{0}, ItemId{3031}, ItemId{65535}, WIDE}) {
		outfit.lookTypeEx = id;
		ConditionOutfit saved(CONDITIONID_COMBAT, CONDITION_OUTFIT, 1000);
		saved.setOutfit(outfit);
		PropWriteStream out;
		saved.serialize(out);
		const auto bytes = out.getStream();
		CHECK(length == 0 || bytes.size() == length);
		length = bytes.size();
		// The last 14 bytes are the outfit, with zeros at the end for an id of today.
		const auto tail = bytes.substr(bytes.size() - 14);
		CHECK(id > 0xFFFF || (tail[11] == 0 && tail[12] == 0 && tail[13] == 0));

		PropStream in;
		in.init(tail.data(), tail.size());
		ConditionOutfit loaded(CONDITIONID_COMBAT, CONDITION_OUTFIT, 1000);
		CHECK(loaded.unserializeProp(CONDITIONATTR_OUTFIT, in));
		CHECK(in.size() == 0);
		PropWriteStream again;
		loaded.serialize(again);
		CHECK(again.getStream().substr(again.getStream().size() - 14) == tail);
	}
}

TFS_TEST_MAIN()

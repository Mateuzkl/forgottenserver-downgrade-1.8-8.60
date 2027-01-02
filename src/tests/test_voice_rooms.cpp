// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "../otpch.h"

#include "../voice_rooms.h"

#include "test_support.h"

#include <map>

using namespace tfs::voice;
using namespace std::string_literals;

namespace {

struct World
{
	std::map<uint32_t, Person> people;
	std::map<uint32_t, std::vector<std::string>> got;
	int64_t now = 1000;
	Rooms rooms{[this](uint32_t id, std::string_view data) { got[id].emplace_back(data); },
	            [this](uint32_t id, Person& out) {
		            const auto it = people.find(id);
		            if (it == people.end()) {
			            return false;
		            }
		            out = it->second;
		            return true;
	            }};

	Person& add(uint32_t id)
	{
		auto& person = people[id];
		person.id = id;
		person.guid = id + 100;
		person.level = 50;
		person.vocation = 1;
		person.name = "P" + std::to_string(id);
		return person;
	}
	void ask(uint32_t id, std::string_view data, bool enabled = true) { rooms.receive(id, data, now, enabled); }
	void join(uint32_t id, Kind kind) { ask(id, "\x01"s + static_cast<char>(kind)); }
	void talk(uint32_t id) { ask(id, "\x02\x01\x00sound"s); }
	size_t count(uint32_t id, Answer answer)
	{
		return std::ranges::count_if(got[id], [&](const auto& data) { return static_cast<uint8_t>(data[0]) == static_cast<uint8_t>(answer); });
	}
	std::string last(uint32_t id, Answer answer)
	{
		std::string out;
		for (const auto& data : got[id]) {
			if (static_cast<uint8_t>(data[0]) == static_cast<uint8_t>(answer)) {
				out = data;
			}
		}
		return out;
	}
};

} // namespace

TEST_CASE(voice_reaches_only_the_room)
{
	World w;
	w.add(1).party = 7;
	w.add(2).party = 7;
	w.add(3).party = 8;
	for (uint32_t id = 1; id <= 3; ++id) {
		w.join(id, Kind::Party);
		CHECK(w.count(id, Answer::Welcome) == 1);
	}
	w.talk(1);
	CHECK(w.count(1, Answer::Heard) == 0);
	CHECK(w.count(3, Answer::Heard) == 0);
	CHECK(w.last(2, Answer::Heard) == "\x82\x01\x00\x00\x00\x01\x00sound"s);
}

TEST_CASE(voice_needs_the_right_to_the_room)
{
	World w;
	w.add(1);
	w.join(1, Kind::Party);
	CHECK(w.last(1, Answer::Closed) == "\x85\x01"s);
	w.join(1, Kind::Staff);
	CHECK(w.count(1, Answer::Closed) == 2);
	CHECK(w.rooms.empty());
	w.ask(1, "\x01\x03"s, false);
	CHECK(w.last(1, Answer::Closed) == "\x85\x02"s);
	w.ask(1, "\x07"s);
	CHECK(w.last(1, Answer::Status) == "\x86\x01\x00\x00"s);
	// sound, orders and broken messages without a room
	w.talk(1);
	w.ask(1, "\x04"s);
	w.ask(1, "\x01\x09"s);
	w.ask(1, "");
	CHECK(w.rooms.empty());
}

TEST_CASE(voice_ends_with_the_group)
{
	World w;
	w.add(1).party = 7;
	w.add(2).party = 7;
	w.join(1, Kind::Party);
	w.join(2, Kind::Party);
	w.people[1].party = 0;
	// before the next check
	w.talk(1);
	CHECK(w.count(2, Answer::Heard) == 0);
	CHECK(w.last(1, Answer::Closed) == "\x85\x01"s);
	w.people[2].party = 0;
	w.rooms.check(true);
	CHECK(w.rooms.empty());
	CHECK(w.count(2, Answer::Closed) == 1);
}

TEST_CASE(voice_leaves_with_the_player)
{
	World w;
	w.add(1);
	w.add(2);
	w.join(1, Kind::Server);
	w.join(2, Kind::Server);
	w.people.erase(1);
	w.rooms.check(true);
	CHECK(w.rooms.count() == 1);
	CHECK(w.last(2, Answer::Roster)[3] == 1);
	w.rooms.check(false);
	CHECK(w.rooms.empty());
	CHECK(w.last(2, Answer::Closed) == "\x85\x02"s);
}

TEST_CASE(voice_leader_mutes)
{
	World w;
	w.add(1).staff = true;
	w.add(2);
	w.add(3);
	for (uint32_t id = 1; id <= 3; ++id) {
		w.join(id, Kind::Server);
	}
	// only who leads gives orders
	w.ask(2, "\x04\x02\x00\x00\x00\x00\x01"s);
	w.talk(2);
	CHECK(w.count(1, Answer::Heard) == 1);

	w.ask(1, "\x04\x01\x02\x00\x00\x00\x01"s);
	w.talk(2);
	CHECK(w.count(1, Answer::Heard) == 1);
	// coming back does not free anybody
	w.ask(2, "\x06"s);
	w.join(2, Kind::Server);
	w.talk(2);
	CHECK(w.count(1, Answer::Heard) == 1);
	w.ask(1, "\x04\x01\x02\x00\x00\x00\x00"s);
	w.talk(2);
	CHECK(w.count(1, Answer::Heard) == 2);

	w.ask(1, "\x04\x03\x01\x00\x00\x00\x01"s);
	w.talk(3);
	CHECK(w.count(1, Answer::Heard) == 2);
	w.talk(1);
	CHECK(w.count(3, Answer::Heard) >= 1);
}

TEST_CASE(voice_respects_the_own_switches)
{
	World w;
	w.add(1);
	w.add(2);
	w.join(1, Kind::Server);
	w.join(2, Kind::Server);
	w.ask(2, "\x03\x04"s);
	w.talk(1);
	CHECK(w.count(2, Answer::Heard) == 0);
	w.ask(1, "\x03\x02"s);
	w.ask(2, "\x03\x01"s); // nobody makes itself a leader
	w.talk(1);
	CHECK(w.count(2, Answer::Heard) == 0);
	CHECK(w.last(2, Answer::Roster).find("\x01\x01\x02P2"s) == std::string::npos);
}

TEST_CASE(voice_has_limits)
{
	World w;
	for (uint32_t id = 1; id <= Rooms::MAX_MEMBERS + 1; ++id) {
		w.add(id);
		w.join(id, Kind::Server);
	}
	CHECK(w.rooms.count() == Rooms::MAX_MEMBERS);
	CHECK(w.last(Rooms::MAX_MEMBERS + 1, Answer::Closed) == "\x85\x03"s);
	// five voices at the same time
	for (uint32_t id = 1; id <= 8; ++id) {
		w.talk(id);
	}
	CHECK(w.count(20, Answer::Heard) == Rooms::MAX_SPEAKERS);
	// a flood stops at the burst
	for (int i = 0; i < 200; ++i) {
		w.talk(1);
	}
	CHECK(w.count(20, Answer::Heard) < Rooms::MAX_SPEAKERS + 20);
	// too big
	w.now += 5000;
	const auto before = w.count(20, Answer::Heard);
	w.ask(2, "\x02"s + std::string(Rooms::MAX_AUDIO + 1, 'x'));
	CHECK(w.count(20, Answer::Heard) == before);
}

TFS_TEST_MAIN()

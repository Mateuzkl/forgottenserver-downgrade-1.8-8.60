// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_VOICE_ROOMS_H
#define FS_VOICE_ROOMS_H

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Voice rooms: who hears whom. The sound goes through as it came. It is never decoded, stored or logged.
// Nothing here knows about the game, so the rules can be tested alone. Dispatcher thread only.
namespace tfs::voice {

inline constexpr uint8_t OPCODE = 86; // extended opcode, both ways
// Packets that somebody who talks sends each second. The client sends 17.
inline constexpr int64_t PACKETS_PER_SECOND = 20;

enum class Kind : uint8_t { None, Party, Guild, Server, Staff };
enum class Request : uint8_t { Join = 1, Audio = 2, State = 3, Lead = 4, Ping = 5, Leave = 6, Query = 7 };
enum class Answer : uint8_t { Welcome = 0x81, Heard = 0x82, Roster = 0x83, Pong = 0x84, Closed = 0x85, Status = 0x86 };
enum class Reason : uint8_t { NoRoom = 1, Offline = 2, Full = 3 };
enum class LeadAction : uint8_t { Member = 1, Everyone = 2, Vocation = 3 };
enum Flag : uint8_t { LEADER = 1, SELF_MUTED = 2, DEAF = 4, LEADER_MUTED = 8 };

// What the game says about a player now.
struct Person
{
	uint32_t id = 0;
	uint32_t guid = 0;
	uint32_t level = 0;
	uint8_t vocation = 0; // 0 none, 1 knight, 2 paladin, 3 sorcerer, 4 druid, 5 monk
	bool staff = false;
	std::string name;
	// The rooms that the player may enter. 0 when there is none.
	uint64_t party = 0;
	uint64_t guild = 0;
	bool leadsParty = false;
	bool leadsGuild = false;
};

class Rooms
{
public:
	using Send = std::function<void(uint32_t id, std::string_view data)>;
	// False when the player is not in the game.
	using Find = std::function<bool(uint32_t id, Person& out)>;

	static constexpr size_t MAX_MEMBERS = 60;
	static constexpr size_t MAX_SPEAKERS = 5;
	static constexpr size_t MAX_AUDIO = 1200;

	Rooms(Send send, Find find) : send(std::move(send)), find(std::move(find)) {}

	void receive(uint32_t id, std::string_view data, int64_t now, bool enabled);
	void leave(uint32_t id);
	// Takes out who lost the right to be in a room. Called every two seconds while somebody is in one.
	void check(bool enabled);

	bool empty() const { return members.empty(); }
	size_t count() const { return members.size(); }

private:
	struct Key
	{
		Kind kind = Kind::None;
		uint64_t id = 0;
		bool operator==(const Key&) const = default;
	};
	struct KeyHash
	{
		size_t operator()(const Key& key) const noexcept
		{
			return std::hash<uint64_t>{}(key.id * 8 + static_cast<uint64_t>(key.kind));
		}
	};
	struct Bucket
	{
		double tokens;
		int64_t last = 0;
		bool take(int64_t now, double rate, double burst);
	};
	struct Member
	{
		Person person;
		Key room;
		uint8_t flags = 0;
		int64_t spoke = 0;
	};
	struct Limits
	{
		Bucket audio{20};
		Bucket control{15};
	};
	struct Room
	{
		bool allMuted = false;
		uint8_t mutedVocations = 0;
		std::unordered_set<uint32_t> muted; // by guid: leaving and coming back does not free anybody
		std::vector<uint32_t> members;
	};

	static Key roomOf(const Person& person, Kind kind);
	static bool leads(const Person& person, Kind kind);

	void join(uint32_t id, Kind kind, bool enabled);
	void hear(Member& member, std::string_view body, int64_t now);
	void lead(Member& member, LeadAction action, uint32_t target, bool on);
	void roster(const Key& key);
	void status(uint32_t id, bool enabled);
	void close(uint32_t id, Reason reason);
	bool silenced(const Member& member, const Room& room) const;

	Send send;
	Find find;
	std::unordered_map<uint32_t, Member> members;
	std::unordered_map<uint32_t, Limits> limits;
	std::unordered_map<Key, Room, KeyHash> rooms;
};

} // namespace tfs::voice

#endif // FS_VOICE_ROOMS_H

// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "voice_rooms.h"

#include <algorithm>

namespace tfs::voice {

namespace {

// Somebody still counts as a speaker this long after the last packet.
constexpr int64_t SPEAKER_HOLD = 400;

void putU16(std::string& out, uint32_t value)
{
	out.push_back(static_cast<char>(value));
	out.push_back(static_cast<char>(value >> 8));
}

void putU32(std::string& out, uint32_t value)
{
	putU16(out, value);
	putU16(out, value >> 16);
}

uint32_t getU32(std::string_view in, size_t at)
{
	uint32_t value = 0;
	for (size_t i = 0; i < 4; ++i) {
		value |= static_cast<uint32_t>(static_cast<uint8_t>(in[at + i])) << (8 * i);
	}
	return value;
}

std::string start(Answer answer) { return std::string(1, static_cast<char>(answer)); }

} // namespace

bool Rooms::Bucket::take(int64_t now, double rate, double burst)
{
	if (last != 0) {
		tokens = std::min(burst, tokens + static_cast<double>(std::max<int64_t>(0, now - last)) * rate / 1000);
	}
	last = now;
	if (tokens < 1) {
		return false;
	}
	tokens -= 1;
	return true;
}

Rooms::Key Rooms::roomOf(const Person& person, Kind kind)
{
	switch (kind) {
		case Kind::Party: return person.party != 0 ? Key{kind, person.party} : Key{};
		case Kind::Guild: return person.guild != 0 ? Key{kind, person.guild} : Key{};
		case Kind::Server: return {kind, 1};
		case Kind::Staff: return person.staff ? Key{kind, 1} : Key{};
		default: return {};
	}
}

bool Rooms::leads(const Person& person, Kind kind)
{
	switch (kind) {
		case Kind::Party: return person.leadsParty;
		case Kind::Guild: return person.leadsGuild;
		default: return person.staff;
	}
}

void Rooms::receive(uint32_t id, std::string_view data, int64_t now, bool enabled)
{
	if (data.empty()) {
		return;
	}
	const auto request = static_cast<Request>(data[0]);
	const auto body = data.substr(1);
	auto& limit = limits.try_emplace(id).first->second;
	const bool free = request == Request::Audio ? limit.audio.take(now, static_cast<double>(PACKETS_PER_SECOND), 20)
	                                            : limit.control.take(now, 5, 15);
	if (!free) {
		return;
	}

	if (request == Request::Query) {
		status(id, enabled);
		return;
	}
	if (request == Request::Join) {
		if (body.size() == 1 && body[0] >= 1 && body[0] <= 4) {
			join(id, static_cast<Kind>(body[0]), enabled);
		}
		return;
	}

	const auto found = members.find(id);
	if (found == members.end()) {
		return;
	}
	auto& member = found->second;
	switch (request) {
		case Request::Leave: leave(id); break;
		case Request::Audio:
			if (enabled) {
				hear(member, body, now);
			}
			break;
		case Request::Ping:
			if (body.size() == 4) {
				send(id, start(Answer::Pong).append(body));
			}
			break;
		case Request::State:
			if (body.size() == 1) {
				const auto flags =
				    static_cast<uint8_t>((member.flags & LEADER) | (static_cast<uint8_t>(body[0]) & (SELF_MUTED | DEAF)));
				if (flags != member.flags) {
					member.flags = flags;
					roster(member.room);
				}
			}
			break;
		case Request::Lead:
			if (body.size() == 6 && (member.flags & LEADER)) {
				lead(member, static_cast<LeadAction>(body[0]), getU32(body, 1), body[5] != 0);
			}
			break;
		default: break;
	}
}

void Rooms::join(uint32_t id, Kind kind, bool enabled)
{
	Person person;
	if (!find(id, person)) {
		return;
	}
	if (!enabled) {
		close(id, Reason::Offline);
		return;
	}
	const auto key = roomOf(person, kind);
	if (key.kind == Kind::None) {
		leave(id);
		close(id, Reason::NoRoom);
		return;
	}
	const auto old = members.find(id);
	const uint8_t own = old != members.end() ? old->second.flags & (SELF_MUTED | DEAF) : 0;
	if (old == members.end() || !(old->second.room == key)) {
		leave(id);
		auto& room = rooms[key];
		if (room.members.size() >= MAX_MEMBERS) {
			close(id, Reason::Full);
			return;
		}
		room.members.push_back(id);
	}
	auto& member = members[id];
	member.room = key;
	member.flags = static_cast<uint8_t>(own | (leads(person, kind) ? LEADER : 0));
	member.person = std::move(person);

	auto welcome = start(Answer::Welcome);
	welcome.push_back(static_cast<char>(kind));
	putU32(welcome, id);
	send(id, welcome);
	roster(key);
}

void Rooms::leave(uint32_t id)
{
	const auto found = members.find(id);
	if (found == members.end()) {
		return;
	}
	const auto key = found->second.room;
	members.erase(found);
	const auto room = rooms.find(key);
	if (room == rooms.end()) {
		return;
	}
	std::erase(room->second.members, id);
	if (room->second.members.empty()) {
		rooms.erase(room);
	} else {
		roster(key);
	}
}

void Rooms::check(bool enabled)
{
	std::vector<uint32_t> ids;
	ids.reserve(members.size());
	for (const auto& [id, member] : members) {
		ids.push_back(id);
	}
	for (const auto id : ids) {
		const auto found = members.find(id);
		if (found == members.end()) {
			continue;
		}
		auto& member = found->second;
		Person person;
		const bool online = find(id, person);
		if (!online || !enabled || !(roomOf(person, member.room.kind) == member.room)) {
			leave(id);
			if (online) {
				close(id, enabled ? Reason::NoRoom : Reason::Offline);
			}
			continue;
		}
		const auto flags = static_cast<uint8_t>((member.flags & ~LEADER) |
		                                        (leads(person, member.room.kind) ? LEADER : 0));
		const bool changed = flags != member.flags || person.level != member.person.level ||
		                     person.vocation != member.person.vocation;
		member.flags = flags;
		member.person = std::move(person);
		if (changed) {
			roster(member.room);
		}
	}
	// the limits of who is in no room are only worth keeping for a moment
	std::erase_if(limits, [this](const auto& item) { return !members.contains(item.first); });
}

bool Rooms::silenced(const Member& member, const Room& room) const
{
	if (member.flags & SELF_MUTED) {
		return true;
	}
	if (member.flags & LEADER) {
		return false;
	}
	return room.allMuted || (room.mutedVocations >> (member.person.vocation & 7) & 1) ||
	       room.muted.contains(member.person.guid);
}

void Rooms::hear(Member& member, std::string_view body, int64_t now)
{
	if (body.size() < 3 || body.size() > MAX_AUDIO) {
		return;
	}
	const auto id = member.person.id;
	// A party can end between two checks. Nobody is heard by the people of a group that they left.
	Person person;
	if (!find(id, person) || !(roomOf(person, member.room.kind) == member.room)) {
		leave(id);
		close(id, Reason::NoRoom);
		return;
	}
	const auto& room = rooms.at(member.room);
	if (silenced(member, room)) {
		return;
	}
	size_t speaking = 0;
	for (const auto other : room.members) {
		const auto& it = members.at(other);
		speaking += other != id && it.spoke != 0 && now - it.spoke < SPEAKER_HOLD;
	}
	if (speaking >= MAX_SPEAKERS) {
		return;
	}
	member.spoke = now;
	auto out = start(Answer::Heard);
	putU32(out, id);
	out.append(body);
	for (const auto other : room.members) {
		if (other != id && !(members.at(other).flags & DEAF)) {
			send(other, out);
		}
	}
}

void Rooms::lead(Member& member, LeadAction action, uint32_t target, bool on)
{
	auto& room = rooms.at(member.room);
	switch (action) {
		case LeadAction::Member: {
			const auto other = members.find(target);
			if (other == members.end() || !(other->second.room == member.room) || (other->second.flags & LEADER)) {
				return;
			}
			if (on) {
				room.muted.insert(other->second.person.guid);
			} else {
				room.muted.erase(other->second.person.guid);
			}
			break;
		}
		case LeadAction::Everyone:
			room.allMuted = on;
			if (!on) {
				room.muted.clear();
			}
			break;
		case LeadAction::Vocation:
			if (target > 7) {
				return;
			}
			if (on) {
				room.mutedVocations |= static_cast<uint8_t>(1U << target);
			} else {
				room.mutedVocations &= static_cast<uint8_t>(~(1U << target));
			}
			break;
		default: return;
	}
	roster(member.room);
}

void Rooms::roster(const Key& key)
{
	const auto found = rooms.find(key);
	if (found == rooms.end()) {
		return;
	}
	const auto& room = found->second;
	auto out = start(Answer::Roster);
	out.push_back(room.allMuted ? 1 : 0);
	out.push_back(static_cast<char>(room.mutedVocations));
	out.push_back(static_cast<char>(room.members.size()));
	for (const auto id : room.members) {
		const auto& member = members.at(id);
		const auto name = std::string_view(member.person.name).substr(0, 32);
		putU32(out, id);
		putU16(out, std::min<uint32_t>(member.person.level, 65535));
		out.push_back(static_cast<char>(member.person.vocation));
		out.push_back(static_cast<char>(member.flags | (room.muted.contains(member.person.guid) ? LEADER_MUTED : 0)));
		out.push_back(static_cast<char>(name.size()));
		out.append(name);
	}
	for (const auto id : room.members) {
		send(id, out);
	}
}

void Rooms::status(uint32_t id, bool enabled)
{
	Person person;
	if (!find(id, person)) {
		return;
	}
	auto out = start(Answer::Status);
	out.push_back(static_cast<char>((enabled ? 1 : 0) | (person.staff ? 2 : 0)));
	out.push_back(person.party != 0 ? 1 : 0);
	out.push_back(person.guild != 0 ? 1 : 0);
	send(id, out);
}

void Rooms::close(uint32_t id, Reason reason)
{
	auto out = start(Answer::Closed);
	out.push_back(static_cast<char>(reason));
	send(id, out);
}

} // namespace tfs::voice

// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "voice_chat.h"

#include "configmanager.h"
#include "game.h"
#include "guild.h"
#include "party.h"
#include "player.h"
#include "scheduler.h"
#include "tools.h"

#include <simdutf.h>

extern Game g_game;
VoiceChat g_voiceChat;

namespace {

constexpr uint32_t CHECK_INTERVAL = 2000;
constexpr uint16_t FIRST_STAFF_GROUP = 2; // tutor
constexpr uint8_t GUILD_LEADER_LEVEL = 3;

bool isEnabled() { return ConfigManager::getBoolean(ConfigManager::VOICE_CHAT_ENABLED); }

// The client shows names in latin1, as in every other text of the protocol.
std::string toLatin1(std::string_view text)
{
	std::string out(text.size(), '\0');
	out.resize(simdutf::convert_utf8_to_latin1(text.data(), text.size(), out.data()));
	return out.empty() ? std::string(text) : out;
}

uint8_t vocationOf(const Player& player)
{
	if (player.isKnight()) {
		return 1;
	} else if (player.isPaladin()) {
		return 2;
	} else if (player.isSorcerer()) {
		return 3;
	} else if (player.isDruid()) {
		return 4;
	} else if (player.isMonk()) {
		return 5;
	}
	return 0;
}

bool describe(uint32_t id, tfs::voice::Person& out)
{
	const auto player = g_game.getPlayerByID(id);
	if (!player || player->isRemoved()) {
		return false;
	}
	out.id = id;
	out.guid = player->getGUID();
	out.level = player->getLevel();
	out.vocation = vocationOf(*player);
	out.name = toLatin1(player->getName());
	if (const auto* group = player->getGroup()) {
		out.staff = group->access || group->id >= FIRST_STAFF_GROUP;
	}
	// The party of a leader without members only holds pending invitations.
	if (const auto* party = player->getParty(); party && party->getMemberCount() > 0) {
		out.party = party->getAnalyzerId();
		out.leadsParty = party->getLeader() == player;
	}
	if (const auto guild = player->getGuild()) {
		out.guild = guild->getId();
		const auto rank = player->getGuildRank();
		out.leadsGuild = rank && rank->level >= GUILD_LEADER_LEVEL;
	}
	return true;
}

void deliver(uint32_t id, std::string_view data)
{
	if (const auto player = g_game.getPlayerByID(id)) {
		player->sendVoice(data);
	}
}

} // namespace

VoiceChat::VoiceChat() : rooms(deliver, describe) {}

void VoiceChat::receive(uint32_t playerId, std::string_view data)
{
	rooms.receive(playerId, data, OTSYS_TIME(), isEnabled());
	schedule();
}

void VoiceChat::schedule()
{
	if (scheduled) {
		return;
	}
	scheduled = true;
	g_scheduler.addEvent(createSchedulerTask(CHECK_INTERVAL, [this]() {
		scheduled = false;
		rooms.check(isEnabled());
		if (!rooms.empty()) {
			schedule();
		}
	}));
}

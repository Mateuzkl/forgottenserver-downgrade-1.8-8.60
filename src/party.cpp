// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "party.h"

#include "configmanager.h"
#include "events.h"
#include "game.h"
#include "market.h"
#include "scriptmanager.h"

extern Game g_game;

namespace {
uint64_t nextAnalyzerId = 0;
}

Party::Party(Player* leader) :
    analyzerId(++nextAnalyzerId), analyzerStartTime(static_cast<uint32_t>(time(nullptr))), leader(g_game.getPlayerWeakRef(leader)) {}

Party::AnalyzerMemberStats Party::getAnalyzerMemberStats(uint32_t playerId) const
{
	const auto it = analyzerStats.find(playerId);
	AnalyzerMemberStats stats = it != analyzerStats.end() ? it->second : AnalyzerMemberStats{};

	if (const auto collected = collectedLoot.find(playerId); collected != collectedLoot.end()) {
		for (const auto& [itemId, count] : collected->second) {
			// Never wraps around, whatever the prices are.
			constexpr uint64_t limit = std::numeric_limits<int64_t>::max();
			const uint64_t price = getAnalyzerPrice(itemId);
			const uint64_t value = price != 0 && count > limit / price ? limit : count * price;
			stats.loot = value > limit - std::min(limit, stats.loot) ? limit : stats.loot + value;
		}
	}
	return stats;
}

void Party::resetAnalyzerStats()
{
	analyzerStats.clear();
	collectedLoot.clear();
	analyzerStartTime = static_cast<uint32_t>(time(nullptr));
}

void Party::addCollectedLoot(uint32_t playerId, uint16_t itemId, uint32_t count)
{
	collectedLoot[playerId][itemId] += count;
}

bool Party::setAnalyzerLeaderPrice(uint16_t itemId, uint64_t price)
{
	const ItemType& type = Item::items[itemId];
	if (type.id == 0 || !type.isPickupable() || price > MAX_ANALYZER_PRICE) {
		return false;
	}

	if (price == 0) {
		analyzerLeaderPrices.erase(itemId);
	} else {
		analyzerLeaderPrices[itemId] = price;
	}
	return true;
}

// Coins by their value, then the leader's price if in use, the market average, and what the NPCs pay or charge.
uint64_t Party::getAnalyzerPrice(uint16_t itemId) const
{
	const ItemType& type = Item::items[itemId];
	if (type.worth > 0) {
		return type.worth;
	}
	if (analyzerPriceType == AnalyzerPrices::Leader) {
		if (const auto it = analyzerLeaderPrices.find(itemId); it != analyzerLeaderPrices.end()) {
			return it->second;
		}
	}
	if (const uint64_t average = Market::getAveragePrice(itemId); average > 0) {
		return average;
	}
	return type.sellPrice > 0 ? type.sellPrice : type.buyPrice;
}

std::shared_ptr<Party> Party::create(Player* leader)
{
	auto party = std::make_shared<Party>(leader);
	party->self = party;
	leader->setParty(party.get());
	return party;
}

bool Party::disband()
{
	// Lua can reenter disband, and self.reset() can release the last owner.
	const auto lifetime = weak_from_this().lock();
	if (disbanding) {
		return false;
	}
	disbanding = true;
	if (!g_events->eventPartyOnDisband(this)) {
		// A veto only stands while the party is still viable. The callback may have
		// force-removed the leader (logout/kick); such a party cannot be kept alive.
		const auto vetoLeader = leader.lock();
		if (vetoLeader && !vetoLeader->isRemoved() && vetoLeader->getParty() == this) {
			disbanding = false;
			return false;
		}
	}

	auto currentLeader = leader.lock();
	leader.reset();

	if (currentLeader) {
		currentLeader->setParty(nullptr);
		currentLeader->sendClosePrivate(CHANNEL_PARTY);
		g_game.updatePlayerShield(currentLeader.get());
		currentLeader->sendCreatureSkull(currentLeader.get());
		currentLeader->sendTextMessage(MESSAGE_INFO_DESCR, "Your party has been disbanded.");
	}

	for (auto& inviteeWeak : inviteList) {
		if (const auto inviteeRef = inviteeWeak.lock(); Player* invitee = inviteeRef.get()) {
			invitee->removePartyInvitation(this);
			if (currentLeader) {
				currentLeader->sendCreatureShield(invitee);
			}
		}
	}
	inviteList.clear();
	teamInvitees.clear();

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			member->setParty(nullptr);
			member->sendClosePrivate(CHANNEL_PARTY);
			member->sendTextMessage(MESSAGE_INFO_DESCR, "Your party has been disbanded.");
		}
	}

	for (auto& memberWeak : memberList) {
		auto memberRef = memberWeak.lock();
		Player* member = memberRef.get();
		if (!member) continue;
		g_game.updatePlayerShield(member);

		for (auto& otherMemberWeak : memberList) {
			if (const auto otherMemberRef = otherMemberWeak.lock(); Player* otherMember = otherMemberRef.get()) {
				otherMember->sendCreatureSkull(member);
			}
		}

		if (currentLeader) {
			member->sendCreatureSkull(currentLeader.get());
			currentLeader->sendCreatureSkull(member);
		}
	}
	memberList.clear();
	self.reset();
	return true;
}

bool Party::leaveParty(Player* player, bool forceRemove /* = false */)
{
	const auto lifetime = weak_from_this().lock();
	if (!player) {
		return false;
	}

	auto currentLeader = leader.lock();

	if (player->getParty() != this && currentLeader.get() != player) {
		return false;
	}

	bool canRemove = player->isPersistenceQuarantined() || g_events->eventPartyOnLeave(this, player);
	if (!forceRemove && (disbanding || !canRemove)) {
		return false;
	}

	// The callback can change membership or leadership; re-validate against the
	// current state instead of the snapshot taken before it ran.
	currentLeader = leader.lock();
	if (player->getParty() != this && currentLeader.get() != player) {
		return false;
	}

	if (disbanding) {
		// Forced removal (logout) while a disband callback is running: detach the
		// player only. The in-flight disband() finishes or re-validates its veto.
		std::erase_if(memberList, [player](const std::weak_ptr<Player>& weakPlayer) {
			return weakPlayer.expired() || weakPlayer.lock().get() == player;
		});
		if (currentLeader.get() == player) {
			leader.reset();
		}
		player->setParty(nullptr);
		player->sendClosePrivate(CHANNEL_PARTY);
		g_game.updatePlayerShield(player);
		player->sendCreatureSkull(player);
		clearPlayerPoints(player);
		analyzerStats.erase(player->getID());
		collectedLoot.erase(player->getID());

		// The disband may still be vetoed; keep the surviving party consistent.
		for (auto& memberWeak : memberList) {
			if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
				member->sendCreatureSkull(player);
				player->sendPlayerPartyIcons(member);
			}
		}
		if (const auto remainingLeader = leader.lock()) {
			remainingLeader->sendCreatureSkull(player);
			player->sendPlayerPartyIcons(remainingLeader.get());
		}
		updateSharedExperience();
		broadcastPartyMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has left the party.", player->getName()));
		return true;
	}

	bool missingLeader = false;
	if (currentLeader.get() == player || !currentLeader) {
		if (!memberList.empty()) {
			std::shared_ptr<Player> nextLeader;
			size_t validMembersCount = 0;
			
			for (auto& memberWeak : memberList) {
				if (const auto validMemberRef = memberWeak.lock(); Player* validMember = validMemberRef.get()) {
					if (validMember != player) {
						if (!nextLeader) nextLeader = validMemberRef;
						validMembersCount++;
					}
				}
			}

			if (validMembersCount == 0 || (validMembersCount == 1 && inviteList.empty() && currentLeader.get() == player)) {
				missingLeader = true;
			} else if (nextLeader) {
				passPartyLeadership(nextLeader.get(), true);
				if (disbanding) {
					return false;
				}
				currentLeader = leader.lock();
			} else {
				missingLeader = true;
			}
		} else {
			missingLeader = true;
		}
	}

	auto it = std::remove_if(memberList.begin(), memberList.end(),
		[player](const std::weak_ptr<Player>& weakPlayer) {
			return weakPlayer.expired() || weakPlayer.lock().get() == player;
		});
	if (it != memberList.end()) {
		memberList.erase(it, memberList.end());
	}

	player->setParty(nullptr);
	player->sendClosePrivate(CHANNEL_PARTY);
	g_game.updatePlayerShield(player);

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			member->sendCreatureSkull(player);
			player->sendPlayerPartyIcons(member);
		}
	}

	if (currentLeader) {
		currentLeader->sendCreatureSkull(player);
		player->sendPlayerPartyIcons(currentLeader.get());
	}
	
	player->sendCreatureSkull(player);

	for (auto& inviteeWeak : inviteList) {
		if (const auto inviteeRef = inviteeWeak.lock(); Player* invitee = inviteeRef.get()) {
			player->sendCreatureShield(invitee);
		}
	}

	player->sendTextMessage(MESSAGE_INFO_DESCR, "You have left the party.");

	updateSharedExperience();

	clearPlayerPoints(player);
	analyzerStats.erase(player->getID());
	collectedLoot.erase(player->getID());

	broadcastPartyMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has left the party.", player->getName()));

	if (missingLeader || empty()) {
		disband();
	}

	return true;
}

bool Party::passPartyLeadership(Player* player, bool forceRemove /* = false*/)
{
	const auto lifetime = weak_from_this().lock();
	auto currentLeader = leader.lock();

	if (!player || currentLeader.get() == player || player->getParty() != this) {
		return false;
	}

	const bool canPass = g_events->eventPartyOnPassLeadership(this, player);
	if (disbanding || (!canPass && !forceRemove)) {
		return false;
	}

	// Re-validate: the callback may have removed the target or changed the leader
	// itself (re-entrant pass). Never overwrite a leadership change it completed.
	if (leader.lock() != currentLeader || player->getParty() != this || player->isRemoved()) {
		return false;
	}

	auto it = std::remove_if(memberList.begin(), memberList.end(),
		[player](const std::weak_ptr<Player>& weakPlayer) {
			return weakPlayer.expired() || weakPlayer.lock().get() == player;
		});
	if (it != memberList.end()) {
		memberList.erase(it, memberList.end());
	}

	broadcastPartyMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} is now the leader of the party.", player->getName()),
	                      true);

	auto oldLeader = currentLeader;
	leader = g_game.getPlayerWeakRef(player);
	clearAnalyzerLeaderPrices();

	if (oldLeader) {
		memberList.insert(memberList.begin(), g_game.getPlayerWeakRef(oldLeader.get()));
	}

	// A listing belongs to its creator. Only ordinary invitations survive a transfer.
	while (!teamInvitees.empty()) {
		const auto id = *teamInvitees.begin();
		teamInvitees.erase(id);
		if (auto invitee = g_game.getPlayerByID(id)) {
			if (removeInvite(*invitee) && oldLeader) {
				// removeInvite only refreshes the current leader's shields.
				invitee->sendCreatureShield(oldLeader.get());
				oldLeader->sendCreatureShield(invitee.get());
			}
		}
	}
	updateSharedExperience();

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			if (oldLeader) member->sendCreatureShield(oldLeader.get());
			member->sendCreatureShield(player);
		}
	}

	for (auto& inviteeWeak : inviteList) {
		if (const auto inviteeRef = inviteeWeak.lock(); Player* invitee = inviteeRef.get()) {
			if (oldLeader) invitee->sendCreatureShield(oldLeader.get());
			invitee->sendCreatureShield(player);
		}
	}

	if (oldLeader) {
		player->sendCreatureShield(oldLeader.get());
	}
	player->sendCreatureShield(player);

	player->sendTextMessage(MESSAGE_INFO_DESCR, "You are now the leader of the party.");
	return true;
}

bool Party::joinParty(Player& player)
{
	const auto lifetime = weak_from_this().lock();
	auto currentLeader = leader.lock();
	if (!currentLeader) return false;

	if (!g_events->eventPartyOnJoin(this, &player) || disbanding) {
		return false;
	}

	// Re-validate: the callback may have changed leadership or already placed the
	// player in a party.
	currentLeader = leader.lock();
	if (!currentLeader || player.getParty() != nullptr || player.isRemoved()) {
		return false;
	}

	if (memberList.empty()) {
		currentLeader->clearPartyInvitations();
	}

	memberList.push_back(g_game.getPlayerWeakRef(&player));
	player.setParty(this);
	broadcastPartyMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has joined the party.", player.getName()));

	player.clearPartyInvitations();

	g_game.updatePlayerShield(&player);

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			member->sendCreatureSkull(&player);
			player.sendPlayerPartyIcons(member);
		}
	}

	currentLeader->sendCreatureSkull(&player);
	player.sendPlayerPartyIcons(currentLeader.get());

	player.sendCreatureSkull(&player);

	for (auto& inviteeWeak : inviteList) {
		if (const auto inviteeRef = inviteeWeak.lock(); Player* invitee = inviteeRef.get()) {
			player.sendCreatureShield(invitee);
		}
	}

	player.removePartyInvitation(this);
	updateSharedExperience();

	const std::string& leaderName = currentLeader->getName();
	player.sendTextMessage(
	    MESSAGE_INFO_DESCR,
	    fmt::format("You have joined {:s}'{:s} party. Open the party channel to communicate with your companions.",
	                leaderName, leaderName.back() == 's' ? "" : "s"));
	return true;
}

bool Party::removeInvite(Player& player, bool removeFromPlayer /* = true*/)
{
	teamInvitees.erase(player.getID());
	bool found = false;
	auto remove_it = std::remove_if(inviteList.begin(), inviteList.end(),
		[&player, &found](const std::weak_ptr<Player>& weakPlayer) {
			if (weakPlayer.expired()) return true;
			if (weakPlayer.lock().get() == &player) {
				found = true;
				return true;
			}
			return false;
		});
		
	inviteList.erase(remove_it, inviteList.end());

	if (!found) return false;

	auto currentLeader = leader.lock();
	if (currentLeader) {
		currentLeader->sendCreatureShield(&player);
		player.sendCreatureShield(currentLeader.get());
	}

	if (removeFromPlayer) {
		player.removePartyInvitation(this);
	}

	if (empty()) {
		disband();
	}

	return true;
}

void Party::revokeInvitation(Player& player)
{
	const auto lifetime = weak_from_this().lock();
	if (!g_events->eventPartyOnRevokeInvitation(this, &player) || disbanding) {
		return;
	}

	auto currentLeader = leader.lock();
	if (currentLeader) {
		player.sendTextMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has revoked {:s} invitation.", currentLeader->getName(),
		                                                       currentLeader->getSex() == PLAYERSEX_FEMALE ? "her" : "his"));
		currentLeader->sendTextMessage(MESSAGE_INFO_DESCR, fmt::format("Invitation for {:s} has been revoked.", player.getName()));
	}
	removeInvite(player);
}

bool Party::invitePlayer(Player& player, bool fromTeam)
{
	if (isPlayerInvited(&player)) {
		return false;
	}
	
	auto currentLeader = leader.lock();
	if (!currentLeader) return false;

	if (empty()) {
		currentLeader->sendTextMessage(
		    MESSAGE_INFO_DESCR,
		    fmt::format("{:s} has been invited. Open the party channel to communicate with your members.",
		                player.getName()));
		g_game.updatePlayerShield(currentLeader.get());
		currentLeader->sendCreatureSkull(currentLeader.get());
	} else {
		currentLeader->sendTextMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has been invited.", player.getName()));
	}

	inviteList.push_back(g_game.getPlayerWeakRef(&player));
	if (fromTeam) {
		teamInvitees.insert(player.getID());
	}
	player.addPartyInvitation(this);

	currentLeader->sendCreatureShield(&player);
	player.sendCreatureShield(currentLeader.get());

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			member->sendCreatureShield(&player);
		}
	}

	player.sendTextMessage(MESSAGE_INFO_DESCR, fmt::format("{:s} has invited you to {:s} party.", currentLeader->getName(),
	                                                       currentLeader->getSex() == PLAYERSEX_FEMALE ? "her" : "his"));
	return true;
}

bool Party::isPlayerInvited(const Player* player) const
{
	for (const auto& inviteeWeak : inviteList) {
		if (inviteeWeak.lock().get() == player) {
			return true;
		}
	}
	return false;
}

void Party::updateAllPartyIcons()
{
	auto currentLeader = leader.lock();
	
	for (auto& memberWeak : memberList) {
		auto memberRef = memberWeak.lock();
		Player* member = memberRef.get();
		if (!member) continue;
		
		for (auto& otherMemberWeak : memberList) {
			if (const auto otherMemberRef = otherMemberWeak.lock(); Player* otherMember = otherMemberRef.get()) {
				member->sendCreatureShield(otherMember);
			}
		}

		if (currentLeader) {
			member->sendCreatureShield(currentLeader.get());
			currentLeader->sendCreatureShield(member);
		}
	}
	
	if (currentLeader) {
		currentLeader->sendCreatureShield(currentLeader.get());
	}
}

void Party::broadcastPartyMessage(MessageClasses msgClass, std::string_view msg, bool sendToInvitations /*= false*/)
{
	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			member->sendTextMessage(msgClass, msg);
		}
	}

	if (auto currentLeader = leader.lock()) {
		currentLeader->sendTextMessage(msgClass, msg);
	}

	if (sendToInvitations) {
		for (auto& inviteeWeak : inviteList) {
			if (const auto inviteeRef = inviteeWeak.lock(); Player* invitee = inviteeRef.get()) {
				invitee->sendTextMessage(msgClass, msg);
			}
		}
	}
}

void Party::updateSharedExperience()
{
	if (sharedExpActive) {
		bool result = getSharedExperienceStatus() == SHAREDEXP_OK;
		if (result != sharedExpEnabled) {
			sharedExpEnabled = result;
			updateAllPartyIcons();
		}
	}
}

namespace {

const char* getSharedExpReturnMessage(SharedExpStatus_t value)
{
	switch (value) {
		case SHAREDEXP_OK:
			return "Shared Experience is now active.";
		case SHAREDEXP_TOOFARAWAY:
			return "Shared Experience has been activated, but some members of your party are too far away.";
		case SHAREDEXP_LEVELDIFFTOOLARGE:
			return "Shared Experience has been activated, but the level spread of your party is too wide.";
		case SHAREDEXP_MEMBERINACTIVE:
			return "Shared Experience has been activated, but some members of your party are inactive.";
		case SHAREDEXP_EMPTYPARTY:
			return "Shared Experience has been activated, but you are alone in your party.";
		default:
			return "An error occured. Unable to activate shared experience.";
	}
}

}

bool Party::setSharedExperience(Player* player, bool sharedExpActive)
{
	auto currentLeader = leader.lock();
	if (!player || currentLeader.get() != player) {
		return false;
	}

	if (this->sharedExpActive == sharedExpActive) {
		return true;
	}

	this->sharedExpActive = sharedExpActive;

	if (sharedExpActive) {
		SharedExpStatus_t sharedExpStatus = getSharedExperienceStatus();
		this->sharedExpEnabled = sharedExpStatus == SHAREDEXP_OK;
		currentLeader->sendTextMessage(MESSAGE_INFO_DESCR, getSharedExpReturnMessage(sharedExpStatus));
	} else {
		currentLeader->sendTextMessage(MESSAGE_INFO_DESCR, "Shared Experience has been deactivated.");
	}

	updateAllPartyIcons();
	return true;
}

void Party::shareExperience(uint64_t experience, const std::shared_ptr<Creature>& source /* = nullptr*/)
{
	const auto lifetime = weak_from_this().lock();
	uint64_t shareExperience = experience;
	g_events->eventPartyOnShareExperience(this, shareExperience);
	if (disbanding) {
		return;
	}

	// Per-player XP callbacks may change leadership, remove members or disband.
	// Keep stable recipients instead of iterating a vector that Lua can mutate.
	const auto currentLeader = leader.lock();
	const auto members = memberList;
	for (const auto& memberWeak : members) {
		if (disbanding) {
			return;
		}
		if (auto member = memberWeak.lock(); member && member != currentLeader &&
		    !member->isRemoved() && member->getParty() == this) {
			member->onGainSharedExperience(shareExperience, source);
		}
	}
	
	if (!disbanding && currentLeader && !currentLeader->isRemoved() && currentLeader->getParty() == this) {
		currentLeader->onGainSharedExperience(shareExperience, source);
	}
}

bool Party::canUseSharedExperience(const Player* player) const
{
	return getMemberSharedExperienceStatus(player) == SHAREDEXP_OK;
}

SharedExpStatus_t Party::getMemberSharedExperienceStatus(const Player* player) const
{
	if (memberList.empty()) {
		return SHAREDEXP_EMPTYPARTY;
	}

	auto currentLeader = leader.lock();
	if (!currentLeader) return SHAREDEXP_MEMBERINACTIVE;

	uint32_t highestLevel = currentLeader->getLevel();
	for (const auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			if (member->getLevel() > highestLevel) {
				highestLevel = member->getLevel();
			}
		}
	}

	uint32_t minLevel = static_cast<uint32_t>(std::ceil((static_cast<float>(highestLevel) * 2) / 3));
	if (player->getLevel() < minLevel) {
		return SHAREDEXP_LEVELDIFFTOOLARGE;
	}

	const int32_t range  = getInteger(ConfigManager::EXP_SHARE_RANGE);
	const int32_t floors = getInteger(ConfigManager::EXP_SHARE_FLOORS);

	if (!currentLeader->getPosition().isInRange(player->getPosition(), range, range, floors)) {
		return SHAREDEXP_TOOFARAWAY;
	}

	if (!player->hasFlag(PlayerFlag_NotGainInFight)) {
		// check if the player has healed/attacked anything recently
		auto it = ticksMap.find(player->getID());
		if (it == ticksMap.end()) {
			return SHAREDEXP_MEMBERINACTIVE;
		}

		uint64_t timeDiff = OTSYS_TIME() - it->second;
		if (timeDiff > static_cast<uint64_t>(getInteger(ConfigManager::PZ_LOCKED))) {
			return SHAREDEXP_MEMBERINACTIVE;
		}
	}
	return SHAREDEXP_OK;
}

SharedExpStatus_t Party::getSharedExperienceStatus()
{
	auto currentLeader = leader.lock();
	if (!currentLeader) return SHAREDEXP_MEMBERINACTIVE;

	SharedExpStatus_t leaderStatus = getMemberSharedExperienceStatus(currentLeader.get());
	if (leaderStatus != SHAREDEXP_OK) {
		return leaderStatus;
	}

	for (auto& memberWeak : memberList) {
		if (const auto memberRef = memberWeak.lock(); Player* member = memberRef.get()) {
			SharedExpStatus_t memberStatus = getMemberSharedExperienceStatus(member);
			if (memberStatus != SHAREDEXP_OK) {
				return memberStatus;
			}
		}
	}
	return SHAREDEXP_OK;
}

void Party::updatePlayerTicks(Player* player, uint32_t points)
{
	if (points != 0 && !player->hasFlag(PlayerFlag_NotGainInFight)) {
		ticksMap[player->getID()] = OTSYS_TIME();
		updateSharedExperience();
	}
}

void Party::clearPlayerPoints(Player* player)
{
	auto it = ticksMap.find(player->getID());
	if (it != ticksMap.end()) {
		ticksMap.erase(it);
		updateSharedExperience();
	}
}

bool Party::canOpenCorpse(uint32_t ownerId) const
{
	if (auto player = g_game.getPlayerByID(ownerId)) {
		auto currentLeader = leader.lock();
		if (currentLeader && currentLeader->getID() == ownerId) return true;
		return player->getParty() == this;
	}
	return false;
}

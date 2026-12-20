// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include <algorithm>

#include "guild.h"
#include "game.h"
#include "house.h"
#include "save_manager.h"
#include "tools.h"

extern Game g_game;

namespace {

std::mutex blockedGuildBanksMutex;
std::unordered_set<uint32_t> blockedGuildBanks;

int32_t parseInt32OrZero(std::string_view value)
{
	try {
		return std::stoi(std::string(value));
	} catch (...) {
		return 0;
	}
}

int64_t parseInt64OrZero(std::string_view value)
{
	try {
		return std::stoll(std::string(value));
	} catch (...) {
		return 0;
	}
}

uint64_t parseUint64OrZero(std::string_view value)
{
	try {
		return std::stoull(std::string(value));
	} catch (...) {
		return 0;
	}
}

std::string guildWorldFilter()
{
	return g_game.isMultiWorldEnabled() ? fmt::format(" AND `world_id` = {:d}", g_game.getCurrentWorldId()) : "";
}

struct GuildWarRefreshContext {
	Guild_ptr guild;
	PlayerRefVector members;
	bool temporaryGuild = false;
};

GuildWarRefreshContext prepareGuildWarRefreshContext(uint32_t guildId)
{
	GuildWarRefreshContext context;
	context.guild = g_game.getGuild(guildId);

	if (!context.guild) {
		context.guild = IOGuild::loadGuild(guildId);
		if (context.guild) {
			g_game.addGuild(context.guild);
			context.temporaryGuild = true;
		}
	}

	auto addMember = [&context](const std::shared_ptr<Player>& member) {
		if (!member || member->isRemoved()) {
			return;
		}

		const uint32_t memberId = member->getID();
		const bool exists = std::any_of(context.members.begin(), context.members.end(),
		                                [memberId](const std::shared_ptr<Player>& existing) {
			                                return existing && existing->getID() == memberId;
		                                });
		if (exists) {
			return;
		}

		context.members.push_back(member);
	};

	if (context.guild) {
		for (const auto& member : context.guild->getMembersOnlineRefs()) {
			addMember(member);
		}
	}

	for (const auto& onlinePlayer : g_game.getPlayers()) {
		if (!onlinePlayer) {
			continue;
		}

		const auto& onlinePlayerGuild = onlinePlayer->getGuild();
		if (onlinePlayerGuild && onlinePlayerGuild->getId() == guildId) {
			addMember(g_game.getPlayerSharedByID(onlinePlayer->getID()));
		}
	}

	return context;
}

void refreshWarStateForGuilds(uint32_t firstGuildId, uint32_t secondGuildId)
{
	auto firstContext = prepareGuildWarRefreshContext(firstGuildId);
	auto secondContext = prepareGuildWarRefreshContext(secondGuildId);

	PlayerRefVector membersToRefresh;
	membersToRefresh.reserve(firstContext.members.size() + secondContext.members.size());
	membersToRefresh.insert(membersToRefresh.end(), firstContext.members.begin(), firstContext.members.end());
	membersToRefresh.insert(membersToRefresh.end(), secondContext.members.begin(), secondContext.members.end());

	for (const auto& member : membersToRefresh) {
		if (member && !member->isRemoved()) {
			member->reloadWarList(true);
		}
	}

	for (const auto& member : membersToRefresh) {
		if (member && !member->isRemoved()) {
			g_game.updateCreatureEmblem(member.get());
		}
	}

	if (firstContext.temporaryGuild && firstContext.guild && firstContext.guild->getMembersOnlineRefs().empty()) {
		g_game.removeGuild(firstContext.guild->getId());
	}

	if (secondContext.temporaryGuild && secondContext.guild && secondContext.guild->getMembersOnlineRefs().empty()) {
		g_game.removeGuild(secondContext.guild->getId());
	}
}

} // namespace

void Guild::addMember(Player* player)
{
	if (!player) {
		return;
	}

	const uint32_t playerId = player->getID();

	std::erase_if(membersOnline, [](const auto& weakPlayer) {
		auto member = weakPlayer.lock();
		return !member || member->isRemoved();
	});

	if (std::any_of(membersOnline.begin(), membersOnline.end(), [playerId](const auto& weakPlayer) {
			auto member = weakPlayer.lock();
			return member && member->getID() == playerId;
		})) {
		return;
	}

	auto weakPlayer = g_game.getPlayerWeakRef(player);
	if (!weakPlayer.expired()) {
		membersOnline.push_back(weakPlayer);
	}
}

void Guild::removeMember(Player* player)
{
	const uint32_t playerId = player ? player->getID() : 0;

	std::erase_if(membersOnline, [playerId](const auto& weakPlayer) {
		auto member = weakPlayer.lock();
		return !member || member->isRemoved() || (playerId != 0 && member->getID() == playerId);
	});

	if (membersOnline.empty()) {
		g_game.removeGuild(id);
	}
}

PlayerRefVector Guild::getMembersOnlineRefs() const
{
	PlayerRefVector result;
	result.reserve(membersOnline.size());

	for (const auto& weakPlayer : membersOnline) {
		auto player = weakPlayer.lock();
		if (!player || player->isRemoved()) {
			continue;
		}

		result.push_back(std::move(player));
	}

	return result;
}

void Guild::addRank(uint32_t rankId, std::string_view rankName, uint8_t level)
{
	ranks.emplace_back(std::make_shared<GuildRank>(rankId, rankName, level));
}

GuildRank_ptr Guild::getRankById(uint32_t rankId) const
{
	for (auto& rank : ranks) {
		if (rank->id == rankId) {
			return rank;
		}
	}
	return nullptr;
}

GuildRank_ptr Guild::getRankByName(std::string_view name) const
{
	for (auto& rank : ranks) {
		if (caseInsensitiveEqual(rank->name, name)) {
			return rank;
		}
	}
	return nullptr;
}

GuildRank_ptr Guild::getRankByLevel(uint8_t level) const
{
	for (auto& rank : ranks) {
		if (rank->level == level) {
			return rank;
		}
	}
	return nullptr;
}

void IOGuild::blockBankBalance(uint32_t guildId)
{
	std::scoped_lock lock{blockedGuildBanksMutex};
	if (blockedGuildBanks.insert(guildId).second) {
		LOG_CRITICAL("[Guild] Commit outcome unknown for guild {}. Bank writes are blocked until restart.", guildId);
	}
}

bool IOGuild::isBankBalanceBlocked(uint32_t guildId)
{
	std::scoped_lock lock{blockedGuildBanksMutex};
	return blockedGuildBanks.contains(guildId);
}

uint64_t Guild::getBankBalance() const
{
	if (!bankBalance) {
		refreshBankBalance();
	}
	return bankBalance.value_or(0);
}

void Guild::refreshBankBalance() const
{
	if (DBResult_ptr result = Database::getInstance().storeQuery(
	        fmt::format("SELECT `balance` FROM `guilds` WHERE `id` = {:d}", id))) {
		bankBalance = result->getNumber<uint64_t>("balance");
	} else {
		bankBalance.reset();
	}
}

bool Guild::transferLeadership(Player& leader, uint32_t targetGuid)
{
	const auto leaderGuid = leader.getGUID();
	const auto leaderRank = getRankByLevel(3);
	const auto viceRank = getRankByLevel(2);
	if (leaderGuid != ownerGUID || leader.getGuild().get() != this || targetGuid == 0 ||
	    targetGuid == leaderGuid || !leaderRank || !viceRank) {
		return false;
	}

	auto& db = Database::getInstance();
	const auto saved = g_saveManager.savePlayersAtomic({}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `ownerid` = {} WHERE `id` = {} AND `ownerid` = {}",
		                                   targetGuid, id, leaderGuid)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "UPDATE `guild_membership` SET `rank_id` = {} WHERE `guild_id` = {} AND `player_id` = {} AND `rank_id` = {}",
		           viceRank->id, id, leaderGuid, leaderRank->id)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "UPDATE `guild_membership` SET `rank_id` = {} WHERE `guild_id` = {} AND `player_id` = {} AND `rank_id` <> {}",
		           leaderRank->id, id, targetGuid, leaderRank->id)) &&
		       db.getAffectedRows() == 1;
	});
	if (saved == SaveManager::AtomicSaveResult::Indeterminate) {
		g_saveManager.quarantinePlayer(leaderGuid, "guild-leadership", true);
		g_saveManager.quarantinePlayer(targetGuid, "guild-leadership", true);
	}
	if (saved != SaveManager::AtomicSaveResult::Committed) {
		return false;
	}

	ownerGUID = targetGuid;
	leader.setGuildRank(viceRank);
	if (const auto target = g_game.getPlayerByGUID(targetGuid); target && target->getGuild().get() == this) {
		target->setGuildRank(leaderRank);
	}
	return true;
}

bool Guild::addBankBalance(uint64_t amount)
{
	if (amount == 0 || IOGuild::isBankBalanceBlocked(id)) {
		return false;
	}
	Database& db = Database::getInstance();
	if (!db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` + {} WHERE `id` = {}", amount, id))) {
		// block only when the outcome is unknown (connection lost after send); a definite
		// failure before the statement was sent leaves the bank usable
		if (db.lastFailureIndeterminate()) {
			IOGuild::blockBankBalance(id);
		}
		return false;
	}
	const bool applied = db.getAffectedRows() == 1;
	refreshBankBalance();
	return applied;
}

bool Guild::removeBankBalance(uint64_t amount)
{
	if (amount == 0 || IOGuild::isBankBalanceBlocked(id)) {
		return false;
	}
	Database& db = Database::getInstance();
	if (!db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` - {} WHERE `id` = {} AND `balance` >= {}",
	                                 amount, id, amount))) {
		if (db.lastFailureIndeterminate()) {
			IOGuild::blockBankBalance(id);
		}
		return false;
	}
	const bool applied = db.getAffectedRows() == 1;
	refreshBankBalance();
	return applied;
}

bool Guild::depositFromPlayer(Player* player, uint64_t amount)
{
	if (!player || amount == 0 || IOGuild::isBankBalanceBlocked(id)) {
		return false;
	}
	const uint64_t playerBalance = player->getBankBalance();
	if (playerBalance < amount) {
		return false;
	}

	Database& db = Database::getInstance();
	player->setBankBalance(playerBalance - amount);
	const auto result = g_saveManager.savePlayersAtomic({player}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` + {} WHERE `id` = {}", amount, id)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `player_associated`, `type`, `category`, `balance`, `time`) "
		           "VALUES ({}, {}, 'DEPOSIT', 'CONTRIBUTION', {}, {})",
		           id, player->getGUID(), amount, time(nullptr)));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		refreshBankBalance();
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Failed) {
		player->setBankBalance(playerBalance);
	} else {
		// Indeterminate: never refund, the commit may have happened
		IOGuild::blockBankBalance(id);
	}
	return false;
}

bool Guild::depositCashFromPlayer(Player* player, uint64_t amount)
{
	if (!player || amount == 0 || IOGuild::isBankBalanceBlocked(id) || player->getMoney() < amount ||
	    !g_saveManager.canSavePlayersSync({player})) {
		return false;
	}

	Database& db = Database::getInstance();
	const uint64_t playerBalance = player->getBankBalance();
	HouseItemMoves cashMoves;
	uint64_t change = 0;
	if (!g_game.removeMoney(player, amount, 0, &cashMoves, &change)) {
		return false;
	}
	if (change > std::numeric_limits<uint64_t>::max() - playerBalance) {
		return false;
	}
	if (change != 0) {
		player->setBankBalance(playerBalance + change);
	}
	const auto result = g_saveManager.savePlayersAtomic({player}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` + {} WHERE `id` = {}", amount, id)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `player_associated`, `type`, `category`, `balance`, `time`) "
		           "VALUES ({}, {}, 'DEPOSIT', 'CONTRIBUTION', {}, {})",
		           id, player->getGUID(), amount, time(nullptr)));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		cashMoves.commit();
		refreshBankBalance();
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Failed) {
		player->setBankBalance(playerBalance); // cashMoves rolls the cash back on scope exit
	} else {
		// Indeterminate: never refund, the commit may have happened
		cashMoves.discard();
		IOGuild::blockBankBalance(id);
	}
	return false;
}

bool Guild::withdrawToPlayer(Player* player, uint64_t amount, uint32_t actorGuid)
{
	if (!player || amount == 0 || IOGuild::isBankBalanceBlocked(id)) {
		return false;
	}

	Database& db = Database::getInstance();
	const uint64_t playerBalance = player->getBankBalance();
	if (amount > std::numeric_limits<uint64_t>::max() - playerBalance) {
		return false;
	}
	player->setBankBalance(playerBalance + amount);
	const auto result = g_saveManager.savePlayersAtomic({player}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` - {} WHERE `id` = {} AND `balance` >= {}",
		                                   amount, id, amount)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `player_associated`, `type`, `balance`, `time`) "
		           "VALUES ({}, {}, 'WITHDRAW', {}, {})",
		           id, actorGuid != 0 ? actorGuid : player->getGUID(), amount, time(nullptr)));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		refreshBankBalance();
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Failed) {
		player->setBankBalance(playerBalance);
	} else {
		IOGuild::blockBankBalance(id);
	}
	return false;
}

bool Guild::transferToPlayerBank(uint32_t targetGuid, uint64_t amount, uint32_t actorGuid)
{
	if (amount == 0 || targetGuid == 0 || IOGuild::isBankBalanceBlocked(id)) {
		return false;
	}
	if (const auto target = g_game.getPlayerByGUID(targetGuid)) {
		// online recipient: its snapshot commits together with the guild debit
		Player& targetPlayer = *target;
		return withdrawToPlayer(&targetPlayer, amount, actorGuid);
	}
	if (g_saveManager.isPlayerPersistenceBusy(targetGuid)) {
		// logging in or with a pending flush: a direct row update could be overwritten
		return false;
	}

	Database& db = Database::getInstance();
	const auto result = g_saveManager.savePlayersAtomic({}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` - {} WHERE `id` = {} AND `balance` >= {}",
		                                   amount, id, amount)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format("UPDATE `players` SET `balance` = `balance` + {} WHERE `id` = {}", amount,
		                                   targetGuid)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `player_associated`, `type`, `balance`, `time`) "
		           "VALUES ({}, {}, 'WITHDRAW', {}, {})",
		           id, actorGuid, amount, time(nullptr)));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		refreshBankBalance();
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Indeterminate) {
		// never refund: the commit may have happened
		IOGuild::blockBankBalance(id);
	}
	return false;
}

bool Guild::transferBankBalanceTo(Guild& target, uint64_t amount, uint32_t playerGuid)
{
	if (amount == 0 || id == target.id || IOGuild::isBankBalanceBlocked(id) || IOGuild::isBankBalanceBlocked(target.id)) {
		return false;
	}

	Database& db = Database::getInstance();
	const time_t now = time(nullptr);
	const auto result = g_saveManager.savePlayersAtomic({}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` - {} WHERE `id` = {} AND `balance` >= {}",
		                                   amount, id, amount)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` + {} WHERE `id` = {}", amount, target.id)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `guild_associated`, `player_associated`, `type`, `balance`, `time`) "
		           "VALUES ({}, {}, {}, 'WITHDRAW', {}, {}), ({}, {}, {}, 'DEPOSIT', {}, {})",
		           id, target.id, playerGuid, amount, now, target.id, id, playerGuid, amount, now));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		refreshBankBalance();
		target.refreshBankBalance();
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Indeterminate) {
		IOGuild::blockBankBalance(id);
		IOGuild::blockBankBalance(target.id);
	}
	return false;
}

bool Guild::transferBankBalanceToId(uint32_t targetId, uint64_t amount, uint32_t playerGuid)
{
	if (amount == 0 || id == targetId || IOGuild::isBankBalanceBlocked(id) || IOGuild::isBankBalanceBlocked(targetId)) {
		return false;
	}

	Database& db = Database::getInstance();
	const time_t now = time(nullptr);
	const auto result = g_saveManager.savePlayersAtomic({}, [&] {
		return db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` - {} WHERE `id` = {} AND `balance` >= {}",
		                                   amount, id, amount)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format("UPDATE `guilds` SET `balance` = `balance` + {} WHERE `id` = {}", amount, targetId)) &&
		       db.getAffectedRows() == 1 &&
		       db.executeQuery(fmt::format(
		           "INSERT INTO `guild_transactions` (`guild_id`, `guild_associated`, `player_associated`, `type`, `balance`, `time`) "
		           "VALUES ({}, {}, {}, 'WITHDRAW', {}, {}), ({}, {}, {}, 'DEPOSIT', {}, {})",
		           id, targetId, playerGuid, amount, now, targetId, id, playerGuid, amount, now));
	});
	if (result == SaveManager::AtomicSaveResult::Committed) {
		refreshBankBalance();
		if (auto loaded = g_game.getGuild(targetId)) {
			loaded->refreshBankBalance();
		}
		return true;
	}
	if (result == SaveManager::AtomicSaveResult::Indeterminate) {
		IOGuild::blockBankBalance(id);
		IOGuild::blockBankBalance(targetId);
	}
	return false;
}

Guild_ptr IOGuild::loadGuild(uint32_t guildId)
{
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `name`, `balance`, `ownerid` FROM `guilds` WHERE `id` = {:d}{:s}", guildId, guildWorldFilter()));
	if (!result) {
		return nullptr;
	}

	const auto& guild = std::make_shared<Guild>(guildId, result->getString("name"));

	guild->loadBankBalance(result->getNumber<uint64_t>("balance"));
	guild->setOwnerGUID(result->getNumber<uint32_t>("ownerid"));

	if (auto ranksResult = db.storeQuery(
	        fmt::format("SELECT `id`, `name`, `level` FROM `guild_ranks` WHERE `guild_id` = {:d}", guildId))) {
		do {
			guild->addRank(ranksResult->getNumber<uint32_t>("id"), ranksResult->getString("name"),
			               ranksResult->getNumber<uint16_t>("level"));
		} while (ranksResult->next());
	}

	return guild;
}

uint32_t IOGuild::getGuildIdByName(std::string_view name)
{
	Database& db = Database::getInstance();

	DBResult_ptr result =
	    db.storeQuery(fmt::format("SELECT `id` FROM `guilds` WHERE `name` = {:s}{:s}", db.escapeString(name), guildWorldFilter()));
	if (!result) {
		return 0;
	}
	return result->getNumber<uint32_t>("id");
}

std::string IOGuild::getGuildNameById(uint32_t id)
{
	Database& db = Database::getInstance();
	DBResult_ptr result = db.storeQuery(fmt::format("SELECT `name` FROM `guilds` WHERE `id` = {:d}{:s}", id, guildWorldFilter()));
	if (!result) {
		return "";
	}
	return std::string(result->getString("name"));
}

void IOGuild::guildWar(Player* player, const std::string& param)
{
	auto guild = player->getGuild();
	if (!guild) {
		player->sendCancelMessage("You need to be in a guild in order to execute this talkaction.");
		return;
	}

	if (player->getGuildRank()->level < 3) {
		player->sendCancelMessage("You need to be a guild leader to execute war commands.");
		return;
	}

	std::vector<std::string_view> t = explodeString(param, ",");
	if (t.size() < 2) {
		player->sendCancelMessage("Not enough param(s).");
		return;
	}

	std::string action(t[0]);
	std::string enemyNameStr(t[1]);
	trimString(enemyNameStr);

	uint32_t enemyId = getGuildIdByName(enemyNameStr);
	if (enemyId == 0) {
		player->sendCancelMessage("Enemy guild not found.");
		return;
	}

	if (enemyId == guild->getId()) {
		player->sendCancelMessage("You cannot start a war with your own guild.");
		return;
	}

	std::string enemyName = getGuildNameById(enemyId);

	Database& db = Database::getInstance();
	std::ostringstream query;

	if (action == "invite") {
		if (t.size() < 3) {
			player->sendCancelMessage("Invalid param(s) for invite.");
			return;
		}

		// invite, target, fraglimit, money, duration
		int32_t fragLimit = parseInt32OrZero(t[2]);
		int64_t payment = 0;
		int32_t durationDays = 3;

		if (t.size() >= 5) {
			payment = parseInt64OrZero(t[3]);
			durationDays = parseInt32OrZero(t[4]);
		}

		// Validate frag limit
		int32_t minFragLimit = getInteger(ConfigManager::GUILD_WAR_MIN_FRAG_LIMIT);
		int32_t maxFragLimit = getInteger(ConfigManager::GUILD_WAR_MAX_FRAG_LIMIT);
		
		if (fragLimit < minFragLimit || fragLimit > maxFragLimit) {
			player->sendCancelMessage(fmt::format("Frag limit must be between {:d} and {:d}.", minFragLimit, maxFragLimit));
			return;
		}

		if (guild->getBankBalance() < static_cast<uint64_t>(payment)) {
			player->sendCancelMessage("Your guild balance is too low.");
			return;
		}

		if (player->isInWarList(enemyId)) {
			player->sendCancelMessage("You are already in war with this guild.");
			return;
		}

		DBResult_ptr checkResult = db.storeQuery(fmt::format("SELECT `id` FROM `guild_wars` WHERE (`guild1` = {:d} AND `guild2` = {:d}) AND `status` = 0{:s}", guild->getId(), enemyId, guildWorldFilter()));
		if (checkResult) {
			player->sendCancelMessage("You have already invited this guild.");
			return;
		}

		query << "INSERT INTO `guild_wars` (`guild1`, `guild2`, `name1`, `name2`, `status`, `started`, `ended`, `fraglimit`, `payment";
		if (g_game.isMultiWorldEnabled()) {
			query << "`, `world_id";
		}
		query << "`) VALUES ("
			  << guild->getId() << ", " << enemyId << ", " << db.escapeString(guild->getName()) << ", " << db.escapeString(enemyName) 
			  << ", 0, " << std::time(nullptr) << ", " << (std::time(nullptr) + (durationDays * 86400)) << ", " << fragLimit << ", " << payment;
		if (g_game.isMultiWorldEnabled()) {
			query << ", " << g_game.getCurrentWorldId();
		}
		query << ')';
		
		if (db.executeQuery(query.str())) {
			g_game.broadcastMessage(fmt::format("{:s} has invited {:s} to war with {:d} frag limit.", guild->getName(), enemyName, fragLimit), MESSAGE_EVENT_ORANGE);
		}

	} else {
		// all other actions require looking up the war entry
		DBResult_ptr result = db.storeQuery(fmt::format("SELECT `id`, `guild1`, `guild2`, `status`, `started`, `ended`, `payment`, `fraglimit` FROM `guild_wars` WHERE ((`guild1` = {:d} AND `guild2` = {:d}) OR (`guild1` = {:d} AND `guild2` = {:d})) AND `status` IN (0, 1){:s}", guild->getId(), enemyId, enemyId, guild->getId(), guildWorldFilter()));
		
		if (!result) {
			player->sendCancelMessage("There is no active invitation or war with this guild.");
			return;
		}

		uint32_t warId = result->getNumber<uint32_t>("id");
		uint32_t guild1 = result->getNumber<uint32_t>("guild1");
		// uint32_t guild2 = result->getNumber<uint32_t>("guild2");
		int status = result->getNumber<int>("status");
		time_t started = result->getNumber<time_t>("started");
		time_t ended = result->getNumber<time_t>("ended");
		uint64_t payment = result->getNumber<uint64_t>("payment");
		// int32_t fragLimit = result->getNumber<int32_t>("fraglimit");

		std::string msg = "";
		std::ostringstream updateQuery;
		updateQuery << "UPDATE `guild_wars` SET ";

		if (action == "accept") {
			if (status != 0) {
				player->sendCancelMessage("The war is already active.");
				return;
			}

			if (guild1 == guild->getId()) {
				player->sendCancelMessage("You cannot accept your own invitation.");
				return;
			}

			if (guild->getBankBalance() < payment) {
				player->sendCancelMessage("Your guild balance is too low to accept this war.");
				return;
			}
			
			// Transfer payment logic could go here if payments are immediate, but usually stored for end.
			// Just updating status for now as requested.

			time_t originalDuration = (ended > started) ? (ended - started) : 0;
			time_t newEnd = (originalDuration > 0) ? (std::time(nullptr) + originalDuration) : 0;

			updateQuery << "`status` = 1, `started` = " << std::time(nullptr) << ", `ended` = " << newEnd;
			msg = fmt::format("accepted the war against {:s}.", enemyName);
			updateQuery << " WHERE `id` = " << warId << guildWorldFilter();
			
			if (db.executeQuery(updateQuery.str())) {
				g_game.broadcastMessage(fmt::format("{:s} has {:s}", guild->getName(), msg), MESSAGE_EVENT_ORANGE);
				refreshWarStateForGuilds(guild->getId(), enemyId);
			}
			return;
			
		} else if (action == "reject") {
			if (status != 0) {
				player->sendCancelMessage("You cannot reject an active war.");
				return;
			}
			if (guild1 == guild->getId()) {
				player->sendCancelMessage("You cannot reject your own invitation. Use cancel.");
				return;
			}
			
			updateQuery << "`status` = 2, `ended` = " << std::time(nullptr);
			msg = fmt::format("rejected the war invitation from {:s}.", enemyName);

		} else if (action == "cancel") {
			if (status != 0) {
				player->sendCancelMessage("You cannot cancel an active war.");
				return;
			}
			if (guild1 != guild->getId()) {
				player->sendCancelMessage("You cannot cancel an invitation you didn't send. Use reject.");
				return;
			}

			updateQuery << "`status` = 3, `ended` = " << std::time(nullptr);
			msg = fmt::format("canceled the war invitation to {:s}.", enemyName);

		} else if (action == "end") {
			if (status != 1) {
				player->sendCancelMessage("This war is not active.");
				return;
			}
			
			// This logic handles "force end" or "surrender" depending on implementation.
			// Setting status to 5 (ended).
			updateQuery << "`status` = 5, `ended` = " << std::time(nullptr);
			msg = fmt::format("ended the war with {:s}.", enemyName);
			updateQuery << " WHERE `id` = " << warId << guildWorldFilter();
			
			if (db.executeQuery(updateQuery.str())) {
				g_game.broadcastMessage(fmt::format("{:s} has {:s}", guild->getName(), msg), MESSAGE_EVENT_ORANGE);
				refreshWarStateForGuilds(guild->getId(), enemyId);
			}
			return;
		
		} else {
			player->sendCancelMessage("Unknown action.");
			return;
		}

		updateQuery << " WHERE `id` = " << warId << guildWorldFilter();
		if (db.executeQuery(updateQuery.str())) {
			g_game.broadcastMessage(fmt::format("{:s} has {:s}", guild->getName(), msg), MESSAGE_EVENT_ORANGE);
		}
	}
}

void IOGuild::guildBalance(Player* player, const std::string& param)
{
	auto guild = player->getGuild();
	if (!guild) {
		player->sendCancelMessage("You are not in a guild.");
		return;
	}

	std::vector<std::string_view> t = explodeString(param, " ");
	if (t.empty()) {
		player->sendChannelMessage("", "Invalid param.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
		return;
	}

	std::string action(t[0]);
	trimString(action);
	
	if (action == "donate") {
		if (t.size() < 2) {
			player->sendChannelMessage("", "Usage: /balance donate amount", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		
		const uint64_t amount = parseUint64OrZero(t[1]);
		if (amount == 0) {
			player->sendChannelMessage("", "Invalid amount.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		if (player->getBankBalance() < amount) {
			player->sendChannelMessage("", "You do not have enough money in your bank account.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}

		if (!guild->depositFromPlayer(player, amount)) {
			player->sendChannelMessage("", "The guild bank is temporarily unavailable.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		player->sendChannelMessage("", fmt::format("You have donated {:d} gold to the guild balance.", amount), TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
		
	} else if (action == "pick") {
		const auto rank = player->getGuildRank();
		if (!rank || rank->level < 3) {
			player->sendChannelMessage("", "Only leader can pick money.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		
		if (t.size() < 2) {
			player->sendChannelMessage("", "Usage: /balance pick amount", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		
		const uint64_t amount = parseUint64OrZero(t[1]);
		if (amount == 0) {
			player->sendChannelMessage("", "Invalid amount.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		if (!guild->withdrawToPlayer(player, amount)) {
			player->sendChannelMessage("", "The guild bank is temporarily unavailable.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
			return;
		}
		player->sendChannelMessage("", fmt::format("You have picked {:d} gold from the guild balance.", amount), TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);

	} else {
		player->sendChannelMessage("", "Unknown action. Use donate or pick.", TALKTYPE_CHANNEL_R1, CHANNEL_GUILD);
	}
}

void IOGuild::registerGuildWarKill(Player* killer, Player* victim)
{
	if (!killer || !victim) {
		return;
	}

	auto killerGuild = killer->getGuild();
	auto victimGuild = victim->getGuild();

	if (!killerGuild || !victimGuild) {
		return;
	}

	if (killerGuild->getId() == victimGuild->getId()) {
		return;
	}

	Database& db = Database::getInstance();
	
	// Check if there's an active war between these guilds
	DBResult_ptr warResult = db.storeQuery(fmt::format(
		"SELECT `id`, `guild1`, `guild2`, `name1`, `name2`, `fraglimit` FROM `guild_wars` "
		"WHERE ((`guild1` = {:d} AND `guild2` = {:d}) OR (`guild1` = {:d} AND `guild2` = {:d})) "
		"AND `status` = 1{:s}",
		killerGuild->getId(), victimGuild->getId(), victimGuild->getId(), killerGuild->getId(), guildWorldFilter()
	));

	if (!warResult) {
		return;
	}

	uint32_t warId = warResult->getNumber<uint32_t>("id");
	uint32_t guild1 = warResult->getNumber<uint32_t>("guild1");
	uint32_t guild2 = warResult->getNumber<uint32_t>("guild2");
	std::string guild1Name(warResult->getString("name1"));
	std::string guild2Name(warResult->getString("name2"));
	int32_t fragLimit = warResult->getNumber<int32_t>("fraglimit");

	// Register the kill
	std::ostringstream query;
	query << "INSERT INTO `guild_war_kills` (`war_id`, `killer_guild`, `killer`, `victim`, `time";
	if (g_game.isMultiWorldEnabled()) {
		query << "`, `world_id";
	}
	query << "`) VALUES ("
		  << warId << ", " << killerGuild->getId() << ", " << killer->getGUID() << ", " 
		  << victim->getGUID() << ", " << std::time(nullptr);
	if (g_game.isMultiWorldEnabled()) {
		query << ", " << g_game.getCurrentWorldId();
	}
	query << ')';
	
	if (!db.executeQuery(query.str())) {
		return;
	}

	// Get current score
	DBResult_ptr scoreResult = db.storeQuery(fmt::format(
		"SELECT "
		"(SELECT COUNT(*) FROM `guild_war_kills` WHERE `war_id` = {:d} AND `killer_guild` = {:d}{:s}) as guild1_kills, "
		"(SELECT COUNT(*) FROM `guild_war_kills` WHERE `war_id` = {:d} AND `killer_guild` = {:d}{:s}) as guild2_kills",
		warId, guild1, guildWorldFilter(), warId, guild2, guildWorldFilter()
	));

	if (!scoreResult) {
		return;
	}

	int32_t guild1Kills = scoreResult->getNumber<int32_t>("guild1_kills");
	int32_t guild2Kills = scoreResult->getNumber<int32_t>("guild2_kills");

	// Announce the kill if enabled
	if (getBoolean(ConfigManager::GUILD_WAR_ANNOUNCE_KILLS)) {
		g_game.broadcastMessage(
			fmt::format("[Guild War] {:s} killed {:s}. Score: {:s} [{:d}] vs {:s} [{:d}] (Limit: {:d})",
				killer->getName(), victim->getName(),
				guild1Name, guild1Kills, guild2Name, guild2Kills, fragLimit),
			MESSAGE_EVENT_ORANGE
		);
	}

	// Check if war is finished
	if (guild1Kills >= fragLimit || guild2Kills >= fragLimit) {
		uint32_t winnerGuild = (guild1Kills >= fragLimit) ? guild1 : guild2;
		std::string winnerName = (guild1Kills >= fragLimit) ? guild1Name : guild2Name;

		// Update war status
		std::ostringstream updateQuery;
		updateQuery << "UPDATE `guild_wars` SET `status` = 4, `ended` = " << std::time(nullptr) 
					<< " WHERE `id` = " << warId << guildWorldFilter();
		db.executeQuery(updateQuery.str());

		g_game.broadcastMessage(
			fmt::format("[Guild War] {:s} has won the war against {:s}! Final score: {:d} - {:d}",
				winnerName, (winnerGuild == guild1 ? guild2Name : guild1Name),
				(winnerGuild == guild1 ? guild1Kills : guild2Kills),
				(winnerGuild == guild1 ? guild2Kills : guild1Kills)),
			MESSAGE_EVENT_ORANGE
		);

		refreshWarStateForGuilds(killerGuild->getId(), victimGuild->getId());
	}
}

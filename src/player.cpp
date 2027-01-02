// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "bed.h"
#include "bestiary_charm.h"
#include "chat.h"
#include "combat.h"
#include "configmanager.h"
#include "creatureevent.h"
#include "database.h"
#include "equipment_combat_bonus.h"
#include "events.h"
#include "familiar.h"
#include "game.h"
#include "party.h"
#include "house.h"
#include "iologindata.h"
#include "instance_utils.h"
#include "inbox.h"
#include "kv/kv.h"
#include "monster.h"
#include "movement.h"
#include "npc.h"
#include "party.h"
#include "protocollogin.h"
#include "rewardchest.h"
#include "databasetasks.h"
#include "save_manager.h"
#include "market.h"
#include "scriptmanager.h"
#include "scheduler.h"
#include "spells.h"
#include "vocation.h"
#include "logger.h"
#include "loyalty.h"
#include "lootcollection.h"
#include <fmt/format.h>
#include <openssl/crypto.h>
#include <cstdlib>
#include "tools.h"
#include "unjustifiedkills.h"
#include "voice_chat.h"
#include "weapons.h"

extern Game g_game;
extern Vocations g_vocations;
extern DatabaseTasks g_databaseTasks;
extern std::unique_ptr<Spells> g_spells;

namespace {
constexpr uint32_t CHAIN_SYSTEM_STORAGE = 40001;

std::shared_ptr<Item> getSharedItem(Item* item)
{
	return item ? item->weak_from_this().lock() : nullptr;
}

bool accountManagerEmailLooksValid(const std::string& email)
{
	return email.find('@') != std::string::npos;
}

void logSharedItemLockFailure(std::string_view context, const Item* item)
{
	LOG_WARN("[Warning - {}] Failed to lock item shared ownership. item={}, id={}", context,
	         static_cast<const void*>(item), item ? item->getID() : 0);
}

std::shared_ptr<House> getSharedHouse(House* house)
{
	return house ? house->weak_from_this().lock() : nullptr;
}

std::shared_ptr<Npc> getSharedNpc(Npc* npc)
{
	return npc ? std::dynamic_pointer_cast<Npc>(npc->weak_from_this().lock()) : nullptr;
}

std::shared_ptr<Party> getSharedParty(Party* party)
{
	return party ? party->weak_from_this().lock() : nullptr;
}

bool playerIsMonkVocation(const Vocation* vocation)
{
	return vocation && (vocation->getId() == 9 || vocation->getFromVocation() == 9);
}

uint32_t getStanceConditionSubId(Stance_t stance)
{
	switch (stance) {
		case STANCE_PROTECTOR:
		case STANCE_BLOOD_RAGE:
			return AttrSubId_BloodRageProtector;
		case STANCE_DIVINE_DEFIANCE:
			return AttrSubId_DivineDefiance;
		case STANCE_SHARPSHOOTER:
			return AttrSubId_Sharpshooter;
		case STANCE_EXPOSE_WEAKNESS:
			return AttrSubId_SorcererExposeWeaknessAura;
		case STANCE_SAP_STRENGTH:
			return AttrSubId_SorcererSapStrengthAura;
		case STANCE_MASTER_OF_FLAMES:
			return AttrSubId_SorcererMasterOfFlames;
		case STANCE_MASTER_OF_THUNDER:
			return AttrSubId_SorcererMasterOfThunder;
		case STANCE_MASTER_OF_DECAY:
			return AttrSubId_SorcererMasterOfDecay;
		case STANCE_SHARED_CONSERVATION:
			return AttrSubId_DruidSharedConservation;
		case STANCE_ELEMENTAL_SYNTHESIS:
			return AttrSubId_DruidElementalSynthesis;
		default:
			return AttrSubId_None;
	}
}

uint16_t clampPreyDamagePercent(uint16_t value)
{
	return std::min<uint16_t>(value, 100);
}

void addClamped(int32_t& target, int64_t value)
{
	target = static_cast<int32_t>(std::clamp<int64_t>(static_cast<int64_t>(target) + value,
	                                                 std::numeric_limits<int32_t>::min(),
	                                                 std::numeric_limits<int32_t>::max()));
}

bool isOwnedInventoryItem(const Player* player, const Item* item)
{
	return player && item && item->getTopParent() == player;
}

bool isOwnedOrOpenContainer(const Player* player, const Container* container)
{
	if (!player || !container) {
		return false;
	}

	if (container->getTopParent() == player) {
		return true;
	}

	for (const auto& it : player->getOpenContainers()) {
		auto openContainer = it.second.container.lock();
		if (openContainer.get() == container) {
			return true;
		}
	}

	return false;
}

void addSpellAugmentBonus(ProficiencySpellAugmentBonus& bonus, Augment_t augmentType, double value)
{
	switch (augmentType) {
		case Augment_t::ManaCost:
			addClamped(bonus.manaCostPercent, std::lround(std::abs(value)));
			break;

		case Augment_t::BaseDamage:
			addClamped(bonus.damagePercent, std::lround(value * 100.0));
			break;

		case Augment_t::BaseHealing:
			addClamped(bonus.healingPercent, std::lround(value * 100.0));
			break;

		case Augment_t::Cooldown:
			addClamped(bonus.cooldownReduction, std::lround(std::abs(value) * 1000.0));
			break;

		case Augment_t::SecondaryGroupCooldown:
			addClamped(bonus.secondaryGroupCooldownReduction, std::lround(std::abs(value) * 1000.0));
			break;

		case Augment_t::DurationIncreased:
			addClamped(bonus.additionalDuration, std::lround(value));
			break;

		case Augment_t::AdditionalTargets:
			addClamped(bonus.additionalTargets, std::lround(value));
			break;

		case Augment_t::AffectedAreaEnlarged:
			addClamped(bonus.affectedAreaEnlarged, std::lround(value));
			break;

		case Augment_t::LifeLeech:
			addClamped(bonus.lifeLeech, std::lround(value * 10000.0));
			break;

		case Augment_t::ManaLeech:
			addClamped(bonus.manaLeech, std::lround(value * 10000.0));
			break;

		case Augment_t::CriticalExtraDamage:
			addClamped(bonus.criticalDamage, std::lround(value * 10000.0));
			break;

		case Augment_t::CriticalHitChance:
			addClamped(bonus.criticalChance, std::lround(value * 10000.0));
			break;

		default:
			break;
	}
}

bool isMantraCombatType(CombatType_t combatType)
{
	switch (combatType) {
		case COMBAT_ENERGYDAMAGE:
		case COMBAT_FIREDAMAGE:
		case COMBAT_EARTHDAMAGE:
		case COMBAT_ICEDAMAGE:
			return true;
		default:
			return false;
	}
}

int16_t getItemTypeMantraValue(const ItemType& itemType, CombatType_t combatType)
{
	if (!itemType.abilities) {
		return 0;
	}

	return itemType.abilities->mantraAbsorbValue[combatTypeToIndex(combatType)];
}

bool isDualWieldWeapon(const Item* item)
{
	if (!item || (item->getSlotPosition() & SLOTP_TWO_HAND)) {
		return false;
	}

	switch (item->getWeaponType()) {
		case WEAPON_AXE:
		case WEAPON_SWORD:
		case WEAPON_CLUB:
		case WEAPON_FIST:
			return true;

		default:
			return false;
	}
}

bool isDistanceWeaponWithQuiverPair(const Item* distanceWeapon, const Item* quiver)
{
	return distanceWeapon && quiver && distanceWeapon->getWeaponType() == WEAPON_DISTANCE &&
	       quiver->getWeaponType() == WEAPON_QUIVER;
}

int64_t getCustomAttributeInteger(const ItemAttributes::CustomAttribute* attr)
{
	if (!attr) {
		return 0;
	}

	if (const auto* value = std::get_if<int64_t>(&attr->value)) {
		return *value;
	}
	if (const auto* value = std::get_if<double>(&attr->value)) {
		return static_cast<int64_t>(*value);
	}
	if (const auto* value = std::get_if<bool>(&attr->value)) {
		return *value ? 1 : 0;
	}
	if (const auto* value = std::get_if<std::string>(&attr->value)) {
		std::string text = asTrimmedString(*value);
		if (text.empty()) {
			return 0;
		}
		if (caseInsensitiveEqual(text, "true")) {
			return 1;
		}
		if (caseInsensitiveEqual(text, "false")) {
			return 0;
		}

		try {
			size_t parsedLength = 0;
			int64_t parsedValue = std::stoll(text, &parsedLength, 10);
			return parsedLength == text.size() ? parsedValue : 0;
		} catch (const std::exception&) {
			return 0;
		}
	}

	return 0;
}
} // namespace

MuteCountMap Player::muteCountMap;

uint32_t Player::playerAutoID = 0x10000000;

// storedConditionList is now a per-instance member (see player.h)

Player::Player(ProtocolGame_ptr p) : Creature(), client(std::make_shared<ProtocolSpectator>(std::move(p))), lastPing(OTSYS_TIME()), lastPong(lastPing),
	m_weaponProficiency(std::make_unique<WeaponProficiency>(*this)),
	storeInbox(std::make_shared<StoreInbox>(ITEM_STORE_INBOX))
{
	storeInbox->setParent(this);
	experienceRate.fill(100);
}

void Player::clearPreyCombatBonuses()
{
	preyCombatBonuses.clear();
}

void Player::setPreyDamageBoost(std::string monsterName, uint16_t value)
{
	std::string normalizedName = asLowerCaseString(std::move(monsterName));
	if (normalizedName.empty()) {
		return;
	}

	auto it = preyCombatBonuses.find(normalizedName);
	if (value == 0) {
		if (it != preyCombatBonuses.end()) {
			it->second.damageBoost = 0;
			if (it->second.damageReduction == 0) {
				preyCombatBonuses.erase(it);
			}
		}
		return;
	}

	preyCombatBonuses[normalizedName].damageBoost = clampPreyDamagePercent(value);
}

void Player::setPreyDamageReduction(std::string monsterName, uint16_t value)
{
	std::string normalizedName = asLowerCaseString(std::move(monsterName));
	if (normalizedName.empty()) {
		return;
	}

	auto it = preyCombatBonuses.find(normalizedName);
	if (value == 0) {
		if (it != preyCombatBonuses.end()) {
			it->second.damageReduction = 0;
			if (it->second.damageBoost == 0) {
				preyCombatBonuses.erase(it);
			}
		}
		return;
	}

	preyCombatBonuses[normalizedName].damageReduction = clampPreyDamagePercent(value);
}

uint16_t Player::getPreyDamageBoost(std::string_view monsterName) const
{
	for (const auto& [name, bonus] : preyCombatBonuses) {
		if (caseInsensitiveEqual(name, monsterName)) {
			return bonus.damageBoost;
		}
	}
	return 0;
}

uint16_t Player::getPreyDamageReduction(std::string_view monsterName) const
{
	for (const auto& [name, bonus] : preyCombatBonuses) {
		if (caseInsensitiveEqual(name, monsterName)) {
			return bonus.damageReduction;
		}
	}
	return 0;
}

// Task Hunting / Bounty / Soulseals

void Player::addTaskHuntingPoints(uint64_t points)
{
	uint64_t maxVal = std::numeric_limits<uint64_t>::max();
	if (taskHuntingPoints > maxVal - points) {
		taskHuntingPoints = maxVal; // saturate
	} else {
		taskHuntingPoints += points;
	}
}

bool Player::removeTaskHuntingPoints(uint64_t points)
{
	if (taskHuntingPoints < points) {
		return false;
	}
	taskHuntingPoints -= points;
	return true;
}

void Player::addBountyPoints(uint64_t points)
{
	uint64_t maxVal = std::numeric_limits<uint64_t>::max();
	if (bountyPoints > maxVal - points) {
		bountyPoints = maxVal;
	} else {
		bountyPoints += points;
	}
}

bool Player::removeBountyPoints(uint64_t points)
{
	if (bountyPoints < points) {
		return false;
	}
	bountyPoints -= points;
	return true;
}

void Player::addSoulsealsPoints(uint64_t points)
{
	uint64_t maxVal = std::numeric_limits<uint64_t>::max();
	if (soulsealsPoints > maxVal - points) {
		soulsealsPoints = maxVal;
	} else {
		soulsealsPoints += points;
	}
}

bool Player::removeSoulsealsPoints(uint64_t points)
{
	if (soulsealsPoints < points) {
		return false;
	}
	soulsealsPoints -= points;
	return true;
}

Player::~Player()
{
	for (auto& item : inventory) {
		if (item) {
			item->setParent(nullptr);
			item->stopDecaying();
		}
	}

	if (storeInbox) {
		storeInbox->setParent(nullptr);
		storeInbox->stopDecaying();
	}

	setWriteItem(nullptr);
	setEditHouse(nullptr);

	depotLockerMap.clear();
	depotChests.clear();

	// clear stored conditions to prevent memory leak from IOLoginData::loadPlayer
	storedConditionList.clear();
}

void Player::setParty(Party* party)
{
	this->party = getSharedParty(party);
}

bool Player::setVocation(uint16_t vocId)
{
	auto voc = g_vocations.getSharedVocation(vocId);
	if (!voc) {
		return false;
	}
	vocation = std::move(voc);

	updateRegeneration();
	setBaseSpeed(vocation->getBaseSpeed()); 
	updateBaseSpeed();
	g_game.changeSpeed(this, 0);
	refreshLoyalty();
	return true;
}

void Player::setLoyaltyPoints(uint32_t points)
{
	if (loyaltyPoints != points) {
		loyaltyPoints = points;
		refreshLoyalty();
	}
}

void Player::refreshLoyalty(bool notify /* = true*/)
{
	loyaltyPercent = isAccountManager() ? 0 : Loyalty::getBonusPercent(loyaltyPoints);

	bool changedSkills = false;
	for (uint8_t skill = SKILL_FIRST; skill <= SKILL_LAST; ++skill) {
		changedSkills |= updateLoyaltySkill(skill);
	}
	const bool changedMagic = updateLoyaltyMagic();
	if (!notify || !client) {
		return;
	}

	client->sendLoyalty();
	if (changedSkills) {
		sendSkills();
	}
	if (changedMagic) {
		sendStats();
	}
}

bool Player::updateLoyaltySkill(uint8_t skill)
{
	auto& bars = loyaltyProgress[skill];
	const auto bonus = static_cast<uint16_t>(Loyalty::getExtraLevels(
	    *vocation, static_cast<skills_t>(skill), skills[skill].level, skills[skill].tries, loyaltyPercent, &bars));
	return std::exchange(loyaltySkillBonus[skill], bonus) != bonus;
}

bool Player::updateLoyaltyMagic()
{
	auto& bars = loyaltyProgress[SKILL_MAGLEVEL];
	const auto bonus = static_cast<uint16_t>(
	    Loyalty::getExtraLevels(*vocation, SKILL_MAGLEVEL, magLevel, manaSpent, loyaltyPercent, &bars));
	return std::exchange(loyaltyMagicBonus, bonus) != bonus;
}

void Player::notifyLoyaltyProgress(skills_t skill, Loyalty::Progress previous, bool bonusChanged)
{
	// Compare once per training operation, even when it crosses several levels.
	// Fractional changes only need the Fonticak extension, not another stats/skills packet.
	if (bonusChanged || (isFonticakClient() && previous != loyaltyProgress[skill])) {
		sendLoyalty();
	}
}

bool Player::canMoveOwnItems(const Item* item) const
{
	if (isTokenLocked()) {
		return false;
	}

	if (!isTokenProtected()) {
		return true;
	}

	if (!item) {
		return true;
	}

	ItemId itemId = item->getID();
	const auto& exceptions = ConfigManager::getTokenProtectionExceptions();
	
	if (std::find(exceptions.begin(), exceptions.end(), itemId) != exceptions.end()) {
		return true;
	}

	return false;
}

bool Player::unlockWithToken(const std::string& token)
{
	if (!tokenLocked) {
		return true;
	}

	uint32_t hash = 0;
	for (char c : token) {
		hash = ((hash * 31) + static_cast<uint8_t>(c)) % 4294967296;
	}
	std::string hashStr = fmt::format("{:08x}", hash);
	
	if (tokenHash == hashStr) {
		tokenLocked = false;
		return true;
	}
	return false;
}

bool Player::isPushable() const
{
	if (isAccountManager()) {
		return false;
	}
	if (hasFlag(PlayerFlag_CannotBePushed)) {
		return false;
	}
	return Creature::isPushable();
}

std::string Player::getDescription(int32_t lookDistance) const
{
	std::ostringstream s;
	const bool hideMonkVocation = playerIsMonkVocation(vocation.get()) &&
	                              !ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED);
	const std::string subjectPronoun = (sex == PLAYERSEX_FEMALE) ? "She" : "He";

	if (lookDistance == -1) {
		s << "yourself.";

		if (group->access) {
			s << " You are " << group->name << '.';
		} else if (vocation->getId() != VOCATION_NONE && !hideMonkVocation) {
			s << " You are " << vocation->getVocDescription() << " (Level " << level << ").";
		} else {
			s << " You have no vocation (Level " << level << ").";
		}

	} else {
		s << name;
		if (!group->access) {
			s << " (Level " << level << ')';
		}
		s << '.';

		if (sex == PLAYERSEX_FEMALE) {
			s << " She";
		} else {
			s << " He";
		}

		if (group->access) {
			s << " is " << group->name << '.';
		} else if (vocation->getId() != VOCATION_NONE && !hideMonkVocation) {
			s << " is " << vocation->getVocDescription() << '.';
		} else {
			s << " has no vocation.";
		}
	}

	if (const std::string loyaltyTitle = Loyalty::getTitleOfRealm(loyaltyPoints); !loyaltyTitle.empty()) {
		s << ' ' << (lookDistance == -1 ? "You are " : subjectPronoun + " is ") << loyaltyTitle << '.';
	}

	if (ConfigManager::getBoolean(ConfigManager::RESET_SYSTEM_ENABLED) && reset > 0) {
		if (lookDistance == -1) {
			s << " You have " << reset << " reset" << (reset == 1 ? "" : "s") << ".";
		} else {
			s << " " << subjectPronoun << " has " << reset << " reset" << (reset == 1 ? "" : "s") << ".";
		}
	}

	if (auto p = party.lock()) {
		if (lookDistance == -1) {
			s << " Your party has ";
		} else if (sex == PLAYERSEX_FEMALE) {
			s << " She is in a party with ";
		} else {
			s << " He is in a party with ";
		}

		size_t memberCount = p->getMemberCount() + 1;
		if (memberCount == 1) {
			s << "1 member and ";
		} else {
			s << memberCount << " members and ";
		}

		size_t invitationCount = p->getInvitationCount();
		if (invitationCount == 1) {
			s << "1 pending invitation.";
		} else {
			s << invitationCount << " pending invitations.";
		}
	}

	const auto guild = getGuild();
	const auto guildRank = getGuildRank();
	if (!guild || !guildRank) {
		return s.str();
	}

	if (lookDistance == -1) {
		s << " You are ";
	} else if (sex == PLAYERSEX_FEMALE) {
		s << " She is ";
	} else {
		s << " He is ";
	}

	s << guildRank->name << " of the " << guild->getName();
	if (!guildNick.empty()) {
		s << " (" << guildNick << ')';
	}

	size_t memberCount = guild->getMemberCount();
	const auto onlineMembers = guild->getMembersOnlineRefs();
	if (memberCount == 1) {
		s << ", which has 1 member, " << onlineMembers.size() << " of them online.";
	} else {
		s << ", which has " << memberCount << " members, " << onlineMembers.size() << " of them online.";
	}
	return s.str();
}

Item* Player::getInventoryItem(slots_t slot) const
{
	if (slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return nullptr;
	}
	return inventory[slot].get();
}

Item* Player::getInventoryItem(uint32_t slot) const
{
	if (slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return nullptr;
	}
	return inventory[slot].get();
}

std::shared_ptr<Item> Player::getInventoryItemShared(slots_t slot) const
{
	if (slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return nullptr;
	}
	return inventory[slot];
}

std::vector<std::shared_ptr<Item>> Player::getEquippedItems() const
{
	static constexpr slots_t slots[] = {
	    CONST_SLOT_HEAD, CONST_SLOT_NECKLACE, CONST_SLOT_BACKPACK, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT,
	    CONST_SLOT_LEFT, CONST_SLOT_LEGS,     CONST_SLOT_FEET,     CONST_SLOT_RING,
	};

	std::vector<std::shared_ptr<Item>> equippedItems;
	for (const slots_t slot : slots) {
		if (const auto& item = inventory[slot]) {
			equippedItems.emplace_back(item);
		}
	}
	return equippedItems;
}

std::vector<std::shared_ptr<Item>> Player::getEquippedAugmentItems() const
{
	std::vector<std::shared_ptr<Item>> equippedAugmentItems;
	for (const auto& item : getEquippedItems()) {
		if (!item->getAugments().empty()) {
			equippedAugmentItems.emplace_back(item);
		}
	}
	return equippedAugmentItems;
}

std::vector<std::shared_ptr<Item>> Player::getEquippedAugmentItemsByType(Augment_t augmentType) const
{
	std::vector<std::shared_ptr<Item>> equippedAugmentItems;
	for (const auto& item : getEquippedAugmentItems()) {
		for (const auto& augment : item->getAugments()) {
			if (augment && augment->type == augmentType) {
				equippedAugmentItems.emplace_back(item);
				break;
			}
		}
	}
	return equippedAugmentItems;
}

void Player::clearProficiencySpellAugments()
{
	proficiencySpellAugments.clear();
}

void Player::addProficiencySpellAugment(ItemId weaponId, uint16_t spellId, Augment_t augmentType, double value)
{
	if (!ConfigManager::getBoolean(ConfigManager::AUGMENT_SYSTEM_ENABLED) || weaponId == 0 || spellId == 0 ||
	    !std::isfinite(value)) {
		return;
	}

	auto& bonus = proficiencySpellAugments[weaponId][spellId];
	addSpellAugmentBonus(bonus, augmentType, value);
}

ProficiencySpellAugmentBonus Player::getProficiencySpellAugmentBonus(uint16_t spellId) const
{
	const Item* weapon = getWeapon(true);
	if (!weapon) {
		return {};
	}

	ItemId weaponId = weapon->getID();
	auto weaponIt = proficiencySpellAugments.find(weaponId);
	if (weaponIt == proficiencySpellAugments.end()) {
		// Lua groups catalog aliases by client id before caching the canonical server id.
		const ItemId clientId = Item::items[weaponId].id;
		for (auto it = proficiencySpellAugments.begin(); it != proficiencySpellAugments.end(); ++it) {
			if (Item::items[it->first].id == clientId) {
				weaponIt = it;
				break;
			}
		}
	}
	if (weaponIt == proficiencySpellAugments.end()) {
		return {};
	}

	const auto spellIt = weaponIt->second.find(spellId);
	return spellIt != weaponIt->second.end() ? spellIt->second : ProficiencySpellAugmentBonus{};
}

void Player::clearWheelSpellAugments()
{
	wheelSpellAugments.clear();
}

void Player::addWheelSpellAugment(std::string spellName, Augment_t augmentType, double value)
{
	if (!ConfigManager::getBoolean(ConfigManager::WHEEL_SYSTEM_ENABLED) || spellName.empty() || !std::isfinite(value)) {
		return;
	}

	addSpellAugmentBonus(wheelSpellAugments[std::move(spellName)], augmentType, value);
}

ProficiencySpellAugmentBonus Player::getWheelSpellAugmentBonus(std::string_view spellName) const
{
	const auto it = wheelSpellAugments.find(std::string(spellName));
	return it != wheelSpellAugments.end() ? it->second : ProficiencySpellAugmentBonus{};
}

bool Player::getWheelSpellAdditionalArea(std::string_view spellName) const
{
	return getWheelSpellAugmentBonus(spellName).affectedAreaEnlarged > 0;
}

int32_t Player::getWheelSpellAdditionalTarget(std::string_view spellName) const
{
	return getWheelSpellAugmentBonus(spellName).additionalTargets;
}

int32_t Player::getWheelSpellAdditionalDuration(std::string_view spellName) const
{
	return getWheelSpellAugmentBonus(spellName).additionalDuration;
}

int32_t Player::getWheelBallisticMasteryCriticalBonus(CombatOrigin origin) const
{
	if (!wheelBallisticMastery || origin != ORIGIN_RANGED) {
		return 0;
	}

	const Item* weapon = getWeapon(true);
	if (!weapon || weapon->getWeaponType() != WEAPON_DISTANCE) {
		return 0;
	}

	return Item::items[weapon->getID()].ammoType == AMMO_BOLT ? 1000 : 0;
}

int32_t Player::getWheelBallisticMasteryElementPierce(CombatType_t combatType) const
{
	if (!wheelBallisticMastery || (combatType != COMBAT_PHYSICALDAMAGE && combatType != COMBAT_HOLYDAMAGE)) {
		return 0;
	}

	const Item* weapon = getWeapon(true);
	if (!weapon || weapon->getWeaponType() != WEAPON_DISTANCE) {
		return 0;
	}

	return Item::items[weapon->getID()].ammoType == AMMO_ARROW ? 2 : 0;
}

namespace {

bool canPlayerVocationCreateRune(const Player* player, const Spell* runeSpell)
{
	if (!player || !runeSpell || !g_spells) {
		return false;
	}

	const InstantSpell* conjureSpell = g_spells->getInstantSpellByName(runeSpell->getName());
	if (!conjureSpell) {
		return false;
	}

	const auto& vocMap = conjureSpell->getVocationSpellMap();
	if (vocMap.empty()) {
		return false;
	}

	const auto vocationMatches = [&vocMap](uint16_t vocationId) {
		return vocMap.find(vocationId) != vocMap.end();
	};

	const uint16_t playerVocationId = player->getVocationId();
	if (vocationMatches(playerVocationId)) {
		return true;
	}

	if (const Vocation* vocation = g_vocations.getVocation(playerVocationId)) {
		const uint32_t fromVocation = vocation->getFromVocation();
		if (fromVocation != 0 && vocationMatches(static_cast<uint16_t>(fromVocation))) {
			return true;
		}
	}

	return false;
}

} // namespace

void Player::tryWheelRunicMastery(const Spell* runeSpell)
{
	wheelRunicMasteryBonus = 0;
	if (!wheelRunicMastery || !runeSpell || !ConfigManager::getBoolean(ConfigManager::WHEEL_SYSTEM_ENABLED)) {
		return;
	}

	if (uniform_random(1, 100) > 25) {
		return;
	}

	const uint8_t percent = canPlayerVocationCreateRune(this, runeSpell) ? 20 : 10;
	const int32_t baseMagicLevel = static_cast<int32_t>(magLevel);
	wheelRunicMasteryBonus = (baseMagicLevel * static_cast<int32_t>(percent)) / 100;
	if (wheelRunicMasteryBonus <= 0 && baseMagicLevel > 0) {
		wheelRunicMasteryBonus = 1;
	}

	if (wheelRunicMasteryBonus > 0) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "(Runic Mastery)");
	}
}

void Player::setWheelFocusMastery(bool enabled)
{
	wheelFocusMastery = enabled;
	if (!enabled) {
		wheelFocusMasteryReady = false;
		wheelFocusMasteryExpireTime = 0;
		wheelFocusMasteryCastMultiplier = 1.0f;
		sendWheelFocusMasteryClientState("idle", 0);
	}
}

void Player::tryArmWheelFocusMastery(const Spell* spell)
{
	if (!wheelFocusMastery || !spell || !ConfigManager::getBoolean(ConfigManager::WHEEL_SYSTEM_ENABLED)) {
		return;
	}

	if (spell->getAggressive()) {
		return;
	}

	if (spell->getGroup() != SPELLGROUP_FOCUS && spell->getSecondaryGroup() != SPELLGROUP_FOCUS) {
		return;
	}

	wheelFocusMasteryReady = true;
	wheelFocusMasteryExpireTime = OTSYS_TIME() + 12000;
	sendWheelFocusMasteryClientState("armed", 12000);
}

void Player::applyWheelFocusMasteryCastMultiplier(CombatDamage& damage) const
{
	if (wheelFocusMasteryCastMultiplier <= 1.0f || damage.primary.type == COMBAT_HEALING || damage.primary.value >= 0) {
		return;
	}

	damage.primary.value = static_cast<int32_t>(
	    std::lround(static_cast<double>(damage.primary.value) * wheelFocusMasteryCastMultiplier));
	if (damage.secondary.value != 0) {
		damage.secondary.value = static_cast<int32_t>(
		    std::lround(static_cast<double>(damage.secondary.value) * wheelFocusMasteryCastMultiplier));
	}
}

float Player::consumeWheelFocusMasteryForCast(const Spell* spell)
{
	if (wheelFocusMasteryCastMultiplier > 1.0f) {
		return wheelFocusMasteryCastMultiplier;
	}

	if (!wheelFocusMastery || !wheelFocusMasteryReady || !spell ||
	    !ConfigManager::getBoolean(ConfigManager::WHEEL_SYSTEM_ENABLED)) {
		return 1.0f;
	}

	if (OTSYS_TIME() > wheelFocusMasteryExpireTime) {
		wheelFocusMasteryReady = false;
		sendWheelFocusMasteryClientState("expired", 0);
		return 1.0f;
	}

	if (!spell->getAggressive()) {
		return 1.0f;
	}

	wheelFocusMasteryReady = false;
	wheelFocusMasteryCastMultiplier = 1.35f;
	sendTextMessage(MESSAGE_STATUS_SMALL, "(Focus Mastery)");
	sendWheelFocusMasteryClientState("consumed", 0);
	return wheelFocusMasteryCastMultiplier;
}

bool Player::hasInventoryItem(slots_t slot, const std::shared_ptr<const Item>& item) const
{
	if (!item || slot < CONST_SLOT_FIRST || slot > CONST_SLOT_LAST) {
		return false;
	}

	const std::shared_ptr<Item>& inventoryItem = inventory[slot];
	return inventoryItem && std::static_pointer_cast<const Item>(inventoryItem) == item;
}

bool Player::isInventorySlot(slots_t slot) const
{
	return slot >= CONST_SLOT_FIRST && slot <= CONST_SLOT_LAST;
}

void Player::addConditionSuppressions(uint64_t conditions) { conditionSuppressions |= conditions; }

void Player::removeConditionSuppressions(uint64_t conditions) { conditionSuppressions &= ~conditions; }

Item* Player::getEquippedQuiver() const
{
	Item* rightItem = inventory[CONST_SLOT_RIGHT].get();
	if (rightItem && rightItem->getWeaponType() == WEAPON_QUIVER) {
		return rightItem;
	}

	Item* leftItem = inventory[CONST_SLOT_LEFT].get();
	if (leftItem && leftItem->getWeaponType() == WEAPON_QUIVER) {
		return leftItem;
	}

	return nullptr;
}

Item* Player::getDistanceAmmo(Ammo_t ammoType) const
{
	Item* quiverItem = getEquippedQuiver();
	if (quiverItem) {
		const Container* quiverContainer = quiverItem->getContainer();
		if (!quiverContainer) {
			return nullptr;
		}

		for (const auto& ammoItem : quiverContainer->getItemList()) {
			if (!ammoItem || ammoItem->getAmmoType() != ammoType) {
				continue;
			}

			const Weapon* quiverAmmoWeapon = g_weapons->getWeapon(ammoItem.get());
			if (quiverAmmoWeapon && quiverAmmoWeapon->ammoCheck(this)) {
				return ammoItem.get();
			}
		}
		return nullptr;
	}

	Item* ammoItem = inventory[CONST_SLOT_AMMO].get();
	if (!ammoItem || ammoItem->getAmmoType() != ammoType) {
		return nullptr;
	}
	return ammoItem;
}

Item* Player::getWeapon(slots_t slot, bool ignoreAmmo) const
{
	Item* item = inventory[slot].get();
	if (!item) {
		return nullptr;
	}

	WeaponType_t weaponType = item->getWeaponType();
	if (weaponType == WEAPON_NONE || weaponType == WEAPON_SHIELD || weaponType == WEAPON_AMMO || weaponType == WEAPON_QUIVER) {
		return nullptr;
	}

	if (!ignoreAmmo && weaponType == WEAPON_DISTANCE) {
		const ItemType& it = Item::items[item->getID()];
		if (it.ammoType != AMMO_NONE) {
			return getDistanceAmmo(it.ammoType);
		}
	}
	return item;
}

void Player::sendMonkData()
{
	if (!client || (!client->isAstraClient && !client->isFonticakClient)) {
		return;
	}
	std::string json = fmt::format(
		"{{"
		"\"harmony\":{},"
		"\"serene\":{},"
		"\"virtue\":{},"
		"\"stance\":{},"
		"\"elementalStance\":{}"
		"}}",
		m_harmony,
		m_serene,
		static_cast<uint8_t>(m_virtue),
		static_cast<uint8_t>(m_stancePrimary),
		static_cast<uint8_t>(m_stanceElemental)
	);
	client->sendExtendedOpcode(0x92, json);
}

void Player::sendWheelFocusMasteryClientState(const std::string& state, uint32_t durationMs)
{
	if (!client || !client->isFonticakClient) {
		return;
	}
	std::string json = fmt::format("{{\"state\":\"{}\",\"duration\":{}}}", state, durationMs);
	client->sendExtendedOpcode(0x93, json);
}

void Player::updateKillTracker(const std::shared_ptr<Monster>& monster, const std::shared_ptr<Container>& corpse) const
{
	if (!client || !monster || !corpse) {
		return;
	}

	if (const auto protocol = client->protocol()) {
		protocol->sendKillTrackerUpdate(corpse, monster->getName(), monster->getCurrentOutfit());
	}
}

void Player::updateImpactTracker(uint8_t analyzerType, uint32_t amount, CombatType_t combatType,
                                 std::string_view targetName) const
{
	if (!client || amount == 0) {
		return;
	}

	if (const auto protocol = client->protocol()) {
		protocol->sendImpactTracker(analyzerType, amount, combatType, targetName);
	}
}

void Player::recordPartySupply(ItemId itemId, uint32_t count) const
{
	if (Party* party = getParty()) {
		const ItemType& type = Item::items[itemId];
		const uint64_t price = type.buyPrice > 0 ? type.buyPrice : (type.sellPrice > 0 ? type.sellPrice : type.worth);
		party->analyzerMemberStats(getID()).supplies += price * count;
	}
}

void Player::sendItemValues() const
{
	if (!client) {
		return;
	}

	if (const auto protocol = client->protocol()) {
		protocol->sendItemValues();
	}
}

std::vector<uint16_t> Player::buildActiveStanceSpellIds() const
{
	std::vector<uint16_t> spellIds;
	if (const uint16_t spellId = getStanceSpellId(m_stancePrimary)) {
		spellIds.push_back(spellId);
	}
	if (const uint16_t spellId = getStanceSpellId(m_stanceElemental)) {
		spellIds.push_back(spellId);
	}
	return spellIds;
}

void Player::sendStanceProtocol() const
{
	if (client) {
		client->sendStanceProtocol(buildActiveStanceSpellIds());
	}
}

bool Player::isElementalStance(Stance_t stance)
{
	return stance == STANCE_MASTER_OF_FLAMES || stance == STANCE_MASTER_OF_THUNDER ||
	       stance == STANCE_MASTER_OF_DECAY;
}

bool Player::isStanceCompatibleWithVocation(Stance_t stance, uint16_t vocationBaseId)
{
	switch (stance) {
		case STANCE_NONE:
			return true;
		case STANCE_PROTECTOR:
		case STANCE_BLOOD_RAGE:
			return vocationBaseId == VOCATION_KNIGHT;
		case STANCE_DIVINE_DEFIANCE:
		case STANCE_SHARPSHOOTER:
			return vocationBaseId == VOCATION_PALADIN;
		case STANCE_EXPOSE_WEAKNESS:
		case STANCE_SAP_STRENGTH:
		case STANCE_MASTER_OF_FLAMES:
		case STANCE_MASTER_OF_THUNDER:
		case STANCE_MASTER_OF_DECAY:
			return vocationBaseId == VOCATION_SORCERER;
		case STANCE_SHARED_CONSERVATION:
		case STANCE_ELEMENTAL_SYNTHESIS:
			return vocationBaseId == VOCATION_DRUID;
		default:
			return false;
	}
}

uint16_t Player::getStanceSpellId(Stance_t stance)
{
	switch (stance) {
		case STANCE_PROTECTOR:
			return 132;
		case STANCE_BLOOD_RAGE:
			return 133;
		case STANCE_DIVINE_DEFIANCE:
			return 314;
		case STANCE_SHARPSHOOTER:
			return 313;
		case STANCE_EXPOSE_WEAKNESS:
			return 312;
		case STANCE_SAP_STRENGTH:
			return 311;
		case STANCE_MASTER_OF_FLAMES:
			return 304;
		case STANCE_MASTER_OF_THUNDER:
			return 305;
		case STANCE_MASTER_OF_DECAY:
			return 306;
		case STANCE_SHARED_CONSERVATION:
			return 309;
		case STANCE_ELEMENTAL_SYNTHESIS:
			return 319;
		default:
			return 0;
	}
}

bool Player::setStance(Stance_t stance)
{
	if (isElementalStance(stance)) {
		return false;
	}

	uint16_t baseVocation = vocation ? static_cast<uint16_t>(vocation->getFromVocation()) : VOCATION_NONE;
	if (baseVocation == VOCATION_NONE && vocation) {
		baseVocation = vocation->getId();
	}

	if (!isStanceCompatibleWithVocation(stance, baseVocation)) {
		return false;
	}

	if (m_stancePrimary != STANCE_NONE && m_stancePrimary != stance) {
		if (Condition_ptr condition = getCondition(
		        CONDITION_ATTRIBUTES, CONDITIONID_COMBAT, getStanceConditionSubId(m_stancePrimary))) {
			removeCondition(condition, true);
		}
	}

	m_stancePrimary = stance;
	sendSkills();
	sendMonkData();
	sendStanceProtocol();
	return true;
}

bool Player::setElementalStance(Stance_t stance)
{
	if (stance != STANCE_NONE && !isElementalStance(stance)) {
		return false;
	}

	uint16_t baseVocation = vocation ? static_cast<uint16_t>(vocation->getFromVocation()) : VOCATION_NONE;
	if (baseVocation == VOCATION_NONE && vocation) {
		baseVocation = vocation->getId();
	}

	if (!isStanceCompatibleWithVocation(stance, baseVocation)) {
		return false;
	}

	if (m_stanceElemental != STANCE_NONE && m_stanceElemental != stance) {
		if (Condition_ptr condition = getCondition(
		        CONDITION_ATTRIBUTES, CONDITIONID_COMBAT, getStanceConditionSubId(m_stanceElemental))) {
			removeCondition(condition, true);
		}
	}

	m_stanceElemental = stance;
	sendSkills();
	sendMonkData();
	sendStanceProtocol();
	return true;
}

void Player::persistStances() const
{
	auto stanceKv =
	    KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", getGUID()))->scoped("stance");
	stanceKv->set("primary", static_cast<int32_t>(m_stancePrimary));
	stanceKv->set("elemental", static_cast<int32_t>(m_stanceElemental));
}

void Player::restoreStances()
{
	auto stanceKv =
	    KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", getGUID()))->scoped("stance");

	uint16_t baseVocation = vocation ? static_cast<uint16_t>(vocation->getFromVocation()) : VOCATION_NONE;
	if (baseVocation == VOCATION_NONE && vocation) {
		baseVocation = vocation->getId();
	}

	if (auto primary = stanceKv->get("primary", true)) {
		const auto stance = static_cast<Stance_t>(static_cast<uint8_t>(primary->getNumber()));
		if (!isElementalStance(stance) && isStanceCompatibleWithVocation(stance, baseVocation)) {
			m_stancePrimary = stance;
		}
	}

	if (auto elemental = stanceKv->get("elemental", true)) {
		const auto stance = static_cast<Stance_t>(static_cast<uint8_t>(elemental->getNumber()));
		if ((stance == STANCE_NONE || isElementalStance(stance)) &&
		    isStanceCompatibleWithVocation(stance, baseVocation)) {
			m_stanceElemental = stance;
		}
	}

	sendMonkData();
	sendStanceProtocol();
}

void Player::addBlessing(uint8_t blessing, uint8_t count)
{
	if (blessing < 1 || blessing > PLAYER_MAX_BLESSINGS || blessings[blessing] == 255) return;
	const uint8_t oldCount = blessings[blessing];
	blessings[blessing] = static_cast<uint8_t>(std::min(255, blessings[blessing] + count));
	if (blessings[blessing] != oldCount) {
		sendBlessStatus();
	}
}

void Player::removeBlessing(uint8_t blessing, uint8_t count)
{
	if (blessing < 1 || blessing > PLAYER_MAX_BLESSINGS) return;
	const uint8_t oldCount = blessings[blessing];
	blessings[blessing] = static_cast<uint8_t>(std::max(0, blessings[blessing] - count));
	if (blessings[blessing] != oldCount) {
		sendBlessStatus();
	}
}

bool Player::hasBlessing(uint8_t blessing) const
{
	if (blessing < 1 || blessing > PLAYER_MAX_BLESSINGS) return false;
	return blessings[blessing] > 0;
}

uint8_t Player::getBlessingCount(uint8_t blessing) const
{
	if (blessing < 1 || blessing > PLAYER_MAX_BLESSINGS) return 0;
	return blessings[blessing];
}

void Player::addDeathLog(uint32_t timestamp, uint8_t color, std::string_view message)
{
	DeathLogEntry entry;
	entry.timestamp = timestamp;
	entry.color = color;
	entry.message = message;
	m_deathLog.push_back(entry);
	// Keep only last 5 entries
	while (m_deathLog.size() > 5) {
		m_deathLog.erase(m_deathLog.begin());
	}
}

void Player::sendBlessStatus()
{
	if (!client) {
		return;
	}
	client->sendBlessStatus();
}

Item* Player::getWeapon(bool ignoreAmmo /* = false*/) const
{
	if (isDualWielding()) {
		return getWeapon(getAttackHand(), ignoreAmmo);
	}

	Item* item = getWeapon(CONST_SLOT_LEFT, ignoreAmmo);
	if (item) {
		return item;
	}

	item = getWeapon(CONST_SLOT_RIGHT, ignoreAmmo);
	if (item) {
		return item;
	}
	return nullptr;
}

WeaponType_t Player::getWeaponType() const
{
	Item* item = getWeapon();
	if (!item) {
		return WEAPON_NONE;
	}
	return item->getWeaponType();
}

int32_t Player::getWeaponSkill(const Item* item) const
{
	if (!item) {
		return getSkillLevel(SKILL_FIST);
	}

	int32_t attackSkill;

	WeaponType_t weaponType = item->getWeaponType();
	switch (weaponType) {
		case WEAPON_SWORD: {
			attackSkill = getSkillLevel(SKILL_SWORD);
			break;
		}

		case WEAPON_CLUB: {
			attackSkill = getSkillLevel(SKILL_CLUB);
			break;
		}

		case WEAPON_AXE: {
			attackSkill = getSkillLevel(SKILL_AXE);
			break;
		}

		case WEAPON_FIST: {
			attackSkill = getSkillLevel(SKILL_FIST);
			break;
		}

		case WEAPON_DISTANCE: {
			attackSkill = getSkillLevel(SKILL_DISTANCE);
			break;
		}

		default: {
			attackSkill = 0;
			break;
		}
	}
	return attackSkill;
}

int32_t Player::getArmor() const
{
	int32_t armor = 0;

	static const slots_t armorSlots[] = {CONST_SLOT_HEAD, CONST_SLOT_NECKLACE, CONST_SLOT_ARMOR,
	                                     CONST_SLOT_LEGS, CONST_SLOT_FEET,     CONST_SLOT_RING};
	for (slots_t slot : armorSlots) {
		Item* inventoryItem = inventory[slot].get();
		if (inventoryItem) {
			armor += inventoryItem->getArmor();
		}
	}
	return static_cast<int32_t>(armor * vocation->armorMultiplier);
}

float Player::getCombatAbsorbPercent(CombatType_t combatType) const
{
	float total = varCombatAbsorbPercent[combatTypeToIndex(combatType)];
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_AMMO; ++slot) {
		if (!isItemAbilityEnabled(static_cast<slots_t>(slot))) {
			continue;
		}

		const std::shared_ptr<Item>& item = inventory[slot];
		if (!item) {
			continue;
		}

		const ItemType& itemType = Item::items[item->getID()];
		if (itemType.abilities) {
			total += itemType.abilities->absorbPercent[combatTypeToIndex(combatType)];
		}

		for (const auto& imbuement : item->getImbuements()) {
			if (!imbuement) {
				continue;
			}

			switch (imbuement->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_FIRE_RESIST:
					if (combatType == COMBAT_FIREDAMAGE) total += imbuement->value;
					break;
				case ImbuementType::IMBUEMENT_TYPE_EARTH_RESIST:
					if (combatType == COMBAT_EARTHDAMAGE) total += imbuement->value;
					break;
				case ImbuementType::IMBUEMENT_TYPE_ICE_RESIST:
					if (combatType == COMBAT_ICEDAMAGE) total += imbuement->value;
					break;
				case ImbuementType::IMBUEMENT_TYPE_ENERGY_RESIST:
					if (combatType == COMBAT_ENERGYDAMAGE) total += imbuement->value;
					break;
				case ImbuementType::IMBUEMENT_TYPE_DEATH_RESIST:
					if (combatType == COMBAT_DEATHDAMAGE) total += imbuement->value;
					break;
				case ImbuementType::IMBUEMENT_TYPE_HOLY_RESIST:
					if (combatType == COMBAT_HOLYDAMAGE) total += imbuement->value;
					break;
				default:
					break;
			}
		}
	}

	if (isMantraCombatType(combatType)) {
		total += getMantraAbsorbPercent(getMantraTotal());
	}
	return total;
}

int32_t Player::getMantraTotal() const
{
	int32_t mantraTotal = 0;
	static constexpr slots_t mantraSlots[] = {CONST_SLOT_HEAD, CONST_SLOT_NECKLACE, CONST_SLOT_ARMOR,
	                                          CONST_SLOT_LEGS, CONST_SLOT_RING,     CONST_SLOT_FEET};
	for (const slots_t& slot : mantraSlots) {
		if (!isItemAbilityEnabled(slot)) {
			continue;
		}

		std::shared_ptr<Item> item = inventory[slot];
		if (!item) {
			continue;
		}

		const ItemType& itemType = Item::items[item->getID()];
		mantraTotal += getItemTypeMantraValue(itemType, COMBAT_ENERGYDAMAGE);
	}
	if (isSerene()) {
		mantraTotal *= 2;
	}

	const Party* party = getParty();
	if (!party) {
		return mantraTotal;
	}

	const Position& myPos = getPosition();
	auto addGuidingPresenceShare = [&](const Player* source) {
		if (!source || source == this || !source->hasWheelGuidingPresence()) {
			return;
		}
		if (!myPos.isInRange(source->getPosition(), 30, 30, 1)) {
			return;
		}

		int32_t sourceMantra = 0;
		for (const slots_t& slot : mantraSlots) {
			if (!source->isItemAbilityEnabled(slot)) {
				continue;
			}
			std::shared_ptr<Item> item = source->inventory[slot];
			if (!item) {
				continue;
			}
			const ItemType& itemType = Item::items[item->getID()];
			sourceMantra += getItemTypeMantraValue(itemType, COMBAT_ENERGYDAMAGE);
		}
		if (source->isSerene()) {
			sourceMantra *= 2;
		}
		mantraTotal += sourceMantra / 2;
	};

	if (const std::shared_ptr<Player> leader = party->getLeader()) {
		addGuidingPresenceShare(leader.get());
	}
	for (const auto& memberWeak : party->getMembers()) {
		if (const std::shared_ptr<Player> member = memberWeak.lock()) {
			addGuidingPresenceShare(member.get());
		}
	}

	return mantraTotal;
}

namespace {

bool isWheelSanctuaryAdjacent(const Position& a, const Position& b)
{
	if (a.z != b.z) {
		return false;
	}
	return a.isInRange(b, 1, 1, 0) && a != b;
}

} // namespace

void Player::setWheelSanctuary(bool enabled)
{
	wheelSanctuary = enabled;
	if (!enabled) {
		wheelSanctuaryBonusPercent = 0;
		wheelSanctuaryExpireTime = 0;
	}
}

void Player::triggerWheelSanctuary(uint8_t harmonyConsumed, const Position& position)
{
	if (!wheelSanctuary || harmonyConsumed == 0 ||
	    !ConfigManager::getBoolean(ConfigManager::WHEEL_SYSTEM_ENABLED)) {
		return;
	}

	wheelSanctuaryBonusPercent = static_cast<uint8_t>(std::min<int>(harmonyConsumed * 2, 100));
	wheelSanctuaryExpireTime = OTSYS_TIME() + 5000;
	wheelSanctuaryFieldPosition = position;
	g_game.addMagicEffect(position, CONST_ME_MAGIC_GREEN);
}

int32_t Player::getWheelSanctuaryHealingBonusPercent(const Creature* healTarget) const
{
	if (!wheelSanctuary || wheelSanctuaryBonusPercent == 0 || OTSYS_TIME() > wheelSanctuaryExpireTime) {
		return 0;
	}

	if (!getPosition().isInRange(wheelSanctuaryFieldPosition, 1, 1, 0)) {
		return 0;
	}

	int32_t bonus = wheelSanctuaryBonusPercent;
	if (healTarget && healTarget->getPlayer() && isWheelSanctuaryAdjacent(getPosition(), healTarget->getPosition())) {
		bonus += 10;
	}
	return bonus;
}

void Player::applyWheelSanctuaryCombatBonus(CombatDamage& damage, const Creature* target) const
{
	if (damage.primary.type == COMBAT_HEALING) {
		const int32_t bonus = getWheelSanctuaryHealingBonusPercent(target);
		if (bonus <= 0) {
			return;
		}
		const double multiplier = 1.0 + (bonus / 100.0);
		damage.primary.value =
		    static_cast<int32_t>(std::lround(static_cast<double>(damage.primary.value) * multiplier));
		if (damage.secondary.value != 0) {
			damage.secondary.value =
			    static_cast<int32_t>(std::lround(static_cast<double>(damage.secondary.value) * multiplier));
		}
		return;
	}

	if (!wheelSanctuary || wheelSanctuaryBonusPercent == 0 || OTSYS_TIME() > wheelSanctuaryExpireTime) {
		return;
	}

	if (!getPosition().isInRange(wheelSanctuaryFieldPosition, 1, 1, 0)) {
		return;
	}

	int32_t bonus = wheelSanctuaryBonusPercent;
	if (target && target != this && isWheelSanctuaryAdjacent(getPosition(), target->getPosition())) {
		bonus += 10;
	}

	const double multiplier = 1.0 + (bonus / 100.0);
	damage.primary.value = static_cast<int32_t>(std::lround(static_cast<double>(damage.primary.value) * multiplier));
	if (damage.secondary.value != 0) {
		damage.secondary.value =
		    static_cast<int32_t>(std::lround(static_cast<double>(damage.secondary.value) * multiplier));
	}
}

int16_t Player::getMantraAbsorbPercent(int32_t mantraTotal) const
{
	return static_cast<int16_t>(std::clamp<int32_t>(mantraTotal, std::numeric_limits<int16_t>::min(),
	                                               std::numeric_limits<int16_t>::max()));
}

float Player::getMitigation() const
{
	if (!vocation || vocation->getId() == VOCATION_NONE) {
		return 0.0f;
	}

	float shieldingSkill = getSkillLevel(SKILL_SHIELD);
	float armor = getArmor();

	const Item *shield, *weapon;
	getShieldAndWeapon(shield, weapon);

	float mitigation;
	if (shield) {
		mitigation =
		    (shieldingSkill * vocation->primaryShieldMultiplier + armor * vocation->mitigationMultiplier) / 100.0f;
	} else {
		mitigation =
		    (shieldingSkill * vocation->secondaryShieldMultiplier + armor * vocation->mitigationMultiplier) / 100.0f;
	}

	mitigation += varMitigation;
	mitigation += mitigation * (varWheelMitigationMultiplier / 100.0f);
	return std::max(0.0f, mitigation);
}

void Player::getShieldAndWeapon(const Item*& shield, const Item*& weapon) const
{
	shield = nullptr;
	weapon = nullptr;

	if (isDualWielding()) {
		if (lastAttackHand == HAND_LEFT) {
			weapon = inventory[CONST_SLOT_LEFT].get();
			Item* offhand = inventory[CONST_SLOT_RIGHT].get();
			if (offhand) {
				WeaponType_t offhandType = offhand->getWeaponType();
				if (offhandType == WEAPON_SHIELD || offhandType == WEAPON_QUIVER) {
					shield = offhand;
				}
			}
		} else {
			weapon = inventory[CONST_SLOT_RIGHT].get();
			Item* offhand = inventory[CONST_SLOT_LEFT].get();
			if (offhand) {
				WeaponType_t offhandType = offhand->getWeaponType();
				if (offhandType == WEAPON_SHIELD || offhandType == WEAPON_QUIVER) {
					shield = offhand;
				}
			}
		}
		return;
	}

	for (uint32_t slot = CONST_SLOT_RIGHT; slot <= CONST_SLOT_LEFT; slot++) {
		Item* item = inventory[slot].get();
		if (!item) {
			continue;
		}

		switch (item->getWeaponType()) {
			case WEAPON_NONE:
				break;

			case WEAPON_QUIVER:
			case WEAPON_SHIELD: {
				if (!shield || item->getDefense() > shield->getDefense()) {
					shield = item;
				}
				break;
			}

			default: { // weapons that are not shields
				weapon = item;
				break;
			}
		}
	}
}

bool Player::isDualWielding() const
{
	if (!getBoolean(ConfigManager::ALLOW_DUAL_WIELDING)) {
		return false;
	}

	if (!vocation->canDualWield()) {
		return false;
	}

	Item* leftWeapon = getWeapon(CONST_SLOT_LEFT, true);
	Item* rightWeapon = getWeapon(CONST_SLOT_RIGHT, true);
	if (!isDualWieldWeapon(leftWeapon) || !isDualWieldWeapon(rightWeapon)) {
		return false;
	}

	if (getString(ConfigManager::DUAL_WIELDING_MODE) == "itemxml") {
		auto* leftAttr = leftWeapon->getCustomAttribute("dualwielding");
		auto* rightAttr = rightWeapon->getCustomAttribute("dualwielding");
		const int64_t leftVal = getCustomAttributeInteger(leftAttr);
		const int64_t rightVal = getCustomAttributeInteger(rightAttr);
		if (leftVal == 0 || rightVal == 0) {
			return false;
		}
	}

	return true;
}

int32_t Player::getDualWieldDamageBoost() const
{
	int64_t boost = 0;

	int64_t storageBoost = 0;
	auto storageVal = getStorageValue(DUAL_WIELD_DAMAGE_BOOST_STORAGE);
	if (storageVal.has_value()) {
		storageBoost = storageVal.value();
		if (storageBoost > 0) {
			boost += storageBoost;
		}
	}

	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = inventory[slot].get();
		if (!item) {
			continue;
		}
		auto* attr = item->getCustomAttribute("dualWieldDamageBoost");
		if (attr) {
			const int64_t val = getCustomAttributeInteger(attr);
			if (val > 0) {
				boost += val;
			}
		}
	}

	const int32_t baseRate = std::clamp<int32_t>(
	    static_cast<int32_t>(getInteger(ConfigManager::DUAL_WIELDING_DAMAGE_RATE)), 0, 100);
	const int64_t maxBoost = 100 - baseRate;
	return static_cast<int32_t>(std::clamp<int64_t>(boost, 0, maxBoost));
}

int32_t Player::getDefense() const
{
	int32_t defenseSkill = getSkillLevel(SKILL_FIST);
	int32_t defenseValue = 7;
	const Item* weapon;
	const Item* shield;
	getShieldAndWeapon(shield, weapon);

	if (weapon) {
		defenseValue = weapon->getDefense() + weapon->getExtraDefense();
		defenseSkill = getWeaponSkill(weapon);
	}

	if (shield) {
		defenseValue = weapon != nullptr ? shield->getDefense() + weapon->getExtraDefense() : shield->getDefense();
		defenseSkill = getSkillLevel(SKILL_SHIELD);
	}

	if (defenseSkill == 0) {
		switch (getFightMode()) {
			case FIGHTMODE_ATTACK:
			case FIGHTMODE_BALANCED:
				return 1;

			case FIGHTMODE_DEFENSE:
				return 2;
		}
	}

	return (defenseSkill / 4. + 2.23) * defenseValue * 0.15 * getDefenseFactor() * vocation->defenseMultiplier;
}

float Player::getAttackFactor() const
{
	switch (getFightMode()) {
		case FIGHTMODE_ATTACK:
			return 1.0f;
		case FIGHTMODE_BALANCED:
			return 1.2f;
		case FIGHTMODE_DEFENSE:
			return 2.0f;
		default:
			return 1.0f;
	}
}

float Player::getDefenseFactor() const
{
	switch (getFightMode()) {
		case FIGHTMODE_ATTACK:
			return (OTSYS_TIME() - lastAttack) < getAttackSpeed() ? 0.5f : 1.0f;
		case FIGHTMODE_BALANCED:
			return (OTSYS_TIME() - lastAttack) < getAttackSpeed() ? 0.75f : 1.0f;
		case FIGHTMODE_DEFENSE:
			return 1.0f;
		default:
			return 1.0f;
	}
}

uint16_t Player::getClientIcons() const
{
	uint64_t icons = 0;
	for (const auto& condition : conditions) {
		if (!isSuppress(condition->getType())) {
			icons |= condition->getIcons();
		}
	}

	if (pzLocked) {
		icons |= ICON_REDSWORDS;
	}

	if (const Tile* playerTile = getTile(); playerTile && playerTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		icons |= ICON_PIGEON;

		if (hasBitSet(ICON_SWORDS, icons)) {
			icons &= ~ICON_SWORDS;
		}
	}

	// Game client debugs with 10 or more icons
	// so let's prevent that from happening.
	std::bitset<20> icon_bitset(static_cast<uint64_t>(icons));
	for (size_t pos = 0, bits_set = icon_bitset.count(); bits_set >= 10; ++pos) {
		if (icon_bitset[pos]) {
			icon_bitset.reset(pos);
			--bits_set;
		}
	}
	return icon_bitset.to_ulong();
}

uint64_t Player::getClientIcons64() const
{
	uint64_t icons = 0;
	for (const auto& condition : conditions) {
		if (!isSuppress(condition->getType())) {
			icons |= condition->getIcons();
		}
	}

	if (pzLocked) {
		icons |= static_cast<uint64_t>(PlayerIcon_RedSwords);
	}

	if (const Tile* playerTile = getTile(); playerTile && playerTile->hasFlag(TILESTATE_PROTECTIONZONE)) {
		icons |= static_cast<uint64_t>(PlayerIcon_Pigeon);
		if (icons & static_cast<uint64_t>(PlayerIcon_Swords)) {
			icons &= ~static_cast<uint64_t>(PlayerIcon_Swords);
		}
	}

	return icons;
}

IconBakragore_t Player::getBakragoreIcon() const
{
	return IconBakragore_None;
}

void Player::sendIcons() const
{
	if (!client) {
		return;
	}
	client->sendIcons(getClientIcons());

	// Send extended 64-bit condition icons for AstraClient ONLY
	if (!client->isAstraClient) {
		return;
	}

	uint64_t highIcons = getClientIcons64() & ~0xFFFFULL;
	if (highIcons != 0) {
		client->sendExtendedOpcode(0x8C, std::string(reinterpret_cast<const char*>(&highIcons), sizeof(highIcons)));
	}
}

void Player::updateInventoryWeight()
{
	inventoryWeight = 0;

	if (hasFlag(PlayerFlag_HasInfiniteCapacity)) {
		return;
	}

	auto finishInventoryWeight = [this](uint64_t totalWeight) {
		inventoryWeight = static_cast<uint32_t>(std::min<uint64_t>(totalWeight, std::numeric_limits<uint32_t>::max()));
	};

	uint64_t totalWeight = 0;
	for (int i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		const std::shared_ptr<Item>& inventoryItem = inventory[i];
		if (!inventoryItem) {
			continue;
		}

		totalWeight += inventoryItem->getWeight();
	}

	const std::shared_ptr<const Container> backpack =
	    std::dynamic_pointer_cast<const Container>(inventory[CONST_SLOT_BACKPACK]);
	if (!backpack) {
		finishInventoryWeight(totalWeight);
		return;
	}

	const uint8_t weightReduction = backpack->getWeightReduction();
	if (weightReduction == 0) {
		finishInventoryWeight(totalWeight);
		return;
	}

	const uint64_t containedWeight = backpack->getWeightReductionContentWeight();
	const uint64_t reductionWeight = containedWeight * weightReduction / 100;

	if (reductionWeight >= totalWeight) {
		totalWeight = 0;
	} else {
		totalWeight -= reductionWeight;
	}

	finishInventoryWeight(totalWeight);
}

void Player::reloadEquipmentStats()
{
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = inventory[slot].get();
		if (!item) {
			continue;
		}
		g_moveEvents->onPlayerDeEquip(this, item, static_cast<slots_t>(slot));
	}
}

void Player::applyEquipmentStats()
{
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = inventory[slot].get();
		if (!item) {
			continue;
		}
		g_moveEvents->onPlayerEquip(this, item, static_cast<slots_t>(slot), false);
	}
	updateInventoryWeight();
	updateItemsLight();
	sendStats();
	sendSkills();
}

void Player::addSkillAdvance(skills_t skill, uint64_t count, bool artificial /*= false*/)
{
	uint64_t currReqTries = vocation->getReqSkillTries(skill, skills[skill].level);
	uint64_t nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
	if (currReqTries >= nextReqTries) {
		// player has reached max skill
		return;
	}

	g_events->eventPlayerOnGainSkillTries(this, skill, count, artificial);
	if (count == 0) {
		return;
	}

	bool sendUpdateSkills = false;
	bool loyaltyChanged = false;
	const auto previous = loyaltyProgress[skill];
	while ((skills[skill].tries + count) >= nextReqTries) {
		count -= nextReqTries - skills[skill].tries;
		skills[skill].level++;
		skills[skill].tries = 0;
		skills[skill].percent = 0;
		loyaltyChanged |= updateLoyaltySkill(skill);

		sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                fmt::format("You advanced to {:s} level {:d}.", getSkillName(skill), skills[skill].level));
		sendScreenshotAndBannerUpSkill(skill, skills[skill].level);

		g_creatureEvents->playerAdvance(this, skill, (skills[skill].level - 1), skills[skill].level);

		sendUpdateSkills = true;
		currReqTries = nextReqTries;
		nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
		if (currReqTries >= nextReqTries) {
			count = 0;
			break;
		}
	}

	skills[skill].tries += count;

	uint8_t newPercent;
	if (nextReqTries > currReqTries) {
		newPercent = Player::getBasisPointLevel(skills[skill].tries, nextReqTries) / 100;
	} else {
		newPercent = 0;
	}

	if (skills[skill].percent != newPercent) {
		skills[skill].percent = newPercent;
		sendUpdateSkills = true;
	}

	loyaltyChanged |= updateLoyaltySkill(skill);
	notifyLoyaltyProgress(skill, previous, loyaltyChanged);
	if (sendUpdateSkills || loyaltyChanged) {
		sendSkills();
	}
}

void Player::removeSkillTries(skills_t skill, uint64_t count, bool notify /* = false*/)
{
	uint16_t oldLevel = skills[skill].level;
	uint8_t oldPercent = skills[skill].percent;

	while (count > skills[skill].tries) {
		count -= skills[skill].tries;

		if (skills[skill].level <= MINIMUM_SKILL_LEVEL) {
			skills[skill].level = MINIMUM_SKILL_LEVEL;
			skills[skill].tries = 0;
			count = 0;
			break;
		}

		skills[skill].tries = vocation->getReqSkillTries(skill, skills[skill].level);
		skills[skill].level--;
	}

	skills[skill].tries -= count; // The loop above guarantees count <= tries.
	skills[skill].percent =
	    Player::getBasisPointLevel(skills[skill].tries, vocation->getReqSkillTries(skill, skills[skill].level + 1)) / 100;

	const auto previous = loyaltyProgress[skill];
	const bool loyaltyChanged = updateLoyaltySkill(skill);
	notifyLoyaltyProgress(skill, previous, loyaltyChanged);
	if (loyaltyChanged) {
		sendSkills();
	}

	if (notify) {
		bool sendUpdateSkills = false;
		if (oldLevel != skills[skill].level) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded to {:s} level {:d}.",
			                                                   getSkillName(skill), skills[skill].level));
			sendUpdateSkills = true;
		}

		if (!loyaltyChanged && (sendUpdateSkills || oldPercent != skills[skill].percent)) {
			sendSkills();
		}
	}
}

void Player::setVarStats(stats_t stat, int32_t modifier)
{
	varStats[stat] += modifier;

	switch (stat) {
		case STAT_MAXHITPOINTS: {
			if (getHealth() > getMaxHealth()) {
				Creature::changeHealth(getMaxHealth() - getHealth());
			} else {
				g_game.addCreatureHealth(this);
			}
			break;
		}

		case STAT_MAXMANAPOINTS: {
			if (getMana() > getMaxMana()) {
				changeMana(getMaxMana() - getMana());
			}
			break;
		}

		case STAT_CAPACITY: {
			// capacity changed; sendStats() is called by the caller (outfit/condition)
			break;
		}

		default: {
			break;
		}
	}
}

void Player::setLossSkill(bool _skillLoss) { skillLoss = _skillLoss; }

int32_t Player::getDefaultStats(stats_t stat) const
{
	switch (stat) {
		case STAT_MAXHITPOINTS:
			return healthMax;
		case STAT_MAXMANAPOINTS:
			return manaMax;
		case STAT_MAGICPOINTS:
			return getBaseMagicLevel();
		case STAT_CAPACITY:
			return static_cast<int32_t>(capacity);
		default:
			return 0;
	}
}

void Player::addContainer(uint8_t cid, Container* container)
{
	if (cid > 0xF) {
		return;
	}

	auto containerRef = g_game.getContainerSharedRef(container);
	if (!containerRef) {
		openContainers.erase(cid);
		return;
	}

	openContainers[cid] = OpenContainer{containerRef, 0};
}

void Player::closeContainer(uint8_t cid)
{
	auto it = openContainers.find(cid);
	if (it == openContainers.end()) {
		return;
	}

	openContainers.erase(it);
}

void Player::setContainerIndex(uint8_t cid, uint16_t index)
{
	auto it = openContainers.find(cid);
	if (it == openContainers.end()) {
		return;
	}
	it->second.index = index;
}

Container* Player::getContainerByID(uint8_t cid)
{
	auto container = getContainerByIDRef(cid);
	return container.get();
}

ContainerPtr Player::getContainerByIDRef(uint8_t cid)
{
	auto it = openContainers.find(cid);
	if (it == openContainers.end()) {
		return nullptr;
	}
	return it->second.container.lock();
}

int8_t Player::getContainerID(const Container* container) const
{
	for (const auto& it : openContainers) {
		auto openContainer = it.second.container.lock();
		if (openContainer.get() == container) {
			return it.first;
		}
	}
	return -1;
}

uint16_t Player::getContainerIndex(uint8_t cid) const
{
	auto it = openContainers.find(cid);
	if (it == openContainers.end()) {
		return 0;
	}
	return it->second.index;
}

bool Player::canOpenCorpse(uint32_t ownerId) const
{
	if (getID() == ownerId) return true;
	auto p = party.lock();
	return p && p->canOpenCorpse(ownerId);
}

ItemId Player::getLookCorpse() const
{
	if (sex == PLAYERSEX_FEMALE) {
		return ITEM_FEMALE_CORPSE;
	}
	return ITEM_MALE_CORPSE;
}

void Player::setBestiaryKillCount(uint16_t raceId, uint32_t count)
{
	if (raceId == 0) {
		return;
	}
	const auto it = bestiaryKills.find(raceId);
	if (it != bestiaryKills.end() && it->second == count) {
		return;
	}
	bestiaryKills[raceId] = count;
	modifiedBestiaryRaceIds.insert(raceId);
	bestiaryDirtyRaceRevisions[raceId] = ++bestiaryDirtyRevision;
}

std::pair<uint32_t, uint32_t> Player::addBestiaryKillCount(uint16_t raceId, uint32_t amount)
{
	const uint32_t oldCount = getBestiaryKillCount(raceId);
	if (raceId == 0 || amount == 0) {
		return {oldCount, oldCount};
	}

	const uint32_t newCount = amount > std::numeric_limits<uint32_t>::max() - oldCount ?
	                              std::numeric_limits<uint32_t>::max() :
	                              oldCount + amount;
	setBestiaryKillCount(raceId, newCount);
	return {oldCount, newCount};
}

uint32_t Player::getBestiaryKillCount(uint16_t raceId) const
{
	const auto it = bestiaryKills.find(raceId);
	return it != bestiaryKills.end() ? it->second : 0;
}

std::pair<uint32_t, uint32_t> Player::addBestiaryCharmPoints(uint32_t amount)
{
	const uint32_t oldPoints = bestiaryCharmPoints;
	const uint32_t newPoints = amount > std::numeric_limits<uint32_t>::max() - oldPoints ?
	                               std::numeric_limits<uint32_t>::max() :
	                               oldPoints + amount;
	bestiaryCharmPoints = newPoints;
	return {oldPoints, newPoints};
}

std::pair<uint32_t, uint32_t> Player::addBosstiaryPoints(uint32_t amount)
{
	const uint32_t oldPoints = bosstiaryPoints;
	const uint32_t newPoints = amount > std::numeric_limits<uint32_t>::max() - oldPoints ?
	                               std::numeric_limits<uint32_t>::max() :
	                               oldPoints + amount;
	bosstiaryPoints = newPoints;
	return {oldPoints, newPoints};
}

Player::BestiaryDirtySnapshot Player::getBestiaryDirtySnapshot() const
{
	return BestiaryDirtySnapshot{bestiaryDirtyRevision, modifiedBestiaryRaceIds};
}

void Player::acknowledgeBestiaryDirty(const BestiaryDirtySnapshot& snapshot)
{
	for (const uint16_t raceId : snapshot.modifiedRaceIds) {
		const auto revisionIt = bestiaryDirtyRaceRevisions.find(raceId);
		if (revisionIt != bestiaryDirtyRaceRevisions.end() && revisionIt->second > snapshot.snapshotId) {
			continue;
		}

		modifiedBestiaryRaceIds.erase(raceId);
		if (revisionIt != bestiaryDirtyRaceRevisions.end()) {
			bestiaryDirtyRaceRevisions.erase(revisionIt);
		}
	}
}

void Player::clearBestiaryDirty()
{
	modifiedBestiaryRaceIds.clear();
	bestiaryDirtyRaceRevisions.clear();
}

void Player::setPendingBestiaryKill(BestiaryKillResult result)
{
	constexpr size_t maxPendingBestiaryKills = 16;
	std::erase_if(pendingBestiaryKills, [&result](const BestiaryKillResult& pending) {
		return pending.victimId == result.victimId;
	});
	pendingBestiaryKills.push_back(result);
	while (pendingBestiaryKills.size() > maxPendingBestiaryKills) {
		pendingBestiaryKills.pop_front();
	}
}

std::optional<Player::BestiaryKillResult> Player::takePendingBestiaryKill(uint32_t victimId, uint16_t raceId)
{
	const auto it = std::ranges::find_if(pendingBestiaryKills, [victimId, raceId](const BestiaryKillResult& pending) {
		return pending.victimId == victimId && pending.raceId == raceId;
	});
	if (it == pendingBestiaryKills.end()) {
		return {};
	}

	BestiaryKillResult result = *it;
	pendingBestiaryKills.erase(it);
	return result;
}

void Player::setStorageValue(const uint32_t key, const std::optional<int64_t> value)
{
	const auto oldValue = getStorageValue(key);
	Creature::setStorageValue(key, value);

	const auto currentValue = getStorageValue(key);
	if (oldValue == currentValue) {
		return;
	}

	if (currentValue) {
		removedStorageKeys.erase(key);
		modifiedStorageKeys.insert(key);
	} else {
		modifiedStorageKeys.erase(key);
		removedStorageKeys.insert(key);
	}
	storageDirtyKeyRevisions[key] = ++storageDirtyRevision;
}

void Player::loadStorageValue(uint32_t key, int64_t value)
{
	Creature::loadStorageValue(key, value);
	modifiedStorageKeys.erase(key);
	removedStorageKeys.erase(key);
	storageDirtyKeyRevisions.erase(key);
}

Player::StorageDirtySnapshot Player::getStorageDirtySnapshot() const
{
	return StorageDirtySnapshot{storageDirtyRevision, modifiedStorageKeys, removedStorageKeys};
}

void Player::acknowledgeStorageDirty(const StorageDirtySnapshot& snapshot)
{
	auto acknowledgeKey = [this, snapshotId = snapshot.snapshotId](uint32_t key) {
		const auto versionIt = storageDirtyKeyRevisions.find(key);
		if (versionIt != storageDirtyKeyRevisions.end() && versionIt->second > snapshotId) {
			return;
		}

		modifiedStorageKeys.erase(key);
		removedStorageKeys.erase(key);
		if (versionIt != storageDirtyKeyRevisions.end()) {
			storageDirtyKeyRevisions.erase(versionIt);
		}
	};

	for (const uint32_t key : snapshot.modifiedKeys) {
		acknowledgeKey(key);
	}

	for (const uint32_t key : snapshot.removedKeys) {
		acknowledgeKey(key);
	}
}

void Player::clearStorageDirty()
{
	modifiedStorageKeys.clear();
	removedStorageKeys.clear();
	storageDirtyKeyRevisions.clear();
}

bool Player::saveDailyReward()
{
	return IOLoginData::savePlayerDailyRewardStorages(this);
}

bool Player::canSee(const Position& pos) const
{
	if (!client) {
		return false;
	}
	return client->canSee(pos);
}

bool Player::canSeeCreature(const Creature* creature) const
{
	if (!creature) {
		return false;
	}

	if (creature == this) {
		return true;
	}

	if (getInstanceID() != creature->getInstanceID()) {
		return false;
	}

	if (creature->isInGhostMode() && !canSeeGhostMode(creature)) {
		return false;
	}

	if (!creature->getPlayer() && !canSeeInvisibility() && creature->isInvisible()) {
		return false;
	}
	return true;
}

bool Player::canSeeGhostMode(const Creature*) const { return group->access; }

bool Player::canWalkthrough(const Creature* creature) const
{
	if (!creature) {
		return false;
	}

	if (group->access || creature->isInGhostMode()) {
		return true;
	}

	if (!compareInstance(creature->getInstanceID())) {
		return true;
	}

	const Player* player = creature->getPlayer();
	if (player && (isAccountManager() || player->isAccountManager())) {
		return true;
	}
	if (!player || !getBoolean(ConfigManager::ALLOW_WALKTHROUGH)) {
		return false;
	}

	const Tile* playerTile = player->getTile();
	if (!playerTile || (!playerTile->hasFlag(TILESTATE_PROTECTIONZONE) &&
	                    player->getLevel() > getInteger(ConfigManager::PROTECTION_LEVEL))) {
		return false;
	}

	const Item* playerTileGround = playerTile->getGround();
	if (!playerTileGround || !playerTileGround->hasWalkStack()) {
		return false;
	}

	return true;
}

bool Player::canWalkthroughEx(const Creature* creature) const
{
	if (!creature) {
		return false;
	}

	if (group->access) {
		return true;
	}

	if (!compareInstance(creature->getInstanceID())) {
		return true;
	}

	const Player* player = creature->getPlayer();
	if (!player || !getBoolean(ConfigManager::ALLOW_WALKTHROUGH)) {
		return false;
	}

	const Tile* playerTile = player->getTile();
	return playerTile && (playerTile->hasFlag(TILESTATE_PROTECTIONZONE) ||
	                      player->getLevel() <= getInteger(ConfigManager::PROTECTION_LEVEL));
}

void Player::onReceiveMail() const
{
	if (isNearDepotBox()) {
		sendTextMessage(MESSAGE_EVENT_ADVANCE, "New mail has arrived.");
	}
}

bool Player::isNearDepotBox() const
{
	const Position& pos = getPosition();
	for (int32_t cx = -1; cx <= 1; ++cx) {
		for (int32_t cy = -1; cy <= 1; ++cy) {
			Tile* tile = g_game.map.getTile(pos.x + cx, pos.y + cy, pos.z);
			if (!tile) {
				continue;
			}

			if (tile->hasFlag(TILESTATE_DEPOT)) {
				return true;
			}
		}
	}
	return false;
}

DepotChest* Player::getDepotChest(uint32_t depotId, bool autoCreate)
{
	auto it = depotChests.find(depotId);
	if (it != depotChests.end()) {
		return it->second.get();
	}

	if (!autoCreate) {
		return nullptr;
	}

	auto chest = std::make_shared<DepotChest>(ITEM_DEPOT);
	DepotChest* rawPtr = chest.get();

	depotChests.emplace(depotId, std::move(chest));
	rawPtr->setMaxDepotItems(getMaxDepotItems());
	checkDepotBoxes(rawPtr);
	return rawPtr;
}

DepotLocker* Player::getDepotLocker(uint32_t depotId)
{
	auto it = depotLockerMap.find(depotId);
	if (it != depotLockerMap.end()) {
		it->second->startDecaying();
		return it->second.get();
	}

	it = depotLockerMap.emplace(depotId, std::make_shared<DepotLocker>(ITEM_LOCKER)).first;
	it->second->setDepotId(static_cast<uint16_t>(depotId));

	bool hasMarket = false;
	bool hasSupplyStash = false;
	bool hasInbox = false;
	for (const auto& item : it->second->getItemList()) {
		if (item->getID() == ITEM_MARKET) {
			hasMarket = true;
		} else if (item->getID() == ITEM_SUPPLY_STASH) {
			hasSupplyStash = true;
		} else if (item->getID() == ITEM_INBOX) {
			hasInbox = true;
		}
	}

	if (!hasMarket && ConfigManager::getBoolean(ConfigManager::MARKET_SYSTEM_ENABLED)) {
		auto market = Item::CreateItem(ITEM_MARKET);
		if (market) {
			it->second->internalAddThing(market.get());
		}
	}

	if (!hasSupplyStash) {
		auto supplyStash = Item::CreateItem(ITEM_SUPPLY_STASH);
		if (supplyStash) {
			it->second->internalAddThing(supplyStash.get());
		}
	}

	if (!hasInbox) {
		auto inbox = Item::CreateItem(ITEM_INBOX);
		if (inbox) {
			it->second->internalAddThing(inbox.get());
		}
	}

	DepotChest* chest = getDepotChest(depotId, true);
	it->second->internalAddThing(chest);
	it->second->startDecaying();

	return it->second.get();
}

void Player::checkDepotBoxes(DepotChest* chest)
{
	if (!chest) {
		return;
	}

	bool hasBox = false;
	for (const auto& item : chest->getItemList()) {
		if (item->getID() == ITEM_DEPOT_BOX_1) {
			hasBox = true;
			break;
		}
	}

	if (!hasBox) {
		for (uint16_t i = ITEM_DEPOT_BOX_17; i >= ITEM_DEPOT_BOX_1; --i) {
			auto box = Item::CreateItem(i);
			if (box) {
				chest->internalAddThing(box.get());
			}
		}
	}
}

RewardChest& Player::getRewardChest()
{
	if (!rewardChest) {
		rewardChest = std::make_shared<RewardChest>(ITEM_REWARD_CHEST);
	}
	return *rewardChest;
}

void Player::sendCancelMessage(ReturnValue message) const { sendCancelMessage(getReturnMessage(message)); }

void Player::sendLoyaltyOffer()
{
	if (client) {
		client->sendLoyaltyOffer();
	}
}

void Player::sendLoyalty()
{
	if (client) {
		client->sendLoyalty();
	}
}

void Player::sendStats()
{
	if (client) {
		client->sendStats();
		lastStatsTrainingTime = getOfflineTrainingTime() / 60 / 1000;
	}
}

void Player::sendPing()
{
	int64_t timeNow = OTSYS_TIME();

	bool hasLostConnection = false;
	if ((timeNow - lastPing) >= 5000) {
		lastPing = timeNow;
		if (client) {
			client->sendPing();
		} else {
			hasLostConnection = true;
		}
	}

	int64_t noPongTime = timeNow - lastPong;
	if (auto ac = attackedCreature.lock(); (hasLostConnection || noPongTime >= 7000) && ac) {
		setAttackedCreature(nullptr);
	}

	const bool inProtectionZone = getZone() == ZONE_PROTECTION;
	const bool inNoLogoutZone = getTile() && getTile()->hasFlag(TILESTATE_NOLOGOUT);

	int32_t noPongKickTime = vocation->getNoPongKickTime();
	if ((pzLocked || inProtectionZone) && noPongKickTime < 60000) {
		noPongKickTime = 60000;
	}

	if (noPongTime >= noPongKickTime) {
		if (isConnecting || inNoLogoutZone || logoutRequested) {
			return;
		}

		logoutRequested = true;
		if (!g_creatureEvents->playerLogout(this)) {
			logoutRequested = false;
			return;
		}

		if (client) {
			if (client->protocol()) {
				client->logout(true, true);
			} else {
				client->clear();
				g_game.removeCreature(this, true);
			}
		} else {
			g_game.removeCreature(this, true);
		}
	}
}

Item* Player::getWriteItem(uint32_t& windowTextId, uint16_t& maxWriteLen)
{
	windowTextId = this->windowTextId;
	maxWriteLen = this->maxWriteLen;
	return writeItem.lock().get();
}

void Player::setWriteItem(const std::shared_ptr<Item>& item, uint16_t maxWriteLen /*= 0*/)
{
	windowTextId++;

	if (item) {
		writeItem = item;
		this->maxWriteLen = maxWriteLen;
	} else {
		writeItem.reset();
		this->maxWriteLen = 0;
	}
}

House* Player::getEditHouse(uint32_t& windowTextId, uint32_t& listId)
{
	windowTextId = this->windowTextId;
	listId = this->editListId;
	return editHouse.lock().get();
}

void Player::setEditHouse(House* house, uint32_t listId /*= 0*/)
{
	windowTextId++;
	if (house) {
		editHouse = getSharedHouse(house);
	} else {
		editHouse.reset();
	}
	editListId = listId;
}

void Player::sendHouseWindow(House* house, uint32_t listId) const
{
	if (!client) {
		return;
	}

	if (auto text = house->getAccessList(listId)) {
		client->sendHouseWindow(windowTextId, text.value());
	}
}

// container
void Player::sendAddContainerItem(const Container* container, const Item* item)
{
	if (!client) {
		return;
	}

	for (auto it = openContainers.begin(); it != openContainers.end();) {
		OpenContainer& openContainer = it->second;
		auto openContainerRef = openContainer.container.lock();
		if (!openContainerRef) {
			it = openContainers.erase(it);
			continue;
		}

		if (openContainerRef.get() != container) {
			++it;
			continue;
		}

		uint16_t slot = openContainer.index;
		std::shared_ptr<Item> itemToSendRef;
		const Item* itemToSend = item;
		if (container->getID() == ITEM_BROWSEFIELD && container->size() > 0) {
			const uint16_t containerSize = static_cast<uint16_t>(container->size() - 1);
			const uint16_t pageEnd = openContainer.index + static_cast<uint16_t>(container->capacity()) - 1;
			if (containerSize > pageEnd) {
				slot = pageEnd;
				itemToSendRef = container->getItemByIndex(pageEnd);
				itemToSend = itemToSendRef.get();
			} else {
				slot = containerSize;
			}
		} else if (openContainer.index >= container->capacity()) {
			itemToSendRef = container->getItemByIndex(openContainer.index);
			itemToSend = itemToSendRef.get();
		}

		if (itemToSend) {
			client->sendAddContainerItem(it->first, slot, itemToSend);
		}
		++it;
	}
}

void Player::sendUpdateContainerItem(const Container* container, uint16_t slot, const Item* newItem)
{
	if (!client) {
		return;
	}

	for (auto it = openContainers.begin(); it != openContainers.end();) {
		OpenContainer& openContainer = it->second;
		auto openContainerRef = openContainer.container.lock();
		if (!openContainerRef) {
			it = openContainers.erase(it);
			continue;
		}

		if (openContainerRef.get() != container) {
			++it;
			continue;
		}

		if (slot < openContainer.index) {
			++it;
			continue;
		}

		uint16_t pageEnd = openContainer.index + container->capacity();
		if (slot >= pageEnd) {
			++it;
			continue;
		}

		client->sendUpdateContainerItem(it->first, slot, newItem);
		++it;
	}
}

void Player::sendRemoveContainerItem(const Container* container, uint16_t slot)
{
	if (!client) {
		return;
	}

	for (auto it = openContainers.begin(); it != openContainers.end();) {
		OpenContainer& openContainer = it->second;
		auto openContainerRef = openContainer.container.lock();
		if (!openContainerRef) {
			it = openContainers.erase(it);
			continue;
		}

		if (openContainerRef.get() != container) {
			++it;
			continue;
		}

		uint16_t& firstIndex = openContainer.index;
		if (firstIndex > 0 && firstIndex >= container->size() - 1) {
			firstIndex -= static_cast<uint16_t>(container->capacity());
			sendContainer(it->first, container, false, firstIndex);
		}

		const uint32_t capacity = container->capacity();
		std::shared_ptr<Item> lastItem;
		if (capacity > 0) {
			lastItem = container->getItemByIndex(firstIndex + static_cast<uint16_t>(capacity));
		}
		client->sendRemoveContainerItem(it->first, std::max<uint16_t>(slot, firstIndex), lastItem.get());
		++it;
	}
}

void Player::onUpdateTileItem(const Tile* tile, const Position& pos, const Item* oldItem, const ItemType& oldType,
                              const Item* newItem, const ItemType& newType)
{
	Creature::onUpdateTileItem(tile, pos, oldItem, oldType, newItem, newType);

	if (oldItem != newItem) {
		onRemoveTileItem(tile, pos, oldType, oldItem);
	}

	if (tradeState != TRADE_TRANSFER) {
		if (tradeItem.lock() && oldItem == tradeItem.lock().get()) {
			g_game.internalCloseTrade(this);
		}
	}
}

void Player::onRemoveTileItem(const Tile* tile, const Position& pos, const ItemType& iType, const Item* item)
{
	Creature::onRemoveTileItem(tile, pos, iType, item);

	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(item);

		if (tradeItem.lock()) {
			const Container* container = item->getContainer();
			if (container && container->isHoldingItem(tradeItem.lock().get())) {
				g_game.internalCloseTrade(this);
			}
		}
	}
}

void Player::onCreatureAppear(Creature* creature, bool isLogin)
{
	Creature::onCreatureAppear(creature, isLogin);

	if (isLogin && creature == this) {
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			Item* item = inventory[slot].get();
			if (item) {
				item->startDecaying();
				g_moveEvents->onPlayerEquip(this, item, static_cast<slots_t>(slot), false);
			}
		}

		for (auto& condition : storedConditionList) {
			addCondition(std::move(condition));
		}
		storedConditionList.clear();

		if (defaultOutfit.lookAddons >= getInteger(ConfigManager::MAX_ADDON_ATTRIBUTES)) {
			const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(defaultOutfit.lookType, sex);
			if (outfit) {
				uint32_t outfitId = Outfits::getInstance().getOutfitId(sex, defaultOutfit.lookType);
				if (outfitAttributes) {
					Outfits::getInstance().removeAttributes(getID(), outfitId, sex);
					outfitAttributes = false;
				}
				outfitAttributes = Outfits::getInstance().addAttributes(getID(), outfitId, sex);
			} else {
				// Outfit no longer exists after reload, remove old attributes
				outfitAttributes = false;
			}
		}

		updateRegeneration();

		if (auto bed = g_game.getBedBySleeper(guid)) {
			bed->wakeUp(this);
		}

		if (currentMount != 0) {
			Mount* mount = g_game.mounts.getMountByID(currentMount);
			if (mount && hasMount(mount)) {
				if (mountAttributes) {
					g_game.mounts.removeAttributes(getID(), currentMount);
					mountAttributes = false;
				}
				if (defaultOutfit.lookMount != 0) {
					mountAttributes = g_game.mounts.addAttributes(getID(), currentMount);
					g_game.changeSpeed(this, mount->speed);
				}
			} else {
				currentMount = 0;
				defaultOutfit.lookMount = 0;
				g_game.internalCreatureChangeOutfit(this, defaultOutfit);
			}

#if 0
			addOfflineTrainingTries(static_cast<skills_t>(offlineTrainingSkill), offlineTrainingTime / 1000);
			offlineTrainingTime = 0;
			offlineTrainingSkill = 0;
#endif
			if (offlineTrainingSkill != -1) {
				int32_t offlineTime;
				if (getLastLogout() != 0) {
					offlineTime = static_cast<int32_t>(time(nullptr) - getLastLogout());
				} else {
					offlineTime = 0;
				}

				// Use configurable threshold (default 600 seconds / 10 minutes)
				int64_t threshold = ConfigManager::getInteger(ConfigManager::OFFLINE_TRAINING_THRESHOLD);
				if (offlineTime >= threshold) {
					uint32_t trainingTime = static_cast<uint32_t>(std::min<int32_t>(offlineTime, offlineTrainingTime / 1000));
					if (trainingTime > 0) {
						applyOfflineTraining(trainingTime);
						removeOfflineTrainingTime(trainingTime * 1000);
					}
				}
				offlineTrainingSkill = -1;
			}
		}

		// mounted player moved to pz on login, update mount status
		onChangeZone(getZone());

		if (auto guild = getGuild()) {
			guild->addMember(this);
		}

		int32_t offlineTime;
		if (getLastLogout() != 0) {
			// Not counting more than 21 days to prevent overflow when multiplying with 1000 (for milliseconds).
			offlineTime = std::min<int32_t>(time(nullptr) - getLastLogout(), 86400 * 21);
		} else {
			offlineTime = 0;
		}

		for (const auto& condition : getMuteConditions()) {
			condition->setTicks(condition->getTicks() - (offlineTime * 1000));
			if (condition->getTicks() <= 0) {
				removeCondition(condition);
			}
		}

		IOLoginData::updateOnlineStatus(getGUID(), true, client->isBroadcasting(), client->password(), client->description(), client->spectatorList().size());

		g_scheduler.addEvent(createSchedulerTask(500, [id = getID()]() { Familiar::restoreFamiliarOnLogin(id); }));
	}
}

void Player::onAttackedCreatureDisappear(bool isLogout)
{
	sendCancelTarget();

	if (!isLogout) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "Target lost.");
	}
}

void Player::onFollowCreatureDisappear(bool isLogout)
{
	sendCancelTarget();

	if (!isLogout) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "Target lost.");
	}
}

uint16_t Player::getStaminaPzGain() const
{
	const auto base = std::clamp<int64_t>(ConfigManager::getInteger(ConfigManager::STAMINA_PZ_GAIN), 0, 2520);
	return static_cast<uint16_t>(base * (restingStaminaBonus ? 2 : 1));
}

void Player::updateRestingArea(uint32_t interval, bool force)
{
	// The 8.60 map uses protection zones for resting. Level 1 means no bonus yet.
	uint8_t level = 0;
	if (getZone() == ZONE_PROTECTION) {
		level = 1;
		const auto lastDay = getStorageValue(STORAGE_DAILY_REWARD_LAST_DAY).value_or(0);
		const auto today = time(nullptr) / 86400;
		// Mirror daily_reward.lua at UTC rollover without spending jokers twice.
		// A clock rollback must not revoke an already earned streak.
		if (lastDay > 0 &&
		    (lastDay >= today - 1 || getStorageValue(STORAGE_DAILY_REWARD_JOKER_TOKENS).value_or(0) >= today - lastDay - 1)) {
			level = static_cast<uint8_t>(std::clamp<int64_t>(getStorageValue(STORAGE_DAILY_REWARD_STREAK).value_or(1),
			                                                1, isPremium() ? 7 : 3));
		}
	}
	const bool staminaBonus = level >= 4 && ConfigManager::getBoolean(ConfigManager::STAMINA_PZ) &&
	                          ConfigManager::getInteger(ConfigManager::STAMINA_PZ_GAIN) > 0;
	if (level < 7 || soul >= vocation->getSoulMax()) {
		restingSoulTicks = 0;
	} else if (const uint32_t delay = vocation->getSoulGainTicks() * 1000u) {
		const uint64_t elapsed = static_cast<uint64_t>(restingSoulTicks) + interval;
		const auto periods = elapsed / delay;
		restingSoulTicks = static_cast<uint32_t>(elapsed % delay);
		if (periods > 0) {
			changeSoul(static_cast<int32_t>(std::min<uint64_t>(periods, vocation->getSoulMax() - soul)));
			if (soul >= vocation->getSoulMax()) {
				restingSoulTicks = 0;
			}
		}
	}
	if (!force && level == restingAreaLevel && staminaBonus == restingStaminaBonus) {
		return;
	}
	restingAreaLevel = level;
	restingStaminaBonus = staminaBonus;
	if (!isFonticakClient()) {
		return;
	}

	std::string text;
	if (level == 1) {
		text = "Resting Area. Claim your daily reward 2 days in a row to unlock bonuses.";
	} else if (level >= 2) {
		text = "Active Resting Area Bonuses: ";
		text += level >= 5 ? "Double Hit Points Regeneration" : "Hit Points Regeneration";
		if (level >= 3) {
			text += level >= 6 ? ",\nDouble Mana Regeneration" : ",\nMana Regeneration";
		}
		if (staminaBonus) {
			text += ", Double Stamina Regeneration";
		}
		if (level >= 7) {
			text += ",\nSoul Points Regeneration";
		}
		text += ".";
	}
	NetworkMessage msg;
	msg.addByte(0xA9); // GameServerSendRestingAreaState
	msg.addByte(level > 0 ? 1 : 0);
	msg.addByte(level);
	msg.addString(text);
	sendNetworkMessage(msg);
}

void Player::onChangeZone(ZoneType_t zone)
{
	updateRestingArea();
	if (zone == ZONE_PROTECTION) {
		if (!attackedCreature.expired() && !hasFlag(PlayerFlag_IgnoreProtectionZone)) {
			setAttackedCreature(nullptr);
			onAttackedCreatureDisappear(false);
		}

		// Start stamina regeneration in protection zone
		if (ConfigManager::getBoolean(ConfigManager::STAMINA_PZ)) {
			staminaPzOrangeDelayMs = ConfigManager::getInteger(ConfigManager::STAMINA_ORANGE_DELAY) * 60 * 1000;
			staminaPzGreenDelayMs = ConfigManager::getInteger(ConfigManager::STAMINA_GREEN_DELAY) * 60 * 1000;

			staminaPzTicks = 0;
			if (staminaMinutes < 2520) {
				staminaPzActive = true;
				uint32_t delay = (staminaMinutes > 2400) ? staminaPzGreenDelayMs / (60 * 1000) : staminaPzOrangeDelayMs / (60 * 1000);
				const auto gain = getStaminaPzGain();
				sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You're in the protection zone. Every {} minutes, gain {} stamina.", delay, gain));
			} else {
				staminaPzActive = false;
			}
		}
		if (!group->access && isMounted() && !ConfigManager::getBoolean(ConfigManager::ALLOW_MOUNT_IN_PZ)) {
			dismount();
			g_game.internalCreatureChangeOutfit(this, defaultOutfit);
			wasMounted = true;
		}
	} else {
		// Stop stamina regeneration when leaving protection zone
		if (staminaPzActive) {
			sendTextMessage(MESSAGE_STATUS_SMALL, "You are no longer refilling stamina, since you left a regeneration zone.");
		}
		staminaPzActive = false;

		if (wasMounted) {
			toggleMount(true);
			wasMounted = false;
		}
	}

	g_game.updateCreatureWalkthrough(this);
	sendIcons();
}

void Player::onAttackedCreatureChangeZone(ZoneType_t zone)
{
	if (zone == ZONE_PROTECTION) {
		if (!hasFlag(PlayerFlag_IgnoreProtectionZone)) {
			setAttackedCreature(nullptr);
			onAttackedCreatureDisappear(false);
		}
	} else if (zone == ZONE_NOPVP) {
		if (auto ac = attackedCreature.lock(); ac && ac->getPlayer()) {
			if (!hasFlag(PlayerFlag_IgnoreProtectionZone)) {
				setAttackedCreature(nullptr);
				onAttackedCreatureDisappear(false);
			}
		}
	} else if (zone == ZONE_NORMAL) {
		// attackedCreature can leave a pvp zone if not pzlocked
		if (g_game.getWorldType() == WORLD_TYPE_NO_PVP) {
			if (auto ac = attackedCreature.lock(); ac && ac->getPlayer()) {
				setAttackedCreature(nullptr);
				onAttackedCreatureDisappear(false);
			}
		}
	}
}

void Player::updateStaminaRegen(int64_t timePassed)
{
	if (!staminaPzActive && !staminaTrainerActive) {
		return;
	}

	// Stamina PZ regeneration
	if (staminaPzActive && staminaMinutes < 2520) {
		staminaPzTicks += timePassed;
		
		// Calculate delay based on current stamina level (cached for efficiency)
		uint32_t delayMs = (staminaMinutes > 2400) ? staminaPzGreenDelayMs : staminaPzOrangeDelayMs;
		
		if (staminaPzTicks >= delayMs) {
			staminaPzTicks -= delayMs;
			const auto gain = std::min<uint16_t>(2520 - staminaMinutes, getStaminaPzGain());
			setStaminaMinutes(staminaMinutes + gain);
			sendStats();
			sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("It has been regenerated {} of stamina due to being in the protection zone.", gain));
			
			if (staminaMinutes >= 2520) {
				staminaPzActive = false;
				sendTextMessage(MESSAGE_STATUS_SMALL, "You are no longer refilling stamina, because your stamina is already full.");
			}
		}
	} else {
		staminaPzActive = false;
	}

	// Stamina Trainer regeneration
	if (staminaTrainerActive) {
		auto target = getAttackedCreatureShared();
		if (target && isTrainerTarget(target.get())) {
			staminaTrainerTicks += timePassed;

			if (staminaTrainerTicks >= staminaTrainerDelayMs) {
				staminaTrainerTicks -= staminaTrainerDelayMs;
				uint16_t gain = ConfigManager::getInteger(ConfigManager::STAMINA_TRAINER_GAIN);
				setStaminaMinutes(staminaMinutes + gain);
				sendStats();
				sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("It has been regenerated {} of stamina by being in training.", gain));
			}
		} else {
			staminaTrainerActive = false;
		}
	}
}

bool Player::isTrainerTarget(Creature* creature) const
{
	if (!creature) {
		return false;
	}

	std::string_view trainerNames = ConfigManager::getString(ConfigManager::STAMINATRAINER_NAMES);
	if (trainerNames.empty()) {
		return creature->getName() == "Trainer";
	}

	const std::string& targetName = creature->getName();
	size_t pos = 0;
	while (pos < trainerNames.length()) {
		size_t semicolon = trainerNames.find(';', pos);
		std::string_view name;
		if (semicolon == std::string_view::npos) {
			name = trainerNames.substr(pos);
			pos = trainerNames.length();
		} else {
			name = trainerNames.substr(pos, semicolon - pos);
			pos = semicolon + 1;
		}

		// Trim whitespace
		size_t start = name.find_first_not_of(" \t\n\r");
		size_t end = name.find_last_not_of(" \t\n\r");
		if (start != std::string_view::npos) {
			name = name.substr(start, end - start + 1);
		}

		if (!name.empty() && targetName == name) {
			return true;
		}
	}
	return false;
}

void Player::onRemoveCreature(Creature* creature, bool isLogout)
{
	Creature::onRemoveCreature(creature, isLogout);

	if (creature == this) {
		removalInProgress = true;
		g_voiceChat.leave(getID());
		// A Lua handler may abort before calling the native settlement API.
		// Release that reservation while its original container parents still exist.
		(void)Market::finishMoney(this, !persistenceQuarantined);
		for (int32_t slot = CONST_SLOT_FIRST; !persistenceQuarantined && slot <= CONST_SLOT_LAST; ++slot) {
			Item* item = inventory[slot].get();
			if (item) {
				g_moveEvents->onPlayerDeEquip(this, item, static_cast<slots_t>(slot));
			}
		}

		if (isLogout) {
			loginPosition = getPosition();

			if (getInstanceID() != 0) {
				// The Account Manager's private instance (see ProtocolGame::finishLogin) is not
				// a place to leave: it keeps its position.
				if (accountManager != ACCOUNT_MANAGER_NEW && accountManager != ACCOUNT_MANAGER_ACCOUNT) {
					loginPosition = town->getTemplePosition();
				}
				setInstanceID(0);
			}
		}

		if (accountManager != ACCOUNT_MANAGER_NONE) {
			managerTalkState.fill(false);
			managerData.sex = PLAYERSEX_FEMALE;
			managerData.accountId = 0;
			managerData.vocationId = 0;
			managerData.townId = 0;
			managerData.string1.clear();
			managerData.string2.clear();
			managerData.accountName.clear();
		}

		lastLogout = time(nullptr);

		if (eventWalk != 0) {
			setFollowCreature(nullptr);
		}

		if (!tradePartner.expired()) {
			g_game.internalCloseTrade(this);
		}

		closeShopWindow();

		clearPartyInvitations();

		if (auto p = party.lock()) {
			p->leaveParty(this, true);
		}

		g_chat->removeUserFromAllChannels(*this);

		if (auto guild = getGuild()) {
			guild->removeMember(this);
			this->guild.reset();
		}

		IOLoginData::removeOnlineStatus(guid);
		if (persistenceQuarantined) {
			// Structural world cleanup above is required, but logout/de-equip Lua,
			// familiar writes and a new player snapshot must not overwrite the WAL.
			return;
		}

		Familiar::onPlayerLogout(this);

		bool quickLootPersisted = false;
		for (uint32_t tries = 0; tries < 3; ++tries) {
			if (flushQuickLootPersistence(true)) {
				quickLootPersisted = true;
				break;
			}
		}
		if (!quickLootPersisted && quickLootSaveDirty) {
			LOG_ERROR(fmt::format("[QuickLoot] Failed to persist settings on logout for player {}", getName()));
		}

		bool saved = false;
		bool queued = false;
		for (uint32_t tries = 0; tries < 3; ++tries) {
			// orderedFallback: if the rows are locked, queue the latest state in
			// order instead of stalling the dispatcher (relogin waits for it).
			const auto result = g_saveManager.savePlayerSyncResult(this, true);
			if (result == SaveManager::SyncSaveResult::Committed) {
				saved = true;
				break;
			}
			if (result == SaveManager::SyncSaveResult::Queued) {
				queued = true;
				break;
			}
			if (g_saveManager.hasFailedRecovery(guid)) { break; }
			if (g_saveManager.hasPendingPlayerSave(guid)) { queued = true; break; }
		}

		if (queued) {
			LOG_INFO(fmt::format("[SaveManager] guid={} stage=logout latest_state=queued flush=pending", guid));
		} else if (!saved) {
			LOG_ERROR(fmt::format("Error while saving player: {}", getName()));
		}
	}
}

void Player::openShopWindow(const std::list<ShopInfo>& shop)
{
	shopItemList = shop;
	sendShop();
	sendSaleItemList();
}

void Player::setShopOwner(Npc* owner, int32_t onBuy, int32_t onSell)
{
	shopOwner = getSharedNpc(owner);
	saleItemListScheduled = false;
	purchaseCallback = onBuy;
	saleCallback = onSell;
}

bool Player::closeShopWindow(bool sendCloseShopWindow /*= true*/)
{
	// unreference callbacks
	int32_t onBuy;
	int32_t onSell;

	Npc* npc = getShopOwner(onBuy, onSell);
	if (!npc) {
		shopItemList.clear();
		return false;
	}

	setShopOwner(nullptr, -1, -1);
	npc->onPlayerEndTrade(this, onBuy, onSell);

	if (sendCloseShopWindow) {
		sendCloseShop();
	}

	shopItemList.clear();
	return true;
}

void Player::onWalk(Direction& dir)
{
	const Position& fromPos = getPosition();
	const Position& toPos = getNextPosition(dir, fromPos);
	if (!g_events->eventPlayerOnStepTile(this, fromPos, toPos)) {
		return;
	}

	Creature::onWalk(dir);
	setNextActionTask(nullptr);
}

void Player::onCreatureMove(Creature* creature, const Tile* newTile, const Position& newPos, const Tile* oldTile,
                            const Position& oldPos, bool teleport)
{
	Creature::onCreatureMove(creature, newTile, newPos, oldTile, oldPos, teleport);

	auto follow = followCreature.lock();
	if (hasFollowPath && (creature == follow.get() || (creature == this && follow))) {
		requestFollowPathUpdate();
	}

	if (creature != this) {
		return;
	}

	if (tradeState != TRADE_TRANSFER) {
		// check if we should close trade
		if (tradeItem.lock() && !tradeItem.lock()->getPosition().isInRange(getPosition(), 1, 1, 0)) {
			g_game.internalCloseTrade(this);
		}

		if (auto tp = tradePartner.lock()) {
			if (!tp->getPosition().isInRange(getPosition(), 2, 2, 0)) {
				g_game.internalCloseTrade(this);
			}
		}
	}

	if (auto p = party.lock()) {
		p->updateSharedExperience();
	}

	if (teleport || oldPos.z != newPos.z) {
		const int64_t ticks = getInteger(ConfigManager::STAIRHOP_DELAY);
		if (ticks > 0) {
			if (auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_PACIFIED, ticks, 0)) {
				addCondition(std::move(condition));
			}
		}
	}
}

// container
void Player::onAddContainerItem(const Item* item)
{
	const Container* container = nullptr;
	if (item) {
		if (const Cylinder* parent = item->getParent()) {
			if (const Item* parentItem = parent->getItem()) {
				container = parentItem->getContainer();
			}
		}
	}
	if (canReceivePackedPlayerInventory() && (isOwnedInventoryItem(this, item) || isOwnedOrOpenContainer(this, container))) {
		scheduleAstraPlayerInventorySnapshot();
	}

	checkTradeState(item);
}

void Player::onUpdateContainerItem(const Container* container, const Item* oldItem, const Item* newItem)
{
	const bool updatesAstraInventory = canReceivePackedPlayerInventory() &&
	                                   (isOwnedOrOpenContainer(this, container) ||
	                                    isOwnedInventoryItem(this, oldItem) ||
	                                    isOwnedInventoryItem(this, newItem));
	if (oldItem == newItem && updatesAstraInventory) {
		scheduleAstraPlayerInventorySnapshot();
	}

	if (oldItem != newItem) {
		onRemoveContainerItem(container, oldItem);
	} else if (isTradeAcceptedByBoth()) {
		return;
	}

	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(oldItem);
	}
}

void Player::onRemoveContainerItem(const Container* container, const Item* item)
{
	if (canReceivePackedPlayerInventory() && (isOwnedOrOpenContainer(this, container) || isOwnedInventoryItem(this, item))) {
		scheduleAstraPlayerInventorySnapshot();
	}

	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(item);

		if (tradeItem.lock()) {
			if (tradeItem.lock()->getParent() != container && container->isHoldingItem(tradeItem.lock().get())) {
				g_game.internalCloseTrade(this);
			}
		}
	}
}

void Player::onCloseContainer(const Container* container)
{
	if (!client) {
		return;
	}

	for (auto it = openContainers.begin(); it != openContainers.end();) {
		auto openContainerRef = it->second.container.lock();
		if (!openContainerRef) {
			it = openContainers.erase(it);
			continue;
		}

		if (openContainerRef.get() == container) {
			client->sendCloseContainer(it->first);
		}
		++it;
	}
}

void Player::onSendContainer(const Container* container)
{
	if (!client) {
		return;
	}

	bool hasParent = containerHasParent(container, this);
	for (auto it = openContainers.begin(); it != openContainers.end();) {
		OpenContainer& openContainer = it->second;
		auto openContainerRef = openContainer.container.lock();
		if (!openContainerRef) {
			it = openContainers.erase(it);
			continue;
		}

		if (openContainerRef.get() == container) {
			client->sendContainer(it->first, container, hasParent, openContainer.index);
		}
		++it;
	}
}

// inventory
void Player::onUpdateInventoryItem(Item* oldItem, Item* newItem)
{
	if (oldItem != newItem) {
		onRemoveInventoryItem(oldItem);
	} else if (isTradeAcceptedByBoth()) {
		return;
	}

	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(oldItem);
	}
}

void Player::onRemoveInventoryItem(Item* item)
{
	if (tradeState != TRADE_TRANSFER) {
		checkTradeState(item);

		if (tradeItem.lock()) {
			const Container* container = item->getContainer();
			if (container && container->isHoldingItem(tradeItem.lock().get())) {
				g_game.internalCloseTrade(this);
			}
		}
	}
}

bool Player::canReceiveAstraItemState() const
{
	if (!client) {
		return false;
	}

	const ProtocolGame_ptr protocol = client->protocol();
	return protocol && protocol->canSendAstraItemState();
}

bool Player::canReceivePackedPlayerInventory() const
{
	if (!client) {
		return false;
	}

	const ProtocolGame_ptr protocol = client->protocol();
	return protocol && protocol->canSendPackedPlayerInventory();
}

void Player::sendAstraPlayerInventorySnapshot() const
{
	if (!client) {
		return;
	}

	const ProtocolGame_ptr protocol = client->protocol();
	if (!protocol || !protocol->canSendPackedPlayerInventory()) {
		return;
	}

	protocol->sendPlayerInventory();
}

void Player::scheduleAstraPlayerInventorySnapshot()
{
	if (!canReceivePackedPlayerInventory()) {
		return;
	}

	if (astraPlayerInventorySnapshotScheduled) {
		return;
	}

	astraPlayerInventorySnapshotScheduled = true;
	const uint32_t playerId = getID();
	g_dispatcher.addTask([playerId]() {
		if (auto player = g_game.getPlayerByID(playerId)) {
			player->flushAstraPlayerInventorySnapshot();
		}
	});
}

void Player::flushAstraPlayerInventorySnapshot()
{
	astraPlayerInventorySnapshotScheduled = false;
	sendAstraPlayerInventorySnapshot();
}

// Only while onTradeAccept runs, which may still change the offered items, see Game::closeTradeOfChangedItem.
bool Player::isTradeAcceptedByBoth() const
{
	const auto partner = tradePartner.lock();
	return tradeState == TRADE_ACCEPT && partner && partner->tradeState == TRADE_ACCEPT;
}

void Player::checkTradeState(const Item* item)
{
	if (!tradeItem.lock() || tradeState == TRADE_TRANSFER) {
		return;
	}

	if (tradeItem.lock().get() == item) {
		g_game.internalCloseTrade(this);
	} else {
		const Container* container = dynamic_cast<const Container*>(item->getParent());
		while (container) {
			if (container == tradeItem.lock().get()) {
				g_game.internalCloseTrade(this);
				break;
			}

			container = dynamic_cast<const Container*>(container->getParent());
		}
	}
}

void Player::setNextWalkActionTask(std::unique_ptr<SchedulerTask> task)
{
	if (walkTaskEvent != 0) {
		g_scheduler.stopEvent(walkTaskEvent);
		walkTaskEvent = 0;
	}

	walkTask = std::move(task);
}

void Player::setNextWalkTask(std::unique_ptr<SchedulerTask> task)
{
	if (nextStepEvent != 0) {
		g_scheduler.stopEvent(nextStepEvent);
		nextStepEvent = 0;
	}

	if (task) {
		nextStepEvent = g_scheduler.addEvent(std::move(task));
		resetIdleTime();
	}
}

void Player::setNextActionTask(std::unique_ptr<SchedulerTask> task, bool resetIdleTime /*= true */)
{
	if (actionTaskEvent != 0) {
		g_scheduler.stopEvent(actionTaskEvent);
		actionTaskEvent = 0;
	}

	if (task) {
		actionTaskEvent = g_scheduler.addEvent(std::move(task));
		if (resetIdleTime) {
			this->resetIdleTime();
		}
	}
}

uint32_t Player::getNextActionTime() const { return std::max<int64_t>(MIN_TASK_INTERVAL, nextAction - OTSYS_TIME()); }

void Player::onThink(uint32_t interval)
{
	Creature::onThink(interval);

	// O protocolo 8.6 exibe o opcode 0x86 como um quadrado temporário.
	// Limita a renovação para evitar uma enxurrada de pacotes em todo onThink.
	if (isInPvpSituation()) {
		pvpSquareRefreshTicks += interval;
		if (pvpSquareRefreshTicks >= 1000) {
			pvpSquareRefreshTicks = 0;
			g_game.updateCreatureSquare(this);
		}
	} else {
		pvpSquareRefreshTicks = 0;
	}

	if (client && getIP() == 0) {
		if (hasCondition(CONDITION_INFIGHT)) {
			ghostModeStartTime = 0;

			// Stop attacking if the player closes the game (Force Exit)
			if (!attackedCreature.expired()) {
				setAttackedCreature(nullptr);
			}

		} else {
			if (ghostModeStartTime == 0) {
				ghostModeStartTime = OTSYS_TIME();
			} else if (OTSYS_TIME() - ghostModeStartTime >= 60000) {
				kickPlayer(true);
				return;
			}
		}
	} else {
		ghostModeStartTime = 0;
	}

	if (protectionTime > 0) {
		--protectionTime;
	}

	sendPing();
	if (isRemoved()) {
		return;
	}

	if (client && client->isWaitingForUpdate()) {
		IOLoginData::updateOnlineStatus(getGUID(), false, client->isBroadcasting(), client->password(), client->description(), client->spectatorList().size());
		client->setUpdateStatus(false);
	}

	MessageBufferTicks += interval;
	if (MessageBufferTicks >= 1500) {
		MessageBufferTicks = 0;
		addMessageBuffer();
	}

	if (!getTile()->hasFlag(TILESTATE_NOLOGOUT) && !isAccessPlayer() && !(client && client->protocol() && client->protocol()->isSpectator) && !hasCondition(CONDITION_INFIGHT)) {
		idleTime += interval;
		const int32_t kickAfterMinutes = getInteger(ConfigManager::KICK_AFTER_MINUTES);
		if (idleTime > (kickAfterMinutes * 60000) + 60000) {
			kickPlayer(true);
		} else if (client && idleTime == 60000 * kickAfterMinutes) {
			client->sendTextMessage(TextMessage(
			    MESSAGE_STATUS_WARNING,
			    fmt::format(
			        "There was no variation in your behaviour for {:d} minutes. You will be disconnected in one minute if there is no change in your actions until then.",
			        kickAfterMinutes)));
		}
	} else {
		if (hasCondition(CONDITION_INFIGHT)) {
			idleTime = 0;
		}
	}

	bool imbuementDecayed = false;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = inventory[slot].get();
		if (item && item->hasImbuements()) {
			if (item->decayImbuements(hasCondition(CONDITION_INFIGHT))) {
				imbuementDecayed = true;
			}
			// A timer tick does not change bonuses. Expiration already calls
			// removeImbuementEffect(), which sends the changed skills and stats.
		}
	}
	if (imbuementDecayed) {
		sendImbuementDurations();
	}

	if (g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
		checkSkullTicks(interval / 1000);
	}
	checkExpiredRevenges();

	addOfflineTrainingTime(interval);
	if (lastStatsTrainingTime != getOfflineTrainingTime() / 60 / 1000) {
		sendStats();
	}

	// Refresh streaks on claims, premium changes and day rollover, even while idle.
	if (getZone() == ZONE_PROTECTION || restingAreaLevel != 0) {
		updateRestingArea(interval);
	}
	updateStaminaRegen(interval);
}

uint32_t Player::isMuted() const
{
	if (hasFlag(PlayerFlag_CannotBeMuted)) {
		return 0;
	}

	int32_t muteTicks = 0;
	for (const auto& condition : conditions) {
		if (condition->getType() == CONDITION_MUTED && condition->getTicks() > muteTicks) {
			muteTicks = condition->getTicks();
		}
	}
	return static_cast<uint32_t>(muteTicks) / 1000;
}

void Player::addMessageBuffer()
{
	if (MessageBufferCount > 0 && getInteger(ConfigManager::MAX_MESSAGEBUFFER) != 0 &&
	    !hasFlag(PlayerFlag_CannotBeMuted)) {
		--MessageBufferCount;
	}
}

void Player::removeMessageBuffer()
{
	if (hasFlag(PlayerFlag_CannotBeMuted)) {
		return;
	}

	const int64_t maxMessageBuffer = getInteger(ConfigManager::MAX_MESSAGEBUFFER);
	if (maxMessageBuffer != 0 && MessageBufferCount <= maxMessageBuffer + 1) {
		if (++MessageBufferCount > maxMessageBuffer) {
			uint32_t muteCount = 1;
			auto it = muteCountMap.find(guid);
			if (it != muteCountMap.end()) {
				muteCount = it->second;
			}

			uint32_t muteTime = 5 * muteCount * muteCount;
			muteCountMap[guid] = muteCount + 1;
			auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_MUTED, muteTime * 1000, 0);
			addCondition(std::move(condition));

			sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("You are muted for {:d} seconds.", muteTime));
		}
	}
}

void Player::drainHealth(const std::shared_ptr<Creature>& attacker, int32_t damage)
{
	if (damage > 0 && uniform_random(1, 100) <= 10) {
		g_game.addSoundEffect(getPosition(), sex == PLAYERSEX_FEMALE ? 2518 : 2519, getInstanceID(), this);
	}
	Creature::drainHealth(attacker, damage);
	sendStats();
}

void Player::drainMana(const std::shared_ptr<Creature>& attacker, int32_t manaLoss)
{
	onAttacked();
	changeMana(-manaLoss);

	if (attacker) {
		addDamagePoints(attacker, manaLoss);
	}

	sendStats();
}

void Player::addManaSpent(uint64_t amount, bool artificial /*= false*/)
{
	if (hasFlag(PlayerFlag_NotGainMana)) {
		return;
	}

	uint64_t currReqMana = vocation->getReqMana(magLevel);
	uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);
	if (currReqMana >= nextReqMana) {
		// player has reached max magic level
		return;
	}

	g_events->eventPlayerOnGainSkillTries(this, SKILL_MAGLEVEL, amount, artificial);
	if (amount == 0) {
		return;
	}

	bool sendUpdateStats = false;
	bool loyaltyChanged = false;
	const auto previous = loyaltyProgress[SKILL_MAGLEVEL];
	while ((manaSpent + amount) >= nextReqMana) {
		amount -= nextReqMana - manaSpent;

		magLevel++;
		manaSpent = 0;
		loyaltyChanged |= updateLoyaltyMagic();

		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to magic level {:d}.", magLevel));
		sendScreenshotAndBannerUpSkill(SKILL_MAGLEVEL, magLevel);

		g_creatureEvents->playerAdvance(this, SKILL_MAGLEVEL, magLevel - 1, magLevel);

		sendUpdateStats = true;
		currReqMana = nextReqMana;
		nextReqMana = vocation->getReqMana(magLevel + 1);
		if (currReqMana >= nextReqMana) {
			notifyLoyaltyProgress(SKILL_MAGLEVEL, previous, loyaltyChanged);
			if (loyaltyChanged) {
				sendStats();
			}
			return;
		}
	}

	manaSpent += amount;

	uint8_t oldPercent = magLevelPercent;
	if (nextReqMana > currReqMana) {
		magLevelPercent = Player::getBasisPointLevel(manaSpent, nextReqMana) / 100;
	} else {
		magLevelPercent = 0;
	}

	if (oldPercent != magLevelPercent) {
		sendUpdateStats = true;
	}

	loyaltyChanged |= updateLoyaltyMagic();
	notifyLoyaltyProgress(SKILL_MAGLEVEL, previous, loyaltyChanged);
	if (sendUpdateStats || loyaltyChanged) {
		sendStats();
	}
}

void Player::removeManaSpent(uint64_t amount, bool notify /* = false*/)
{
	if (amount == 0) {
		return;
	}

	uint32_t oldLevel = magLevel;
	uint8_t oldPercent = magLevelPercent;

	while (amount > manaSpent && magLevel > 0) {
		amount -= manaSpent;
		manaSpent = vocation->getReqMana(magLevel);
		magLevel--;
	}

	manaSpent -= amount;

	uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);
	if (nextReqMana > vocation->getReqMana(magLevel)) {
		magLevelPercent = Player::getBasisPointLevel(manaSpent, nextReqMana) / 100;
	} else {
		magLevelPercent = 0;
	}

	const auto previous = loyaltyProgress[SKILL_MAGLEVEL];
	const bool loyaltyChanged = updateLoyaltyMagic();
	notifyLoyaltyProgress(SKILL_MAGLEVEL, previous, loyaltyChanged);
	if (loyaltyChanged) {
		sendStats();
	}

	if (notify) {
		bool sendUpdateStats = false;
		if (oldLevel != magLevel) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You were downgraded to magic level {:d}.", magLevel));
			sendUpdateStats = true;
		}

		if (!loyaltyChanged && (sendUpdateStats || oldPercent != magLevelPercent)) {
			sendStats();
		}
	}
}

void Player::addExperience(const std::shared_ptr<Creature>& source, uint64_t exp, bool sendText /* = false*/)
{
	uint64_t currLevelExp = Player::getExpForLevel(level);
	uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
	uint64_t rawExp = exp;
	if (currLevelExp >= nextLevelExp) {
		// player has reached max level
		levelPercent = 0;
		sendStats();
		return;
	}

	g_events->eventPlayerOnGainExperience(this, source.get(), exp, rawExp, sendText);
	if (exp == 0) {
		return;
	}

	experience += exp;

	uint32_t prevLevel = level;
	while (experience >= nextLevelExp) {
		++level;
		healthMax += vocation->getHPGain();
		health += vocation->getHPGain();
		manaMax += vocation->getManaGain();
		mana += vocation->getManaGain();
		capacity += vocation->getCapGain();

		currLevelExp = nextLevelExp;
		nextLevelExp = Player::getExpForLevel(level + 1);
		if (currLevelExp >= nextLevelExp) {
			// player has reached max level
			break;
		}
	}

	if (prevLevel != level) {
		health = getMaxHealth();
		mana = getMaxMana();

		updateBaseSpeed();
		setBaseSpeed(getBaseSpeed());

		g_game.changeSpeed(this, 0);
		g_game.addCreatureHealth(this);

		const uint64_t protectionLevel = getInteger(ConfigManager::PROTECTION_LEVEL);
		if (prevLevel < protectionLevel && level >= protectionLevel) {
			g_game.updateCreatureWalkthrough(this);
		}

		if (auto p = party.lock()) {
			p->updateSharedExperience();
		}

		g_creatureEvents->playerAdvance(this, SKILL_LEVEL, prevLevel, level);

		sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                fmt::format("You advanced from Level {:d} to Level {:d}.", prevLevel, level));
		sendScreenshotAndBannerUpLevel(level);
	}

	if (nextLevelExp > currLevelExp) {
		levelPercent = Player::getBasisPointLevel(experience - currLevelExp, nextLevelExp - currLevelExp) / 100;
	} else {
		levelPercent = 0;
	}
	sendStats();
}

void Player::removeExperience(uint64_t exp, bool sendText /* = false*/)
{
	if (experience == 0 || exp == 0) {
		return;
	}

	g_events->eventPlayerOnLoseExperience(this, exp);
	if (exp == 0) {
		return;
	}

	uint64_t lostExp = experience;
	experience = std::max<int64_t>(0, experience - exp);

	if (sendText) {
		lostExp -= experience;

		const std::string lostExpText =
		    getBoolean(ConfigManager::MODIFY_EXP_IN_K) ? formatValueK(static_cast<int64_t>(lostExp)) : std::to_string(lostExp);
		std::string expString = lostExpText + (lostExp != 1 ? " experience points." : " experience point.");

		TextMessage message(MESSAGE_STATUS_DEFAULT, "You lost " + expString);
		sendTextMessage(message);

		SpectatorVec spectators;
		g_game.map.getSpectators(spectators, position, false, true);
		InstanceUtils::filterByInstanceInPlace(spectators, getInstanceID());
		g_game.addAnimatedText(spectators, std::to_string(lostExp), position, TEXTCOLOR_RED);
		spectators.erase(this);
		if (!spectators.empty()) {
			message.type = MESSAGE_STATUS_DEFAULT;
			message.text = getName() + " lost " + expString;
			for (const auto& spectator : spectators) {
				static_cast<Player*>(spectator.get())->sendTextMessage(message);
			}
		}
	}

	uint32_t oldLevel = level;
	uint64_t currLevelExp = Player::getExpForLevel(level);

	while (level > 1 && experience < currLevelExp) {
		--level;
		healthMax = std::max<int32_t>(0, healthMax - vocation->getHPGain());
		manaMax = std::max<int32_t>(0, manaMax - vocation->getManaGain());
		capacity = std::max<int32_t>(0, capacity - vocation->getCapGain());
		currLevelExp = Player::getExpForLevel(level);
	}

	if (oldLevel != level) {
		health = getMaxHealth();
		mana = getMaxMana();

		updateBaseSpeed();
		setBaseSpeed(getBaseSpeed());

		g_game.changeSpeed(this, 0);
		g_game.addCreatureHealth(this);

		const uint64_t protectionLevel = getInteger(ConfigManager::PROTECTION_LEVEL);
		if (oldLevel >= protectionLevel && level < protectionLevel) {
			g_game.updateCreatureWalkthrough(this);
		}

		if (auto p = party.lock()) {
			p->updateSharedExperience();
		}

		sendTextMessage(MESSAGE_EVENT_ADVANCE,
		                fmt::format("You were downgraded from Level {:d} to Level {:d}.", oldLevel, level));
	}

	uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
	if (nextLevelExp > currLevelExp) {
		levelPercent = Player::getBasisPointLevel(experience - currLevelExp, nextLevelExp - currLevelExp) / 100;
	} else {
		levelPercent = 0;
	}
	sendStats();
}

uint16_t Player::getBasisPointLevel(uint64_t count, uint64_t nextLevelCount)
{
	if (nextLevelCount == 0) {
		return 0;
	}

	uint16_t result = ((count * 10000.) / nextLevelCount);
	if (result > 10000) {
		return 0;
	}
	return result;
}

void Player::onBlockHit()
{
	if (shieldBlockCount > 0) {
		--shieldBlockCount;

		if (hasShield()) {
			addSkillAdvance(SKILL_SHIELD, 1);
		}
	}
}

void Player::onAttackedCreatureBlockHit(BlockType_t blockType)
{
	lastAttackBlockType = blockType;

	switch (blockType) {
		case BLOCK_NONE: {
			addAttackSkillPoint = true;
			bloodHitCount = 30;
			shieldBlockCount = 30;
			break;
		}

		case BLOCK_DEFENSE:
		case BLOCK_ARMOR: {
			// need to draw blood every 30 hits
			if (bloodHitCount > 0) {
				addAttackSkillPoint = true;
				--bloodHitCount;
			} else {
				addAttackSkillPoint = false;
			}
			break;
		}

		default: {
			addAttackSkillPoint = false;
			break;
		}
	}
}

bool Player::hasShield() const
{
	Item* item = inventory[CONST_SLOT_LEFT].get();
	if (item && item->getWeaponType() == WEAPON_SHIELD) {
		return true;
	}

	item = inventory[CONST_SLOT_RIGHT].get();
	if (item && item->getWeaponType() == WEAPON_SHIELD) {
		return true;
	}
	return false;
}

uint32_t Player::getEquipmentAttackSpeedPercent() const
{
	uint64_t total = 0;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		const auto inventorySlot = static_cast<slots_t>(slot);
		const Item* item = getInventoryItem(inventorySlot);
		if (item && isItemAbilityEnabled(inventorySlot)) {
			total = std::min<uint64_t>(total + item->getAttackSpeedPercent(),
			                           std::numeric_limits<uint32_t>::max());
		}
	}
	return static_cast<uint32_t>(total);
}

uint32_t Player::getEquipmentDamagePercent() const
{
	uint64_t total = 0;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		const auto inventorySlot = static_cast<slots_t>(slot);
		const Item* item = getInventoryItem(inventorySlot);
		if (item && isItemAbilityEnabled(inventorySlot)) {
			total = std::min<uint64_t>(total + item->getDamagePercent(),
			                           std::numeric_limits<uint32_t>::max());
		}
	}
	return static_cast<uint32_t>(total);
}

uint32_t Player::getEquipmentDamageReductionPercent() const
{
	uint32_t total = 0;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		const auto inventorySlot = static_cast<slots_t>(slot);
		const Item* item = getInventoryItem(inventorySlot);
		if (item && isItemAbilityEnabled(inventorySlot)) {
			total = static_cast<uint32_t>(std::min<uint64_t>(
			    100, static_cast<uint64_t>(total) + item->getDamageReductionPercent()));
		}
	}
	return total;
}

uint64_t Player::getAttackSpeedBeforeEquipmentBonus() const
{
	uint64_t baseSpeed = getRawAttackSpeed();
	if (resetAttackSpeedBonus > 0 && baseSpeed > static_cast<uint32_t>(resetAttackSpeedBonus)) {
		baseSpeed -= static_cast<uint32_t>(resetAttackSpeedBonus);
	}
	if (isDualWielding()) {
		const auto rate = getInteger(ConfigManager::DUAL_WIELDING_SPEED_RATE);
		if (rate > 0) {
			const auto rateValue = static_cast<uint64_t>(rate);
			baseSpeed = (baseSpeed * 100 + rateValue - 1) / rateValue;
		}
	}
	return baseSpeed;
}

uint32_t Player::getRawAttackSpeed() const
{
	return attackSpeed > 0 ? attackSpeed : vocation->getAttackSpeed();
}

uint32_t Player::getAttackSpeed() const
{
	return EquipmentCombatBonus::applyAttackSpeedPercent(getAttackSpeedBeforeEquipmentBonus(),
	                                                     getEquipmentAttackSpeedPercent());
}

bool Player::hasRealShield() const
{
	Item* item = inventory[CONST_SLOT_LEFT].get();
	if (item && item->getWeaponType() == WEAPON_SHIELD && Item::items[item->getID()].defense > 0) {
		return true;
	}

	item = inventory[CONST_SLOT_RIGHT].get();
	if (item && item->getWeaponType() == WEAPON_SHIELD && Item::items[item->getID()].defense > 0) {
		return true;
	}
	return false;
}

BlockType_t Player::blockHit(const std::shared_ptr<Creature>& attacker, CombatType_t combatType, int32_t& damage,
                             bool checkDefense /* = false*/, bool checkArmor /* = false*/, bool field /* = false*/,
                             bool ignoreResistances /* = false*/, CombatOrigin origin /* = ORIGIN_NONE */)
{
	BlockType_t blockType =
	    Creature::blockHit(attacker, combatType, damage, checkDefense, checkArmor, field, ignoreResistances, origin);

	if (attacker && combatType != COMBAT_HEALING) {
		sendCreatureSquare(attacker.get(), getCreatureSquare(attacker.get()));
	}

	if (blockType != BLOCK_NONE) {
		return blockType;
	}

	if (damage <= 0) {
		damage = 0;
		return BLOCK_ARMOR;
	}

	if (!ignoreResistances) {
		Reflect reflect;
		const int16_t mantraAbsorbPercent =
		    origin != ORIGIN_CONDITION && isMantraCombatType(combatType) ? getMantraAbsorbPercent(getMantraTotal()) : 0;

		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_AMMO; ++slot) {
			if (!isItemAbilityEnabled(static_cast<slots_t>(slot))) {
				continue;
			}

			std::shared_ptr<Item> item = inventory[slot];
			if (!item) {
				continue;
			}

			const ItemType& it = Item::items[item->getID()];
			if (!it.abilities) {
				if (damage <= 0) {
					damage = 0;
					return BLOCK_ARMOR;
				}

				continue;
			}

			int32_t totalAbsorbPercent = 0;
			const int16_t& absorbPercent = it.abilities->absorbPercent[combatTypeToIndex(combatType)];
			if (absorbPercent != 0) {
				totalAbsorbPercent += absorbPercent;
			}

			if (totalAbsorbPercent != 0) {
				damage -= std::ceil(damage * (totalAbsorbPercent / 100.));

				uint16_t charges = item->getCharges();
				if (charges != 0) {
					g_game.transformItem(item.get(), item->getID(), charges - 1);
				}
			}

			reflect += item->getReflect(combatType);

			if (field) {
				const int16_t& fieldAbsorbPercent = it.abilities->fieldAbsorbPercent[combatTypeToIndex(combatType)];
				if (fieldAbsorbPercent != 0) {
					damage -= std::ceil(damage * (fieldAbsorbPercent / 100.));

					uint16_t charges = item->getCharges();
					if (charges != 0) {
						g_game.transformItem(item.get(), item->getID(), charges - 1);
					}
				}
			}
			if (item->hasImbuements()) {
				for (auto imbuement : item->getImbuements()) {
					switch (imbuement->imbuetype) {
					case ImbuementType::IMBUEMENT_TYPE_FIRE_RESIST:
						if (combatType == COMBAT_FIREDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					case ImbuementType::IMBUEMENT_TYPE_EARTH_RESIST:
						if (combatType == COMBAT_EARTHDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					case ImbuementType::IMBUEMENT_TYPE_ICE_RESIST:
						if (combatType == COMBAT_ICEDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					case ImbuementType::IMBUEMENT_TYPE_ENERGY_RESIST:
						if (combatType == COMBAT_ENERGYDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					case ImbuementType::IMBUEMENT_TYPE_DEATH_RESIST:
						if (combatType == COMBAT_DEATHDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					case ImbuementType::IMBUEMENT_TYPE_HOLY_RESIST:
						if (combatType == COMBAT_HOLYDAMAGE) {
							damage -= std::round(damage * (imbuement->value / 100.));
						}
						break;
					default:
						break;
					}
				}
			}
		}

		if (mantraAbsorbPercent != 0) {
			damage -= std::ceil(damage * (mantraAbsorbPercent / 100.));
		}

		const float wheelAbsorbPercent = varCombatAbsorbPercent[combatTypeToIndex(combatType)];
		if (wheelAbsorbPercent != 0) {
			damage -= std::round(damage * (wheelAbsorbPercent / 100.0f));
		}

		if (attacker && reflect.chance > 0 && reflect.percent != 0 && uniform_random(1, 100) <= reflect.chance) {
			CombatDamage reflectDamage;
			reflectDamage.primary.type = combatType;
			reflectDamage.primary.value = -std::round(damage * (reflect.percent / 100.));
			reflectDamage.origin = ORIGIN_REFLECT;
			g_game.combatChangeHealth(this, attacker.get(), reflectDamage);
		}
	}

	if (damage <= 0) {
		damage = 0;
		blockType = BLOCK_ARMOR;
	}
	return blockType;
}

uint32_t Player::getIP() const
{
	if (client) {
		return client->getIP();
	}

	return 0;
}

void Player::death(Creature* lastHitCreature)
{
	judgedKillers.clear();
	g_game.addSoundEffect(getPosition(), sex == PLAYERSEX_FEMALE ? 2618 : 2619, getInstanceID(), this);
	loginPosition = town->getTemplePosition();
	setInstanceID(0);

	// Summons vanish when their master dies (same as on logout/removal);
	// otherwise they would stay bonded forever, never go idle and keep
	// wandering around looking for a master that respawned at the temple.
	std::vector<std::shared_ptr<Creature>> summonRefs;
	summonRefs.reserve(summons.size());
	for (const auto& summonRef : summons) {
		if (auto summon = summonRef.lock()) {
			summonRefs.push_back(std::move(summon));
		}
	}
	summons.clear();

	for (const auto& summon : summonRefs) {
		summon->setSkillLoss(false);
		if (summon->getMaster().get() == this) {
			summon->removeMaster();
		}
		g_game.removeCreature(summon.get(), false);
		g_game.addMagicEffect(summon->getPosition(), CONST_ME_POFF, summon->getInstanceID());
	}

	auto refreshDeathPingWindow = [this]() {
		const int64_t timeNow = OTSYS_TIME();
		lastPing = timeNow;
		lastPong = timeNow;
	};

	auto removeDeathConditions = [this]() {
		bool removedInFight = false;

		auto it = conditions.begin();
		while (it != conditions.end()) {
			const ConditionType_t type = (*it)->getType();
			if (type != CONDITION_INFIGHT && (!(*it)->isPersistent() || (*it)->isConstant())) {
				++it;
				continue;
			}

			auto owned = std::move(*it);
			it = conditions.erase(it);

			if (type == CONDITION_INFIGHT) {
				removedInFight = true;
			}

			owned->endCondition(this);
			onEndCondition(type);
		}

		if (!removedInFight && pzLocked) {
			pzLocked = false;
			onIdleStatus();
			clearAttacked();
			clearAttackedBy();

			if (getSkull() != SKULL_RED && getSkull() != SKULL_BLACK) {
				setSkull(SKULL_NONE);
			}

			sendIcons();
		}
	};

	auto clearDeathCombatState = [this]() {
		setAttackedCreature(nullptr);
		setFollowCreature(nullptr);
		stopWalk();
		clearAttacked();
		clearAttackedBy();
	};

	int32_t storedTotalReduceSkillLoss = totalReduceSkillLoss;

	if (skillLoss) {
		bool lastHitPlayer = Player::lastHitIsPlayer(lastHitCreature);

		// Magic level loss
		uint64_t sumMana = 0;
		for (uint32_t i = 1; i <= magLevel; ++i) {
			sumMana += vocation->getReqMana(i);
		}

		totalReduceSkillLoss = storedTotalReduceSkillLoss + temporaryDeathLossReduction;

		double deathLossPercent = getLostPercent();
		clearTemporaryDeathLossReduction();
		removeManaSpent(static_cast<uint64_t>((sumMana + manaSpent) * deathLossPercent), false);

		// Skill loss
		for (uint8_t i = SKILL_FIRST; i <= SKILL_LAST; ++i) { // for each skill
			uint64_t sumSkillTries = 0;
			for (uint16_t c = MINIMUM_SKILL_LEVEL + 1; c <= skills[i].level;
			     ++c) { // sum up all required tries for all skill levels
				sumSkillTries += vocation->getReqSkillTries(static_cast<skills_t>(i), c);
			}

			sumSkillTries += skills[i].tries;

			removeSkillTries(static_cast<skills_t>(i), sumSkillTries * deathLossPercent, false);
		}

		// Level loss
		uint64_t expLoss = static_cast<uint64_t>(experience * deathLossPercent);
		g_events->eventPlayerOnLoseExperience(this, expLoss);

		if (expLoss != 0) {
			uint32_t oldLevel = level;

			if (vocation->getId() == VOCATION_NONE || level > 7) {
				experience -= expLoss;
			}

			while (level > 1 && experience < Player::getExpForLevel(level)) {
				--level;
				healthMax = std::max<int32_t>(0, healthMax - vocation->getHPGain());
				manaMax = std::max<int32_t>(0, manaMax - vocation->getManaGain());
				capacity = std::max<int32_t>(0, capacity - vocation->getCapGain());
			}

			if (oldLevel != level) {
				sendTextMessage(MESSAGE_EVENT_ADVANCE,
				                fmt::format("You were downgraded from Level {:d} to Level {:d}.", oldLevel, level));
			}

			uint64_t currLevelExp = Player::getExpForLevel(level);
			uint64_t nextLevelExp = Player::getExpForLevel(level + 1);
			if (nextLevelExp > currLevelExp) {
				levelPercent = Player::getBasisPointLevel(experience - currLevelExp, nextLevelExp - currLevelExp) / 100;
			} else {
				levelPercent = 0;
			}
		}

		// Consume blessings on death (Crystal/Canary-style)
		bool hasTOF = blessings[1] > 0; // Twist of Fate = blessing 1
		if (hasTOF && lastHitPlayer) {
			blessings[1] = std::max<uint8_t>(0, blessings[1] - 1);
		} else if (hasTOF) {
			for (int i = 1; i <= PLAYER_MAX_BLESSINGS; i++) {
				blessings[i] = 0;
			}
			blessings[1] = 1; // Keep TOF
		} else {
			for (int i = 1; i <= PLAYER_MAX_BLESSINGS; i++) {
				blessings[i] = 0;
			}
		}

		if (getSkull() == SKULL_BLACK) {
			health = 40;
			mana = 0;
		} else {
			health = healthMax;
			mana = manaMax;
		}

		removeDeathConditions();
		clearDeathCombatState();
		refreshDeathPingWindow();
		sendStats();
		sendSkills();
		sendReLoginWindow();

		// Add death log entry for blessing history
		std::string deathMsg = "Died at Level " + std::to_string(level);
		if (lastHitCreature) {
			deathMsg += " by " + lastHitCreature->getNameDescription();
		}
		addDeathLog(static_cast<uint32_t>(OTSYS_TIME() / 1000), 0, deathMsg);

		g_creatureEvents->playerLogout(this);
	} else {
		setSkillLoss(true);

		health = healthMax;
		removeDeathConditions();
		clearDeathCombatState();
		g_game.internalTeleport(this, getTemplePosition(), true);
		refreshDeathPingWindow();
		g_game.addCreatureHealth(this);
		refreshWorldView();
		onThink(EVENT_CREATURE_THINK_INTERVAL);
		onIdleStatus();
		sendStats();

		std::string deathMsg = "Died at Level " + std::to_string(level);
		if (lastHitCreature) {
			deathMsg += " by " + lastHitCreature->getNameDescription();
		}
		addDeathLog(static_cast<uint32_t>(OTSYS_TIME() / 1000), 1, deathMsg);
	}
	clearTemporaryDeathLossReduction();
}

bool Player::dropCorpse(Creature* lastHitCreature, Creature* mostDamageCreature, bool lastHitUnjustified,
                        bool mostDamageUnjustified)
{
	if (getZone() != ZONE_PVP || !Player::lastHitIsPlayer(lastHitCreature)) {
		return Creature::dropCorpse(lastHitCreature, mostDamageCreature, lastHitUnjustified, mostDamageUnjustified);
	}
	// Persist death details so the Cyclopedia's Recent Deaths and Recent PvP
	// Kills pages remain available after the player logs out.
	const auto getResponsibleCreature = [](Creature* creature, std::shared_ptr<Creature>& masterRef) {
		if (creature && !creature->getPlayer()) {
			masterRef = creature->getMasterShared();
			if (masterRef && masterRef->getPlayer()) {
				return masterRef.get();
			}
		}
		return creature;
	};
	std::shared_ptr<Creature> killerMaster;
	std::shared_ptr<Creature> mostDamageMaster;
	Creature* killer = getResponsibleCreature(lastHitCreature, killerMaster);
	Creature* mostDamage = getResponsibleCreature(mostDamageCreature, mostDamageMaster);
	std::string killedBy = killer ? killer->getNameDescription() : "an unknown creature";
	std::string mostDamageBy = mostDamage ? mostDamage->getNameDescription() : "";
	const auto truncateUtf8 = [](std::string& value, size_t limit) {
		if (value.size() <= limit) {
			return;
		}
		while (limit > 0 && (static_cast<unsigned char>(value[limit]) & 0xC0) == 0x80) {
			--limit;
		}
		value.resize(limit);
	};
	truncateUtf8(killedBy, 255);
	truncateUtf8(mostDamageBy, 100);
	Database& db = Database::getInstance();
	const auto query = fmt::format(
	    "INSERT INTO `player_deaths` (`player_id`, `time`, `level`, `killed_by`, `is_player`, `mostdamage_by`, "
	    "`mostdamage_is_player`, `unjustified`, `mostdamage_unjustified`{:s}) VALUES ({:d}, {:d}, {:d}, {:s}, {:d}, {:s}, {:d}, {:d}, {:d}{:s})",
	    g_game.isMultiWorldEnabled() ? ", `world_id`" : "",
	    getGUID(), static_cast<uint32_t>(std::time(nullptr)), getLevel(), db.escapeString(killedBy),
	    Player::lastHitIsPlayer(lastHitCreature) ? 1 : 0, db.escapeString(mostDamageBy),
	    Player::lastHitIsPlayer(mostDamageCreature) ? 1 : 0, lastHitUnjustified ? 1 : 0,
	    mostDamageUnjustified ? 1 : 0,
	    g_game.isMultiWorldEnabled() ? fmt::format(", {:d}", g_game.getCurrentWorldId()) : std::string{});
	const uint32_t playerGuid = getGUID();
	(void)g_databaseTasks.addTask(query, [playerGuid](DBResult_ptr, bool success, uint64_t) {
		if (!success) {
			LOG_ERROR("[Cyclopedia] Failed to record PvP death for player {}", playerGuid);
			return;
		}
		const auto countQuery = fmt::format(
		    "SELECT COUNT(*) AS `total` FROM `player_deaths` WHERE `player_id` = {:d}", playerGuid);
		(void)g_databaseTasks.addTask(countQuery, [playerGuid](DBResult_ptr result, bool countSuccess, uint64_t) {
			if (!countSuccess || !result) {
				LOG_ERROR("[Cyclopedia] Failed to count death records for player {}", playerGuid);
				return;
			}
			const uint32_t count = result->getNumber<uint32_t>("total");
			if (count > 5) {
				(void)g_databaseTasks.addTask(fmt::format(
				    "DELETE FROM `player_deaths` WHERE `player_id` = {:d} ORDER BY `time` ASC LIMIT {:d}",
				    playerGuid, count - 5));
			}
		}, true);
	});

	setDropLoot(true);
	return false;
}

std::shared_ptr<Item> Player::getCorpse(Creature* lastHitCreature, Creature* mostDamageCreature)
{
	auto corpse = Creature::getCorpse(lastHitCreature, mostDamageCreature);
	if (corpse && corpse->getContainer()) {
		// Player corpses use the normal container format but must never enter
		// the monster Quick Loot flow.
		corpse->setCustomAttribute("QuickLootDisabled", true);
		size_t killersSize = getKillers().size();

		if (lastHitCreature) {
			if (!mostDamageCreature) {
				corpse->setSpecialDescription(
				    fmt::format("You recognize {:s}. {:s} was killed by {:s}{:s}", getNameDescription(),
				                getSex() == PLAYERSEX_FEMALE ? "She" : "He", lastHitCreature->getNameDescription(),
				                killersSize > 1 ? " and others." : "."));
			} else if (lastHitCreature != mostDamageCreature) {
				corpse->setSpecialDescription(
				    fmt::format("You recognize {:s}. {:s} was killed by {:s}, {:s}{:s}", getNameDescription(),
				                getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription(),
				                lastHitCreature->getNameDescription(), killersSize > 2 ? " and others." : "."));
			} else {
				corpse->setSpecialDescription(
				    fmt::format("You recognize {:s}. {:s} was killed by {:s} and others.", getNameDescription(),
				                getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			}
		} else if (mostDamageCreature) {
			if (killersSize > 1) {
				corpse->setSpecialDescription(fmt::format(
				    "You recognize {:s}. {:s} was killed by something evil, {:s}, and others", getNameDescription(),
				    getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			} else {
				corpse->setSpecialDescription(fmt::format(
				    "You recognize {:s}. {:s} was killed by something evil and others", getNameDescription(),
				    getSex() == PLAYERSEX_FEMALE ? "She" : "He", mostDamageCreature->getNameDescription()));
			}
		} else {
			corpse->setSpecialDescription(fmt::format("You recognize {:s}. {:s} was killed by something evil {:s}",
			                                          getNameDescription(), getSex() == PLAYERSEX_FEMALE ? "She" : "He",
			                                          killersSize ? " and others." : "."));
		}
	}
	return corpse;
}

void Player::addCombatExhaust(uint32_t ticks)
{
	auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_EXHAUST_COMBAT, ticks, 0);
	addCondition(std::move(condition));
}

void Player::addHealExhaust(uint32_t ticks)
{
	auto condition = Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_EXHAUST_HEAL, ticks, 0);
	addCondition(std::move(condition));
}

void Player::addInFightTicks(bool pzlock /*= false*/)
{
	if (hasFlag(PlayerFlag_NotGainInFight)) {
		return;
	}

	if (pzlock) {
		pzLocked = true;
	}

	auto condition =
	    Condition::createCondition(CONDITIONID_DEFAULT, CONDITION_INFIGHT, getInteger(ConfigManager::PZ_LOCKED), 0);
	addCondition(std::move(condition));
}

// Account Manager functionality removed

void Player::removeList()
{
	g_game.removePlayer(this);

	for (const auto& player : g_game.getPlayers()) {
		player->notifyStatusChange(this, VIPSTATUS_OFFLINE);
	}
}

void Player::addList()
{
	for (const auto& player : g_game.getPlayers()) {
		player->notifyStatusChange(this, VIPSTATUS_ONLINE);
	}

	g_game.addPlayer(this);
}

void Player::kickPlayer(bool displayEffect)
{
	if (persistenceQuarantined) {
		if (!isRemoved() && !removalInProgress) { g_game.removeCreature(this, false); }
		return;
	}
	g_creatureEvents->playerLogout(this);
	if (client) {
		client->logout(displayEffect, true);
	}
	g_game.removeCreature(this);
}

void Player::disconnectForPersistenceFailure()
{
	persistenceQuarantined = true;
	setMovementBlocked(true);
	setNextActionTask(nullptr);
	if (client) {
		client->disconnectClient("Your character's save could not be confirmed. Please contact support before reconnecting.");
		client->disconnect();
	}
	// Deliberately bypass playerLogout() scripts. onRemoveCreature performs only
	// structural cleanup when quarantined and never creates another player save.
	if (!isRemoved() && !removalInProgress) {
		// Retain the session until this Lua/dispatcher task unwinds. The packet
		// guard rejects all actions immediately; removing now could invalidate
		// the handler's Player userdata before it releases its reservations.
		if (auto self = g_game.getPlayerByGUID(guid)) {
			g_dispatcher.addTask([self] {
				if (!self->isRemoved() && !self->removalInProgress) { g_game.removeCreature(self.get(), false); }
			});
		}
	}
}

void Player::notifyStatusChange(Player* loginPlayer, VipStatus_t status)
{
	if (!client) {
		return;
	}

	auto it = VIPList.find(loginPlayer->guid);
	if (it == VIPList.end()) {
		return;
	}

	client->sendUpdatedVIPStatus(loginPlayer->guid, status);
}

bool Player::removeVIP(uint32_t vipGuid)
{
	if (VIPList.erase(vipGuid) == 0) {
		return false;
	}

	IOLoginData::removeVIPEntry(accountNumber, vipGuid);
	return true;
}

bool Player::addVIP(uint32_t vipGuid, std::string_view vipName, VipStatus_t status)
{
	if (VIPList.size() >= getMaxVIPEntries()) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "You cannot add more buddies.");
		return false;
	}

	auto result = VIPList.insert(vipGuid);
	if (!result.second) {
		sendTextMessage(MESSAGE_STATUS_SMALL, "This player is already in your list.");
		return false;
	}

	IOLoginData::addVIPEntry(accountNumber, vipGuid);
	if (client) {
		client->sendVIP(vipGuid, vipName, status);
	}
	return true;
}

bool Player::addVIPInternal(uint32_t vipGuid)
{
	if (VIPList.size() >= getMaxVIPEntries()) {
		return false;
	}

	return VIPList.insert(vipGuid).second;
}

// close container and its child containers
void Player::autoCloseContainers(const Container* container)
{
	std::vector<uint32_t> closeList;
	closeList.reserve(openContainers.size());
	for (const auto& it : openContainers) {
		auto openContainerRef = it.second.container.lock();
		Container* tmpContainer = openContainerRef.get();
		if (!tmpContainer) {
			closeList.push_back(it.first);
			continue;
		}

		while (tmpContainer) {
			if (tmpContainer->isRemoved() || tmpContainer == container) {
				closeList.push_back(it.first);
				break;
			}

			tmpContainer = dynamic_cast<Container*>(tmpContainer->getParent());
		}
	}

	for (uint32_t containerId : closeList) {
		closeContainer(static_cast<uint8_t>(containerId));
		if (client) {
			client->sendCloseContainer(static_cast<uint8_t>(containerId));
		}
	}
}

bool Player::hasCapacity(const Item* item, uint32_t count) const
{
	if (hasFlag(PlayerFlag_CannotPickupItem)) {
		return false;
	}

	if (hasFlag(PlayerFlag_HasInfiniteCapacity) || item->getTopParent() == this) {
		return true;
	}

	uint32_t itemWeight = item->getContainer() != nullptr ? item->getWeight() : item->getBaseWeight();
	if (item->isStackable()) {
		itemWeight *= count;
	}
	return itemWeight <= getFreeCapacity();
}

ReturnValue Player::queryAdd(int32_t index, const Thing& thing, uint32_t count, uint32_t flags, Creature*) const
{
	const Item* item = thing.getItem();
	if (item == nullptr) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	bool childIsOwner = hasBitSet(FLAG_CHILDISOWNER, flags);
	if (childIsOwner) {
		// a child container is querying the player, just check if enough capacity
		bool skipLimit = hasBitSet(FLAG_NOLIMIT, flags);
		if (skipLimit || hasCapacity(item, count)) {
			return RETURNVALUE_NOERROR;
		}
		return RETURNVALUE_NOTENOUGHCAPACITY;
	}

	if (!item->isPickupable()) {
		return RETURNVALUE_CANNOTPICKUP;
	}

	if (item->isStoreItem()) {
		return RETURNVALUE_ITEMCANNOTBEMOVEDTHERE;
	}

	ReturnValue ret = RETURNVALUE_NOERROR;

	const int32_t& slotPosition = item->getSlotPosition();
	if ((slotPosition & SLOTP_HEAD) || (slotPosition & SLOTP_NECKLACE) || (slotPosition & SLOTP_BACKPACK) ||
	    (slotPosition & SLOTP_ARMOR) || (slotPosition & SLOTP_LEGS) || (slotPosition & SLOTP_FEET) ||
	    (slotPosition & SLOTP_RING) || (slotPosition & SLOTP_AMMO)) {
		ret = RETURNVALUE_CANNOTBEDRESSED;
	} else if (slotPosition & SLOTP_TWO_HAND) {
		ret = RETURNVALUE_PUTTHISOBJECTINBOTHHANDS;
	} else if ((slotPosition & SLOTP_RIGHT) || (slotPosition & SLOTP_LEFT)) {
		if (!getBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS)) {
			ret = RETURNVALUE_CANNOTBEDRESSED;
		} else {
			ret = RETURNVALUE_PUTTHISOBJECTINYOURHAND;
		}
	}

	switch (index) {
		case CONST_SLOT_HEAD: {
			if (slotPosition & SLOTP_HEAD) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_NECKLACE: {
			if (slotPosition & SLOTP_NECKLACE) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_BACKPACK: {
			if (slotPosition & SLOTP_BACKPACK) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_ARMOR: {
			if (slotPosition & SLOTP_ARMOR) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_RIGHT: {
			if (slotPosition & SLOTP_RIGHT) {
				if (!getBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS)) {
					WeaponType_t type = item->getWeaponType();
					if (type == WEAPON_SHIELD || type == WEAPON_QUIVER) {
						const Item* leftItem = inventory[CONST_SLOT_LEFT].get();
						if (leftItem) {
							if ((leftItem->getSlotPosition() | slotPosition) & SLOTP_TWO_HAND) {
								if (leftItem->getWeaponType() == WEAPON_DISTANCE && item->getWeaponType() == WEAPON_QUIVER) {
									ret = RETURNVALUE_NOERROR;
								} else {
									ret = RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
								}
							} else {
								ret = RETURNVALUE_NOERROR;
							}
						} else {
							ret = RETURNVALUE_NOERROR;
						}
					} else if (isDualWieldWeapon(item) && getBoolean(ConfigManager::ALLOW_DUAL_WIELDING) &&
					           vocation->canDualWield()) {
						ret = RETURNVALUE_NOERROR;
					} else {
						ret = RETURNVALUE_CANNOTBEDRESSED;
					}
				} else if (slotPosition & SLOTP_TWO_HAND) {
					if (inventory[CONST_SLOT_LEFT] && inventory[CONST_SLOT_LEFT].get() != item) {
						ret = RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
					} else {
						ret = RETURNVALUE_NOERROR;
					}
				} else if (inventory[CONST_SLOT_LEFT]) {
					const Item* leftItem = inventory[CONST_SLOT_LEFT].get();
					WeaponType_t type = item->getWeaponType(), leftType = leftItem->getWeaponType();

					if (leftItem->getSlotPosition() & SLOTP_TWO_HAND) {
						if (leftType == WEAPON_DISTANCE && type == WEAPON_QUIVER) {
							ret = RETURNVALUE_NOERROR;
						} else {
							ret = RETURNVALUE_DROPTWOHANDEDITEM;
						}
					} else if (item == leftItem && count == item->getItemCount()) {
						ret = RETURNVALUE_NOERROR;
					} else if (leftType == WEAPON_SHIELD && type == WEAPON_SHIELD) {
						ret = RETURNVALUE_CANONLYUSEONESHIELD;
					} else if (leftType == WEAPON_NONE || type == WEAPON_NONE || leftType == WEAPON_SHIELD ||
					           leftType == WEAPON_AMMO || type == WEAPON_SHIELD || type == WEAPON_AMMO ||
					           type == WEAPON_QUIVER || leftType == WEAPON_QUIVER) {
						ret = RETURNVALUE_NOERROR;
					} else if (isDualWieldWeapon(item) && isDualWieldWeapon(leftItem) &&
					           getBoolean(ConfigManager::ALLOW_DUAL_WIELDING) &&
					           vocation->canDualWield()) {
						ret = RETURNVALUE_NOERROR;
					} else {
						ret = RETURNVALUE_CANONLYUSEONEWEAPON;
					}
				} else {
					ret = RETURNVALUE_NOERROR;
				}
			}
			break;
		}

		case CONST_SLOT_LEFT: {
			if (slotPosition & SLOTP_LEFT) {
				if (!getBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS)) {
					WeaponType_t type = item->getWeaponType();
					if (type == WEAPON_NONE || type == WEAPON_SHIELD || type == WEAPON_QUIVER) {
						ret = RETURNVALUE_CANNOTBEDRESSED;
					} else if (inventory[CONST_SLOT_RIGHT] && (slotPosition & SLOTP_TWO_HAND)) {
						const Item* rightItem = inventory[CONST_SLOT_RIGHT].get();
						if (rightItem->getWeaponType() == WEAPON_QUIVER && item->getWeaponType() == WEAPON_DISTANCE) {
							ret = RETURNVALUE_NOERROR;
						} else {
							ret = RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
						}
					} else {
						ret = RETURNVALUE_NOERROR;
					}
				} else if (slotPosition & SLOTP_TWO_HAND) {
					const Item* rightItem = inventory[CONST_SLOT_RIGHT].get();
					if (rightItem && rightItem != item && !isDistanceWeaponWithQuiverPair(item, rightItem)) {
						ret = RETURNVALUE_BOTHHANDSNEEDTOBEFREE;
					} else {
						ret = RETURNVALUE_NOERROR;
					}
				} else if (inventory[CONST_SLOT_RIGHT]) {
					const Item* rightItem = inventory[CONST_SLOT_RIGHT].get();
					WeaponType_t type = item->getWeaponType(), rightType = rightItem->getWeaponType();

					if (rightItem->getSlotPosition() & SLOTP_TWO_HAND) {
						ret = RETURNVALUE_DROPTWOHANDEDITEM;
					} else if (item == rightItem && count == item->getItemCount()) {
						ret = RETURNVALUE_NOERROR;
					} else if (rightType == WEAPON_SHIELD && type == WEAPON_SHIELD) {
						ret = RETURNVALUE_CANONLYUSEONESHIELD;
					} else if (rightType == WEAPON_NONE || type == WEAPON_NONE || rightType == WEAPON_SHIELD ||
					           rightType == WEAPON_AMMO || type == WEAPON_SHIELD || type == WEAPON_AMMO ||
					           type == WEAPON_QUIVER || rightType == WEAPON_QUIVER) {
						ret = RETURNVALUE_NOERROR;
					} else if (isDualWieldWeapon(item) && isDualWieldWeapon(rightItem) &&
					           getBoolean(ConfigManager::ALLOW_DUAL_WIELDING) &&
					           vocation->canDualWield()) {
						ret = RETURNVALUE_NOERROR;
					} else {
						ret = RETURNVALUE_CANONLYUSEONEWEAPON;
					}
				} else {
					ret = RETURNVALUE_NOERROR;
				}
			}
			break;
		}

		case CONST_SLOT_LEGS: {
			if (slotPosition & SLOTP_LEGS) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_FEET: {
			if (slotPosition & SLOTP_FEET) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_RING: {
			if (slotPosition & SLOTP_RING) {
				ret = RETURNVALUE_NOERROR;
			}
			break;
		}

		case CONST_SLOT_AMMO: {
			if ((slotPosition & SLOTP_AMMO) || getBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS)) {
				if (item->getWeaponType() == WEAPON_AMMO && getEquippedQuiver()) {
					ret = RETURNVALUE_CANNOTBEDRESSED;
				} else {
					ret = RETURNVALUE_NOERROR;
				}
			}
			break;
		}

		case CONST_SLOT_WHEREEVER:
		case -1:
			return RETURNVALUE_NOTENOUGHROOM;

		default:
			return RETURNVALUE_NOTPOSSIBLE;
	}

	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	// check if enough capacity
	if (!hasCapacity(item, count)) {
		return RETURNVALUE_NOTENOUGHCAPACITY;
	}

	ret = g_moveEvents->onPlayerEquip(const_cast<Player*>(this), const_cast<Item*>(item), static_cast<slots_t>(index),
	                                  true);
	if (ret != RETURNVALUE_NOERROR) {
		return ret;
	}

	// need an exchange with source? (destination item is swapped with currently moved item)
	const Item* inventoryItem = getInventoryItem(static_cast<slots_t>(index));
	if (inventoryItem && (!inventoryItem->isStackable() || inventoryItem->getID() != item->getID())) {
		if (!ConfigManager::getBoolean(ConfigManager::CLASSIC_EQUIPMENT_SLOTS)) {
			const Cylinder* cylinder = item->getTopParent();
			if (cylinder && (dynamic_cast<const DepotChest*>(cylinder) || dynamic_cast<const Player*>(cylinder))) {
				return RETURNVALUE_NEEDEXCHANGE;
			}
			return RETURNVALUE_NOTENOUGHROOM;	
		}

		return RETURNVALUE_NEEDEXCHANGE;
	}
	return ret;
}

ReturnValue Player::queryMaxCount(int32_t index, const Thing& thing, uint32_t count, uint32_t& maxQueryCount,
                                  uint32_t flags) const
{
	const Item* item = thing.getItem();
	if (item == nullptr) {
		maxQueryCount = 0;
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (index == INDEX_WHEREEVER) {
		const Item* activeTradeItem = tradeItem.lock().get();
		const Container* activeTradeContainer = activeTradeItem ? activeTradeItem->getContainer() : nullptr;
		auto isExcludedByTrade = [activeTradeItem, activeTradeContainer](const Item* candidate) {
			if (!activeTradeItem || !candidate) {
				return false;
			}
			return candidate == activeTradeItem ||
			       (activeTradeContainer && activeTradeContainer->isHoldingItem(candidate));
		};

		// Every caller only asks whether `count` fits: they compare the result with it or cap it to it. Stop as soon
		// as there is room for that many instead of scanning every nested container on each added item. When the
		// items do not fit nothing is skipped, so a partial result is still the exact room left.
		const uint32_t wanted = std::max<uint32_t>(count, 1);
		uint32_t n = 0;
		const uint32_t probeCount = item->isStackable()
		                                ? std::min<uint32_t>(std::max<uint32_t>(1, count), item->getStackSize())
		                                : 1;
		for (int32_t slotIndex = CONST_SLOT_FIRST; slotIndex <= CONST_SLOT_LAST && n < wanted; ++slotIndex) {
			Item* inventoryItem = inventory[slotIndex].get();
			if (inventoryItem) {
				if (inventoryItem == item || isExcludedByTrade(inventoryItem)) {
					continue;
				}
				if (Container* subContainer = inventoryItem->getContainer()) {
					if (subContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
						uint32_t queryCount = 0;
						subContainer->queryMaxCount(INDEX_WHEREEVER, *item, probeCount, queryCount, flags);
						if (activeTradeItem && activeTradeItem->getParent() == subContainer &&
						    activeTradeItem->isStackable() && activeTradeItem->equals(item) &&
						    activeTradeItem->getItemCount() < activeTradeItem->getStackSize()) {
							const uint32_t excludedRemainder =
							    activeTradeItem->getStackSize() - activeTradeItem->getItemCount();
							queryCount = queryCount > excludedRemainder ? queryCount - excludedRemainder : 0;
						}
						n += queryCount;

						// iterate through all items, including sub-containers (deep search)
						for (ContainerIterator it = subContainer->iterator(); it.hasNext() && n < wanted; it.advance()) {
							auto containerItem = *it;
							if (isExcludedByTrade(containerItem.get())) {
								continue;
							}
							if (Container* tmpContainer = containerItem->getContainer()) {
								if (tmpContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
									queryCount = 0;
									tmpContainer->queryMaxCount(INDEX_WHEREEVER, *item, probeCount, queryCount, flags);
									if (activeTradeItem && activeTradeItem->getParent() == tmpContainer &&
									    activeTradeItem->isStackable() && activeTradeItem->equals(item) &&
									    activeTradeItem->getItemCount() < activeTradeItem->getStackSize()) {
										const uint32_t excludedRemainder =
										    activeTradeItem->getStackSize() - activeTradeItem->getItemCount();
										queryCount = queryCount > excludedRemainder ? queryCount - excludedRemainder : 0;
									}
									n += queryCount;
								}
							}
						}
					}
				} else if (inventoryItem->isStackable() && item->equals(inventoryItem) &&
				           inventoryItem->getItemCount() < inventoryItem->getStackSize()) {
					uint32_t remainder = (inventoryItem->getStackSize() - inventoryItem->getItemCount());

					if (queryAdd(slotIndex, *item, remainder, flags) == RETURNVALUE_NOERROR) {
						n += remainder;
					}
				}
			} else if (queryAdd(slotIndex, *item, probeCount, flags) == RETURNVALUE_NOERROR) { // empty slot
				if (item->isStackable()) {
					n += item->getStackSize();
				} else {
					++n;
				}
			}
		}

		const uint32_t slotRoomCount = n;
		if (!hasBitSet(FLAG_NOLIMIT, flags)) {
			if (hasFlag(PlayerFlag_CannotPickupItem)) {
				n = 0;
			} else if (!hasFlag(PlayerFlag_HasInfiniteCapacity) && item->getTopParent() != this) {
				const uint32_t unitWeight =
				    item->getContainer() != nullptr ? item->getWeight() : item->getBaseWeight();
				if (unitWeight > 0) {
					const uint32_t capLimit = getFreeCapacity() / unitWeight;
					n = std::min(n, capLimit);
				}
			}
		}

		maxQueryCount = n;
		if (maxQueryCount < count) {
			if (slotRoomCount >= count) {
				return RETURNVALUE_NOTENOUGHCAPACITY;
			}
			return RETURNVALUE_NOTENOUGHROOM;
		}
		return RETURNVALUE_NOERROR;
	} else {
		const Item* destItem = nullptr;

		const Thing* destThing = getThing(index);
		if (destThing) {
			destItem = destThing->getItem();
		}

		if (destItem) {
			if (destItem->isStackable() && item->equals(destItem) && destItem->getItemCount() < 100) {
				maxQueryCount = 100 - destItem->getItemCount();
			} else {
				maxQueryCount = 0;
			}
		} else if (queryAdd(index, *item, count, flags) == RETURNVALUE_NOERROR) { // empty slot
			if (item->isStackable()) {
				maxQueryCount = 100;
			} else {
				maxQueryCount = 1;
			}

			return RETURNVALUE_NOERROR;
		}
	}

	if (maxQueryCount < count) {
		return RETURNVALUE_NOTENOUGHROOM;
	}
	return RETURNVALUE_NOERROR;
}

ReturnValue Player::queryRemove(const Thing& thing, uint32_t count, uint32_t flags, Creature* /*= nullptr*/) const
{
	int32_t index = getThingIndex(&thing);
	if (index == -1) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	const Item* item = thing.getItem();
	if (item == nullptr) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (count == 0 || (item->isStackable() && count > item->getItemCount())) {
		return RETURNVALUE_NOTPOSSIBLE;
	}

	if (!item->isMoveable() && !hasBitSet(FLAG_IGNORENOTMOVEABLE, flags)) {
		return RETURNVALUE_NOTMOVEABLE;
	}

	return RETURNVALUE_NOERROR;
}

Cylinder* Player::queryDestination(int32_t& index, const Thing& thing, Item** destItem, uint32_t& flags,
                                   uint32_t destinationInstanceId)
{
	if (index == 0 /*drop to capacity window*/ || index == INDEX_WHEREEVER) {
		*destItem = nullptr;

		const Item* item = thing.getItem();
		if (item == nullptr) {
			return this;
		}

		bool autoStack = !((flags & FLAG_IGNOREAUTOSTACK) == FLAG_IGNOREAUTOSTACK);
		bool isStackable = item->isStackable();

		std::vector<Container*> containers;

		for (uint32_t slotIndex = CONST_SLOT_FIRST; slotIndex <= CONST_SLOT_LAST; ++slotIndex) {
			Item* inventoryItem = inventory[slotIndex].get();
			if (inventoryItem) {
			if (inventoryItem == tradeItem.lock().get()) {
					continue;
				}

				if (inventoryItem == item) {
					continue;
				}

				if (autoStack && isStackable) {
					// try find an already existing item to stack with
					if (queryAdd(slotIndex, *item, item->getItemCount(), 0) == RETURNVALUE_NOERROR) {
						if (inventoryItem->getInstanceID() == destinationInstanceId &&
						    inventoryItem->equalsIgnoringInstance(item) &&
						    inventoryItem->getItemCount() < inventoryItem->getStackSize()) {
							index = slotIndex;
							*destItem = inventoryItem;
							return this;
						}
					}

					if (Container* subContainer = inventoryItem->getContainer()) {
						if (subContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
							containers.push_back(subContainer);
						}
					}
				} else if (Container* subContainer = inventoryItem->getContainer()) {
					if (subContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
						containers.push_back(subContainer);
					}
				}
			} else if (queryAdd(slotIndex, *item, item->getItemCount(), flags) == RETURNVALUE_NOERROR) { // empty slot
				index = slotIndex;
				*destItem = nullptr;
				return this;
			}
		}

		size_t i = 0;
		while (i < containers.size()) {
			Container* tmpContainer = containers[i++];
			if (!autoStack || !isStackable) {
				// we need to find first empty container as fast as we can for non-stackable items
				uint32_t n = tmpContainer->capacity() -
				             std::min(tmpContainer->capacity(), static_cast<uint32_t>(tmpContainer->size()));
				while (n) {
					if (tmpContainer->queryAdd(tmpContainer->capacity() - n, *item, item->getItemCount(), flags) ==
					    RETURNVALUE_NOERROR) {
						index = tmpContainer->capacity() - n;
						*destItem = nullptr;
						return tmpContainer;
					}

					--n;
				}

				for (const auto& tmpContainerItem : tmpContainer->getItemList()) {
					if (tmpContainerItem.get() == tradeItem.lock().get()) {
						continue;
					}
					if (Container* subContainer = tmpContainerItem->getContainer()) {
						if (subContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
							containers.push_back(subContainer);
						}
					}
				}

				continue;
			}

			uint32_t n = 0;

			for (const auto& tmpItem : tmpContainer->getItemList()) {
				const uint32_t slotIndex = n++;
				if (tmpItem.get() == tradeItem.lock().get()) {
					continue;
				}

				if (tmpItem.get() == item) {
					continue;
				}

				// try find an already existing item to stack with
				if (tmpItem->getInstanceID() == destinationInstanceId && tmpItem->equalsIgnoringInstance(item) &&
				    tmpItem->getItemCount() < tmpItem->getStackSize()) {
					index = slotIndex;
					*destItem = tmpItem.get();
					return tmpContainer;
				}

				if (Container* subContainer = tmpItem->getContainer()) {
					if (subContainer->getWeaponType() != WEAPON_QUIVER || item->getWeaponType() == WEAPON_AMMO) {
						containers.push_back(subContainer);
					}
				}
			}

			if (n < tmpContainer->capacity() &&
			    tmpContainer->queryAdd(n, *item, item->getItemCount(), flags) == RETURNVALUE_NOERROR) {
				index = n;
				*destItem = nullptr;
				return tmpContainer;
			}
		}

		return this;
	}

	Thing* destThing = getThing(index);
	if (destThing) {
		*destItem = destThing->getItem();
	}

	Cylinder* subCylinder = dynamic_cast<Cylinder*>(destThing);
	if (subCylinder) {
		index = INDEX_WHEREEVER;
		*destItem = nullptr;
		return subCylinder;
	}
	return this;
}

void Player::addThing(int32_t index, Thing* thing)
{
	if (index < CONST_SLOT_FIRST || index > CONST_SLOT_LAST) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	Item* item = thing->getItem();
	if (!item) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	auto itemRef = getSharedItem(item);
	if (!itemRef) {
		logSharedItemLockFailure("Player::addThing", item);
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	item->setParent(this);
	inventory[index] = std::move(itemRef);

	// send to client
	sendInventoryItem(static_cast<slots_t>(index), item);
	scheduleAstraPlayerInventorySnapshot();
}

void Player::updateThing(Thing* thing, ItemId itemId, uint32_t count)
{
	int32_t index = getThingIndex(thing);
	if (index == -1) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	Item* item = thing->getItem();
	if (!item) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	item->setID(itemId);
	item->setSubType(static_cast<uint16_t>(count));

	// send to client
	sendInventoryItem(static_cast<slots_t>(index), item);

	// event methods
	onUpdateInventoryItem(item, item);
	scheduleAstraPlayerInventorySnapshot();
}

void Player::refreshThing(Thing* thing)
{
	Item* item = thing ? thing->getItem() : nullptr;
	if (!item) {
		return;
	}

	const int32_t index = getThingIndex(thing);
	if (index == -1) {
		return;
	}

	sendInventoryItem(static_cast<slots_t>(index), item);
	onUpdateInventoryItem(item, item);
	scheduleAstraPlayerInventorySnapshot();
}

void Player::replaceThing(uint32_t index, Thing* thing)
{
	if (index > CONST_SLOT_LAST) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	std::shared_ptr<Item> oldItemRef = inventory[index];
	Item* oldItem = oldItemRef.get();
	if (!oldItem) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	Item* item = thing->getItem();
	if (!item) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	auto itemRef = getSharedItem(item);
	if (!itemRef) {
		logSharedItemLockFailure("Player::replaceThing", item);
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	// send to client
	sendInventoryItem(static_cast<slots_t>(index), item);

	// event methods
	onUpdateInventoryItem(oldItem, item);

	item->setParent(this);

	inventory[index] = std::move(itemRef);
	if (oldItem != item) {
		oldItem->setParent(nullptr);
	}
	scheduleAstraPlayerInventorySnapshot();
}

void Player::removeThing(Thing* thing, uint32_t count)
{
	Item* item = thing->getItem();
	if (!item) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	int32_t index = getThingIndex(thing);
	if (index == -1) {
		return /*RETURNVALUE_NOTPOSSIBLE*/;
	}

	if (item->isStackable()) {
		if (count == item->getItemCount()) {
			// send change to client
			sendInventoryItem(static_cast<slots_t>(index), nullptr);

			// event methods
			onRemoveInventoryItem(item);

			item->setParent(nullptr);
			inventory[index].reset();
			scheduleAstraPlayerInventorySnapshot();
		} else {
			uint8_t newCount = static_cast<uint8_t>(std::max<int32_t>(0, item->getItemCount() - count));
			item->setItemCount(newCount);

			// send change to client
			sendInventoryItem(static_cast<slots_t>(index), item);

			// event methods
			onUpdateInventoryItem(item, item);
			scheduleAstraPlayerInventorySnapshot();
		}
	} else {
		// send change to client
		sendInventoryItem(static_cast<slots_t>(index), nullptr);

		// event methods
		onRemoveInventoryItem(item);

		item->setParent(nullptr);
		inventory[index].reset();
		scheduleAstraPlayerInventorySnapshot();
	}
}

int32_t Player::getThingIndex(const Thing* thing) const
{
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		if (inventory[i].get() == thing) {
			return i;
		}
	}
	return -1;
}

size_t Player::getFirstIndex() const { return CONST_SLOT_FIRST; }

size_t Player::getLastIndex() const { return CONST_SLOT_LAST + 1; }

uint32_t Player::getItemTypeCount(ItemId itemId, int32_t subType /*= -1*/, bool ignoreEquipped /*= false*/) const
{
	uint32_t count = 0;
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		Item* item = inventory[i].get();
		if (!item) {
			continue;
		}

		if (!ignoreEquipped && item->getID() == itemId) {
			count += Item::countByType(item, subType);
		}

		if (Container* container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				auto containerItem = *it;
				if (containerItem->getID() == itemId) {
					count += Item::countByType(containerItem.get(), subType);
				}
			}
		}
	}
	return count;
}

bool Player::removeItemOfType(ItemId itemId, uint32_t amount, int32_t subType, bool ignoreEquipped /* = false*/) const
{
	if (amount == 0) {
		return true;
	}

	std::vector<std::shared_ptr<Item>> itemList;

	uint32_t count = 0;
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		Item* item = inventory[i].get();
		if (!item) {
			continue;
		}

		if (!ignoreEquipped && item->getID() == itemId) {
			uint32_t itemCount = Item::countByType(item, subType);
			if (itemCount == 0) {
				continue;
			}

			itemList.push_back(inventory[i]);

			count += itemCount;
			if (count >= amount) {
				g_game.internalRemoveItems(std::move(itemList), amount, Item::items[itemId].stackable);
				return true;
			}
		} else if (Container* container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				auto containerItemRef = *it;
				Item* containerItem = containerItemRef.get();
				if (containerItem->getID() == itemId) {
					uint32_t itemCount = Item::countByType(containerItem, subType);
					if (itemCount == 0) {
						continue;
					}

					itemList.push_back(containerItemRef);

					count += itemCount;
					if (count >= amount) {
						g_game.internalRemoveItems(std::move(itemList), amount, Item::items[itemId].stackable);
						return true;
					}
				}
			}
		}
	}
	return false;
}

std::unordered_map<uint32_t, uint32_t>& Player::getAllItemTypeCount(std::unordered_map<uint32_t, uint32_t>& countMap) const
{
	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; i++) {
		Item* item = inventory[i].get();
		if (!item) {
			continue;
		}

		countMap[item->getID()] += Item::countByType(item, -1);

		if (Container* container = item->getContainer()) {
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				auto containerItem = *it;
				countMap[containerItem->getID()] += Item::countByType(containerItem.get(), -1);
			}
		}
	}
	return countMap;
}

Thing* Player::getThing(size_t index) const
{
	if (index >= CONST_SLOT_FIRST && index <= CONST_SLOT_LAST) {
		return inventory[index].get();
	}
	return nullptr;
}

void Player::postAddNotification(Thing* thing, const Cylinder* oldParent, int32_t index,
                                 cylinderlink_t link /*= LINK_OWNER*/)
{
	// IOLoginData builds the inventory in a worker thread. The item is already
	// attached by internalAddThing(), but every notification side effect below
	// must wait until the player is placed on the dispatcher thread.
	if (isLoading()) {
		return;
	}

	if (link == LINK_OWNER) {
		// calling movement scripts
		if (g_moveEvents) {
			g_moveEvents->onPlayerEquip(this, thing->getItem(), static_cast<slots_t>(index), false);
		}
		if (isInventorySlot(static_cast<slots_t>(index))) {
			Item* item = thing->getItem();
			if (item && item->hasImbuements()) {
				addItemImbuements(thing->getItem(), static_cast<slots_t>(index));
			}
		}
		if (g_events) {
			g_events->eventPlayerOnUpdateInventory(this, thing->getItem(), static_cast<slots_t>(index), true);
		}
	}

	bool requireListUpdate = false;

	if (link == LINK_OWNER || link == LINK_TOPPARENT) {
		const Item* i = (oldParent ? oldParent->getItem() : nullptr);

		// Check if we owned the old container too, so we don't need to do anything,
		// as the list was updated in postRemoveNotification
		assert(i ? i->getContainer() != nullptr : true);

		if (i) {
			requireListUpdate = static_cast<const Container*>(i)->getHoldingPlayer() != this;
		} else {
			requireListUpdate = oldParent != this;
		}

		updateInventoryWeight();
		updateItemsLight();
		sendStats();
	}

	if (const Item* item = thing->getItem()) {
		if (const Container* container = item->getContainer()) {
			onSendContainer(container);
		}

		if (!shopOwner.expired() && requireListUpdate) {
			updateSaleShopList(item);
		}
	} else if (const Creature* creature = thing->getCreature()) {
		if (creature == this) {
			// check containers
			std::vector<ContainerPtr> containers;

			for (const auto& it : openContainers) {
				auto container = it.second.container.lock();
				if (!container) {
					continue;
				}
				if (!container->getPosition().isInRange(getPosition(), 1, 1, 0)) {
					containers.push_back(container);
				}
			}

			for (const auto& container : containers) {
				autoCloseContainers(container.get());
			}
		}
	}
}

void Player::postRemoveNotification(Thing* thing, const Cylinder* newParent, int32_t index,
                                    cylinderlink_t link /*= LINK_OWNER*/)
{
	if (link == LINK_OWNER) {
		// calling movement scripts
		if (g_moveEvents) {
			g_moveEvents->onPlayerDeEquip(this, thing->getItem(), static_cast<slots_t>(index));
		}
		if (isInventorySlot(static_cast<slots_t>(index))) {
			Item* item = thing->getItem();
			if (item && item->hasImbuements()) {
				removeItemImbuements(thing->getItem(), static_cast<slots_t>(index));
			}
		}
		if (g_events) {
			g_events->eventPlayerOnUpdateInventory(this, thing->getItem(), static_cast<slots_t>(index), false);
		}
	}

	bool requireListUpdate = false;

	if (link == LINK_OWNER || link == LINK_TOPPARENT) {
		const Item* i = (newParent ? newParent->getItem() : nullptr);

		// Check if we owned the old container too, so we don't need to do anything,
		// as the list was updated in postRemoveNotification
		assert(i ? i->getContainer() != nullptr : true);

		if (i) {
			requireListUpdate = static_cast<const Container*>(i)->getHoldingPlayer() != this;
		} else {
			requireListUpdate = newParent != this;
		}

		updateInventoryWeight();
		updateItemsLight();
		sendStats();
	}

	if (const Item* item = thing->getItem()) {
		if (const Container* container = item->getContainer()) {
			if (container->isRemoved() || !getPosition().isInRange(container->getPosition(), 1, 1, 0)) {
				autoCloseContainers(container);
			} else if (container->getTopParent() == this) {
				onSendContainer(container);
			} else if (const Container* topContainer = dynamic_cast<const Container*>(container->getTopParent())) {
				if (const DepotChest* depotChest = dynamic_cast<const DepotChest*>(topContainer)) {
					bool isOwner = false;

					for (const auto& it : depotChests) {
						if (it.second.get() == depotChest) {
							isOwner = true;
							onSendContainer(container);
						}
					}

					if (!isOwner) {
						autoCloseContainers(container);
					}
				} else {
					onSendContainer(container);
				}
			} else {
				autoCloseContainers(container);
			}
		}

		if (!shopOwner.expired() && requireListUpdate) {
			updateSaleShopList(item);
		}
	}
}

bool Player::updateSaleShopList(const Item* item)
{
	ItemId itemId = item->getID();
	bool isCurrency = false;
	for (const auto& it : Item::items.currencyItems) {
		if (it.second == itemId) {
			isCurrency = true;
			break;
		}
	}

	if (!isCurrency) {
		auto it = std::find_if(shopItemList.begin(), shopItemList.end(), [itemId](const ShopInfo& shopInfo) {
			return shopInfo.itemId == itemId && shopInfo.sellPrice != 0;
		});
		if (it == shopItemList.end()) {
			const Container* container = item->getContainer();
			if (!container) {
				return false;
			}

			const auto& items = container->getItemList();
			return std::any_of(items.begin(), items.end(),
			                   [this](const std::shared_ptr<Item>& containerItem) { return updateSaleShopList(containerItem.get()); });
		}
	}

	scheduleSaleItemList();
	return true;
}

void Player::sendSaleItemList()
{
	// This list already has the current state, a pending update would only repeat it.
	saleItemListScheduled = false;
	if (client) {
		client->sendSaleItemList(shopItemList);
	}
}

// Trading or looting many items changes the sale list once per item, and each list counts the whole inventory. Only
// the last one matters, so send a single list after the current task.
void Player::scheduleSaleItemList()
{
	if (!client || saleItemListScheduled) {
		return;
	}

	saleItemListScheduled = true;
	g_dispatcher.addTask([playerId = getID()]() {
		if (auto player = g_game.getPlayerByID(playerId)) {
			player->flushSaleItemList();
		}
	});
}

void Player::flushSaleItemList()
{
	// Not scheduled anymore: the list was sent meanwhile, or the shop was closed or replaced.
	if (!saleItemListScheduled) {
		return;
	}

	saleItemListScheduled = false;
	if (!shopOwner.expired()) {
		sendSaleItemList();
	}
}

bool Player::hasShopItem(uint32_t itemId, uint8_t subType) const
{
	const ItemType& itemType = Item::items[itemId];
	return std::any_of(shopItemList.begin(), shopItemList.end(), [&](const ShopInfo& shopInfo) {
		return shopInfo.itemId == itemId &&
		       (!itemType.isFluidContainer() || shopInfo.subType == subType);
	});
}

bool Player::hasShopItemForSale(uint32_t itemId, uint8_t subType) const
{
	const ItemType& itemType = Item::items[itemId];
	return std::any_of(shopItemList.begin(), shopItemList.end(), [&](const ShopInfo& shopInfo) {
		return shopInfo.itemId == itemId && shopInfo.buyPrice > 0 &&
		       (!itemType.isFluidContainer() || shopInfo.subType == subType);
	});
}

void Player::internalAddThing(Thing* thing) { internalAddThing(0, thing); }

void Player::internalAddThing(uint32_t index, Thing* thing)
{
	Item* item = thing->getItem();
	if (!item) {
		return;
	}

	// index == 0 means we should equip this item at the most appropriate slot (no action required here)
	if (index > CONST_SLOT_WHEREEVER && index <= CONST_SLOT_LAST) {
		if (inventory[index]) {
			return;
		}

		auto itemRef = getSharedItem(item);
		if (!itemRef) {
			logSharedItemLockFailure("Player::internalAddThing", item);
			return;
		}

		inventory[index] = std::move(itemRef);
		item->setParent(this);
	}
}

bool Player::setFollowCreature(Creature* creature)
{
	if (!Creature::setFollowCreature(creature)) {
		setFollowCreature(nullptr);
		setAttackedCreature(nullptr);

		sendCancelMessage(RETURNVALUE_THEREISNOWAY);
		sendCancelTarget();
		stopWalk();
		return false;
	}
	return true;
}

bool Player::setAttackedCreature(Creature* creature)
{
	if (!Creature::setAttackedCreature(creature)) {
		sendCancelTarget();
		// Stop stamina trainer regeneration if we stop attacking
		staminaTrainerActive = false;
		return false;
	}

	if (isChasingEnabled() && creature) {
		auto follow = followCreature.lock();
		if (follow.get() != creature) {
			// chase opponent
			setFollowCreature(creature);
		}
	} else if (!followCreature.expired()) {
		setFollowCreature(nullptr);
	}

	if (creature) {
		g_dispatcher.addTask([id = getID()]() { g_game.checkCreatureAttack(id); });
	} else {
		// Stop stamina trainer regeneration if we stop attacking
		staminaTrainerActive = false;
	}
	return true;
}

void Player::goToFollowCreature()
{
	if (!walkTask) {
		if ((OTSYS_TIME() - lastFailedFollow) < 2000) {
			return;
		}

		Creature::goToFollowCreature();

		if (!followCreature.expired() && !hasFollowPath) {
			lastFailedFollow = OTSYS_TIME();
		}
	}
}

void Player::getPathSearchParams(const Creature* creature, FindPathParams& fpp) const
{
	Creature::getPathSearchParams(creature, fpp);
	fpp.fullPathSearch = true;
}

void Player::doAttacking(uint32_t)
{
	if (lastAttack == 0) {
		lastAttack = OTSYS_TIME() - getAttackSpeed() - 1;
	}

	if (hasCondition(CONDITION_PACIFIED)) {
		return;
	}

	if ((OTSYS_TIME() - lastAttack) >= getAttackSpeed()) {
		bool result = false;

		Item* tool = getWeapon();
		const Weapon* weapon = g_weapons->getWeapon(tool);
		uint32_t delay = getAttackSpeed();
		bool classicSpeed = getBoolean(ConfigManager::CLASSIC_ATTACK_SPEED);
		bool allowAutoAttackWithoutExhaustion = getBoolean(ConfigManager::ALLOW_AUTO_ATTACK_WITHOUT_EXHAUSTION);

		auto ac = attackedCreature.lock();
		if (weapon) {
			if (!weapon->interruptSwing()) {
				result = weapon->useWeapon(this, tool, ac.get());
			} else if (!classicSpeed && !allowAutoAttackWithoutExhaustion && !canDoAction()) {
				delay = getNextActionTime();
			} else {
				result = weapon->useWeapon(this, tool, ac.get());
			}
		} else {
			result = Weapon::useFist(this, ac.get());
		}

		auto task = createSchedulerTask(std::max<uint32_t>(MIN_TASK_INTERVAL, delay),
		                                          [id = getID()]() { g_game.checkCreatureAttack(id); });

		if (!classicSpeed && !allowAutoAttackWithoutExhaustion) {
			setNextActionTask(std::move(task), false);
		} else {
			g_scheduler.addEvent(std::move(task));
		}

		if (result) {
			lastAttack = OTSYS_TIME();
		}
	}
}

void Player::maintainAttackFlow()
{
	if (!attackedCreature.expired() && !hasCondition(CONDITION_PACIFIED)) {
		bool allowAutoAttackWithoutExhaustion = getBoolean(ConfigManager::ALLOW_AUTO_ATTACK_WITHOUT_EXHAUSTION);
		if (!canDoAction() && !allowAutoAttackWithoutExhaustion) {
			return;
		}

		if ((OTSYS_TIME() - lastAttack) >= getAttackSpeed()) {
			lastAttack = OTSYS_TIME() - getAttackSpeed() + 100;

			auto task = createSchedulerTask(100, [id = getID()]() { g_game.checkCreatureAttack(id); });
			bool classicSpeed = getBoolean(ConfigManager::CLASSIC_ATTACK_SPEED);

			if (!classicSpeed && !allowAutoAttackWithoutExhaustion) {
				setNextActionTask(std::move(task), false);
			} else {
				g_scheduler.addEvent(std::move(task));
			}
		}
	}
}

uint64_t Player::getGainedExperience(const std::shared_ptr<Creature>& attacker) const
{
	return getGainedExperience(attacker, getDamageRatio(attacker));
}

uint64_t Player::getGainedExperience(const std::shared_ptr<Creature>& attacker, double damageRatio) const
{
	if (getBoolean(ConfigManager::EXPERIENCE_FROM_PLAYERS)) {
		Player* attackerPlayer = attacker ? attacker->getPlayer() : nullptr;
		if (attackerPlayer && attacker.get() != this && skillLoss &&
		    std::abs(static_cast<int64_t>(attackerPlayer->getLevel() - level)) <=
		        getInteger(ConfigManager::EXP_FROM_PLAYERS_LEVEL_RANGE)) {
			return std::max<uint64_t>(0, std::floor(getLostExperience() * damageRatio * 0.75));
		}
	}
	return 0;
}

void Player::onFollowCreature(const Creature* creature)
{
	if (!creature) {
		stopWalk();
	}
}

void Player::setChaseMode(bool mode)
{
	bool prevChaseMode = chaseMode;
	chaseMode = mode;

	if (prevChaseMode != chaseMode) {
		if (chaseMode) {
			auto follow = followCreature.lock();
			auto attacked = attackedCreature.lock();
			if (!follow && attacked) {
				// chase opponent
				setFollowCreature(attacked.get());
			}
		} else if (!attackedCreature.expired()) {
			setFollowCreature(nullptr);
			cancelNextWalk = true;
		}
	}
}

void Player::setFightMode(fightMode_t stance, bool chase, bool secure)
{
	fightMode = stance;
	chaseMode = chase;
	secureMode = secure;

	g_events->eventPlayerOnFightModeChanged(this, fightMode, chaseMode, secureMode);
}

void Player::onWalkAborted()
{
	setNextWalkActionTask(nullptr);
	sendCancelWalk();
}

void Player::onWalkComplete()
{
	if (walkTask) {
		walkTaskEvent = g_scheduler.addEvent(std::move(walkTask));
	}
}

bool Player::shouldScheduleWalkCompletion() const { return walkTask != nullptr; }

void Player::stopWalk() { cancelNextWalk = true; }

LightInfo Player::getCreatureLight() const
{
	if (internalLight.level > itemsLight.level) {
		return internalLight;
	}
	return itemsLight;
}

int32_t Player::getStepSpeed() const
{
	if (group && group->access) {
		return ConfigManager::getInteger(ConfigManager::MAX_GOD_SPEED);
	}

	const int32_t minSpeed = ConfigManager::getInteger(ConfigManager::PLAYER_MIN_SPEED);
	const int32_t maxSpeed = ConfigManager::getInteger(ConfigManager::PLAYER_MAX_SPEED);
	return std::max<int32_t>(minSpeed, std::min<int32_t>(maxSpeed, getSpeed()));
}

void Player::updateBaseSpeed()
{
	if (!hasFlag(PlayerFlag_SetMaxSpeed)) {
		const int32_t speedPerLevel = ConfigManager::getInteger(ConfigManager::PLAYER_SPEED_PER_LEVEL);
		baseSpeed = vocation->getBaseSpeed() + (speedPerLevel * (level - 1));
	} else {
		baseSpeed = ConfigManager::getInteger(ConfigManager::PLAYER_MAX_SPEED);
	}
}

void Player::updateItemsLight(bool internal /*=false*/)
{
	LightInfo maxLight;

	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		Item* item = inventory[i].get();
		if (item) {
			LightInfo curLight = item->getLightInfo();

			if (curLight.level > maxLight.level) {
				maxLight = std::move(curLight);
			}
		}
	}

	if (itemsLight.level != maxLight.level || itemsLight.color != maxLight.color) {
		itemsLight = maxLight;

		if (!internal) {
			g_game.changeLight(this);
		}
	}
}

void Player::onAddCondition(ConditionType_t type)
{
	Creature::onAddCondition(type);
	sendIcons();
}

void Player::onAddCombatCondition(ConditionType_t type)
{
	switch (type) {
		case CONDITION_POISON:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are poisoned.");
			break;

		case CONDITION_DROWN:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are drowning.");
			break;

		case CONDITION_PARALYZE:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are paralyzed.");
			break;

		case CONDITION_ROOTED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are rooted.");
			break;

		case CONDITION_FEARED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are feared.");
			break;

		case CONDITION_DRUNK:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are drunk.");
			break;

		case CONDITION_CURSED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are cursed.");
			break;

		case CONDITION_AGONY:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are agonyed.");
			break;

		case CONDITION_FREEZING:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are freezing.");
			break;

		case CONDITION_DAZZLED:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are dazzled.");
			break;

		case CONDITION_BLEEDING:
			sendTextMessage(MESSAGE_STATUS_DEFAULT, "You are bleeding.");
			break;

		default:
			break;
	}
}

void Player::onEndCondition(ConditionType_t type)
{
	Creature::onEndCondition(type);

	if (type == CONDITION_INFIGHT) {
		onIdleStatus();
		pzLocked = false;
		clearAttacked();
		clearAttackedBy();

		updateSkullAfterPzLockEnded();
	}

	sendIcons();
	if (type == CONDITION_REGENERATION) {
		sendStats();
	}
}

void Player::onCombatRemoveCondition(const Condition_ptr& condition)
{
	// Creature::onCombatRemoveCondition(condition);
	if (condition->getId() > 0) {
		// Means the condition is from an item, id == slot
		if (g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED) {
			Item* item = getInventoryItem(static_cast<slots_t>(condition->getId()));
			if (item) {
				// 25% chance to destroy the item
				if (25 >= uniform_random(1, 100)) {
					g_game.internalRemoveItem(item);
				}
			}
		}
	} else {
		if (!canDoAction()) {
			const uint32_t delay = getNextActionTime();
			const int32_t ticks = delay - (delay % EVENT_CREATURE_THINK_INTERVAL);
			if (ticks < 0) {
				removeCondition(condition);
			} else {
				condition->setTicks(ticks);
			}
		} else {
			removeCondition(condition);
		}
	}
}

void Player::onAttackedCreature(const std::shared_ptr<Creature>& target, bool addFightTicks /* = true */)
{
	Creature::onAttackedCreature(target);

	// Check if attacking a Trainer for stamina regeneration
	if (ConfigManager::getBoolean(ConfigManager::STAMINA_TRAINER) && target && isTrainerTarget(target.get())) {
		staminaTrainerDelayMs = ConfigManager::getInteger(ConfigManager::STAMINA_TRAINER_DELAY) * 60 * 1000;
		staminaTrainerActive = true;
		staminaTrainerTicks = 0;
	}

	if (!target) {
		return;
	}

	if (target->getZone() == ZONE_PVP) {
		return;
	}

	if (target.get() == this) {
		if (addFightTicks) {
			addInFightTicks();
		}
		return;
	}

	if (hasFlag(PlayerFlag_NotGainInFight)) {
		return;
	}

	Player* targetPlayer = target->getPlayer();
	if (targetPlayer && !isPartner(targetPlayer) && !isGuildMate(targetPlayer)) {
		if (!pzLocked && g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED) {
			pzLocked = true;
			sendIcons();
		}

		targetPlayer->addInFightTicks();

		if (getSkull() == SKULL_NONE && getSkullClient(targetPlayer) == SKULL_YELLOW) {
			addAttacked(targetPlayer);
			targetPlayer->sendCreatureSkull(this);
		} else {
			if (!targetPlayer->hasAttacked(this) ||
			    !ConfigManager::getBoolean(ConfigManager::PZLOCK_SKULL_ATTACKER)) {
				if (!pzLocked && g_game.getWorldType() != WORLD_TYPE_PVP_ENFORCED) {
					pzLocked = true;
					sendIcons();
				}

				if (!Combat::isInPvpZone(this, targetPlayer) && !isInWar(targetPlayer)) {
					addAttacked(targetPlayer);

					if (targetPlayer->getSkull() == SKULL_NONE && getSkull() == SKULL_NONE &&
					    !canTakeRevenge(targetPlayer)) {
						setSkull(SKULL_WHITE);
					}

					if (getSkull() == SKULL_NONE) {
						targetPlayer->sendCreatureSkull(this);
					}
				}
			}
		}
	}

	if (addFightTicks) {
		addInFightTicks();
	}
}

void Player::onAttacked()
{
	Creature::onAttacked();

	addInFightTicks();
}

void Player::onIdleStatus()
{
	Creature::onIdleStatus();

	if (auto p = party.lock()) {
		p->clearPlayerPoints(this);
	}
}

void Player::onPlacedCreature()
{
	if (g_game.isMultiWorldEnabled()) {
		// Account storages are shared by every world: pick up what the others saved.
		g_game.reloadAccountStorageValues(getAccount());
	}

	g_unjustifiedKills.updateKillerName(guid, getName());

	// scripting event - onLogin
	if (!g_creatureEvents->playerLogin(this)) {
		kickPlayer(true);
	}
}

void Player::onAttackedCreatureDrainHealth(const std::shared_ptr<Creature>& target, int32_t points)
{
	Creature::onAttackedCreatureDrainHealth(target, points);

	if (target) {
		if (auto p = party.lock(); p && !Combat::isPlayerCombat(target.get())) {
			Monster* tmpMonster = target->getMonster();
			if (tmpMonster && tmpMonster->isHostile()) {
				// We have fulfilled a requirement for shared experience
				p->updatePlayerTicks(this, points);
			}
		}
	}
}

void Player::onTargetCreatureGainHealth(const std::shared_ptr<Creature>& target, int32_t points)
{
	if (target && !party.expired()) {
		Player* tmpPlayer = nullptr;

		if (target->getPlayer()) {
			tmpPlayer = target->getPlayer();
		} else if (auto targetMaster = target->getMaster()) {
			if (Player* targetMasterPlayer = targetMaster->getPlayer()) {
				tmpPlayer = targetMasterPlayer;
			}
		}

		if (isPartner(tmpPlayer)) {
			party.lock()->updatePlayerTicks(this, points);
		}
	}
}

bool Player::onKilledCreature(const std::shared_ptr<Creature>& target, bool lastHit /* = true*/)
{
	bool unjustified = false;

	if (hasFlag(PlayerFlag_NotGenerateLoot)) {
		target->setDropLoot(false);
	}

	Creature::onKilledCreature(target, lastHit);

	Player* targetPlayer = target->getPlayer();
	if (!targetPlayer) {
		return false;
	}

	if (targetPlayer->getZone() == ZONE_PVP) {
		targetPlayer->setDropLoot(false);
		targetPlayer->setSkillLoss(false);
	} else if (!hasFlag(PlayerFlag_NotGainInFight) && !isPartner(targetPlayer)) {
		// The last hit and the most damage may be from the same player, through its summons.
		const bool firstJudgement = targetPlayer->judgedKillers.insert(guid).second;
		const bool avenged = firstJudgement && takeRevenge(targetPlayer);
		if (!Combat::isInPvpZone(this, targetPlayer) && hasAttacked(targetPlayer) && !targetPlayer->hasAttacked(this) &&
		    !isGuildMate(targetPlayer) && targetPlayer != this) {
			if (!avenged && targetPlayer->getSkull() == SKULL_NONE && !isInWar(targetPlayer) && firstJudgement) {
				unjustified = true;
				addUnjustifiedDead(targetPlayer);
			}

			if (lastHit && hasCondition(CONDITION_INFIGHT)) {
				addInFightTicks(true);
				sendIcons();
			}
		}
	}

	// Register guild war kill
	if (lastHit && isInWar(targetPlayer)) {
		IOGuild::registerGuildWarKill(this, targetPlayer);
	}

	return unjustified;
}

void Player::gainExperience(uint64_t gainExp, const std::shared_ptr<Creature>& source)
{
	if (hasFlag(PlayerFlag_NotGainExperience) || gainExp == 0 || staminaMinutes == 0) {
		return;
	}

	addExperience(source, gainExp, true);
}

void Player::onGainExperience(uint64_t gainExp, const std::shared_ptr<Creature>& target)
{
	if (hasFlag(PlayerFlag_NotGainExperience)) {
		return;
	}

	if (auto p = party.lock(); target && !target->getPlayer() && p && p->isSharedExperienceActive() &&
	    p->isSharedExperienceEnabled()) {
		p->shareExperience(gainExp, target);
		// We will get a share of the experience through the sharing mechanism
		return;
	}

	Creature::onGainExperience(gainExp, target);
	gainExperience(gainExp, target);
}

void Player::onGainSharedExperience(uint64_t gainExp, const std::shared_ptr<Creature>& source)
{
	gainExperience(gainExp, source);
}

bool Player::isImmune(CombatType_t type) const
{
	if (hasFlag(PlayerFlag_CannotBeAttacked)) {
		return true;
	}
	return Creature::isImmune(type);
}

bool Player::isImmune(ConditionType_t type) const
{
	if (hasFlag(PlayerFlag_CannotBeAttacked)) {
		return true;
	}
	if (type == CONDITION_ROOTED && isRootImmune()) {
		return true;
	}
	if (type == CONDITION_FEARED && isFearImmune()) {
		return true;
	}
	return Creature::isImmune(type);
}

void Player::setRootImmunity()
{
	rootImmunityEnd = OTSYS_TIME() + 30000;
}

bool Player::isRootImmune() const
{
	return OTSYS_TIME() <= rootImmunityEnd;
}

void Player::setFearImmunity()
{
	fearImmunityEnd = OTSYS_TIME() + 11000;
}

bool Player::isFearImmune() const
{
	return OTSYS_TIME() <= fearImmunityEnd;
}

bool Player::isAttackable() const
{
	if (isAccountManager()) {
		return false;
	}
	return !hasFlag(PlayerFlag_CannotBeAttacked);
}

bool Player::lastHitIsPlayer(Creature* lastHitCreature)
{
	if (!lastHitCreature) {
		return false;
	}

	if (lastHitCreature->getPlayer()) {
		return true;
	}

	auto lastHitMaster = lastHitCreature->getMaster();
	return lastHitMaster && lastHitMaster->getPlayer();
}

void Player::changeHealth(int32_t healthChange, bool sendHealthChange /* = true*/)
{
	const int32_t oldHealth = getHealth();
	Creature::changeHealth(healthChange, sendHealthChange);
	if (oldHealth != getHealth()) {
		sendStats();
	}
}

void Player::changeMana(int32_t manaChange)
{
	const uint32_t oldMana = mana;
	if (!hasFlag(PlayerFlag_HasInfiniteMana)) {
		if (manaChange > 0) {
			mana += std::min<int32_t>(manaChange, getMaxMana() - mana);
		} else {
			mana = std::max<int32_t>(0, mana + manaChange);
		}
	}

	if (oldMana != mana) {
		sendStats();
	}
}

void Player::changeSoul(int32_t soulChange)
{
	const uint8_t oldSoul = soul;
	if (soulChange > 0) {
		soul += static_cast<uint8_t>(std::min<int32_t>(soulChange, vocation->getSoulMax() - soul));
	} else {
		soul = static_cast<uint8_t>(std::max<int32_t>(0, soul + soulChange));
	}

	if (oldSoul != soul) {
		sendStats();
	}
}

bool Player::canWear(uint32_t lookType, uint8_t addons) const
{
	if (group->access) {
		return true;
	}

	const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(static_cast<uint16_t>(lookType));
	if (!outfit) {
		return false;
	}

	if (!ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED) && outfit->name == "Monk") {
		return false;
	}

	if (outfit->premium && !isPremium()) {
		return false;
	}

	if (outfit->unlocked && addons == 0) {
		return true;
	}

	for (const auto& [outfitLookType, addon] : outfits) {
		if (outfitLookType == lookType) {
			if (addon == addons || addon == 3 || addons == 0) {
				return true;
			}
			return false; // have lookType on list and addons don't match
		}
	}
	return false;
}

bool Player::hasOutfit(uint32_t lookType, uint8_t addons)
{
	const Outfit* outfit = Outfits::getInstance().getOutfitByLookType(static_cast<uint16_t>(lookType));
	if (!outfit) {
		return false;
	}

	if (!ConfigManager::getBoolean(ConfigManager::MONK_VOCATION_ENABLED) && outfit->name == "Monk") {
		return false;
	}

	if (outfit->unlocked && addons == 0) {
		return true;
	}

	for (const auto& [outfitLookType, addon] : outfits) {
		if (outfitLookType == lookType) {
			if (addon == addons || addon == 3 || addons == 0) {
				return true;
			}
			return false; // have lookType on list and addons don't match
		}
	}
	return false;
}

void Player::addOutfit(uint16_t lookType, uint8_t addons)
{
	for (auto& [outfit, addon] : outfits) {
		if (outfit == lookType) {
			const uint8_t newAddons = addons & ~addon;
			addon |= addons;
			if (!isLoading() && newAddons != 0) {
				const Outfit* outfitInfo = Outfits::getInstance().getOutfitByLookType(lookType, sex);
				if (outfitInfo) {
					if ((newAddons & 1) != 0) {
						sendScreenshotAndBannerUnlockedCosmetic(outfitInfo->name, lookType, 1);
					}
					if ((newAddons & 2) != 0) {
						sendScreenshotAndBannerUnlockedCosmetic(outfitInfo->name, lookType, 2);
					}
				}
			}
			return;
		}
	}
	outfits.emplace(lookType, addons);
	if (!isLoading()) {
		const Outfit* outfitInfo = Outfits::getInstance().getOutfitByLookType(lookType, sex);
		if (outfitInfo) {
			sendScreenshotAndBannerUnlockedCosmetic(outfitInfo->name, lookType, 0);
		}
	}
}

bool Player::removeOutfit(uint16_t lookType)
{
	return outfits.erase(lookType) != 0;
}

bool Player::removeOutfitAddon(uint16_t lookType, uint8_t addons)
{
	for (auto& [outfit, addon] : outfits) {
		if (outfit == lookType) {
			addon &= ~addons;
			return true;
		}
	}
	return false;
}

bool Player::getOutfitAddons(const Outfit& outfit, uint8_t& addons) const
{
	if (group->access) {
		addons = 3;
		return true;
	}

	if (outfit.premium && !isPremium()) {
		return false;
	}

	const auto it = outfits.find(outfit.lookType);
	if (it != outfits.end()) {
		addons = it->second;
		return true;
	}

	if (!outfit.unlocked) {
		return false;
	}

	addons = 0;
	return true;
}

bool Player::changeOutfit(Outfit_t outfit, bool checkList)
{
	if (checkList && !canWear(outfit.lookType, outfit.lookAddons)) {
		return false;
	}

	if (outfitAttributes) {
		uint32_t oldId = Outfits::getInstance().getOutfitId(sex, defaultOutfit.lookType);
		Outfits::getInstance().removeAttributes(getID(), oldId, sex);
		outfitAttributes = false;
	}

	defaultOutfit = outfit;

	if (outfit.lookAddons >= getInteger(ConfigManager::MAX_ADDON_ATTRIBUTES)) {
		uint32_t outfitId = Outfits::getInstance().getOutfitId(sex, outfit.lookType);
		outfitAttributes = Outfits::getInstance().addAttributes(getID(), outfitId, sex);
	} else {
		outfitAttributes = false;
	}

	return true;
}

void Player::setSex(PlayerSex_t newSex) { sex = newSex; }

Skulls_t Player::getSkull() const
{
	if (hasFlag(PlayerFlag_NotGainInFight)) {
		return SKULL_NONE;
	}
	return skull;
}

void Player::doReset() // reset system
{
	if (!ConfigManager::getBoolean(ConfigManager::RESET_SYSTEM_ENABLED)) {
		return;
	}
	addResetCount(1);
	health = getMaxHealth();
	mana = getMaxMana();
	sendStats();
	sendSkills();
}

bool Player::canTakeRevenge(const Player* killer) const
{
	return killer && UnjustifiedKills::usesPeriods() && g_unjustifiedKills.canTakeRevenge(guid, killer->guid);
}

bool Player::takeRevenge(const Player* killer)
{
	if (killer == this || g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED || !UnjustifiedKills::usesPeriods() ||
	    Combat::isInPvpZone(this, killer) || isGuildMate(killer) || isInWar(killer) ||
	    !g_unjustifiedKills.takeRevenge(guid, killer->guid)) {
		return false;
	}

	sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You took revenge on {:s}.", killer->getName()));
	sendCreatureSkull(killer);
	sendUnjustifiedPoints();
	return true;
}

Skulls_t Player::getSkullClient(const Creature* creature) const
{
	const Skulls_t shown = getSkullWithoutRevenge(creature);
	if (shown == SKULL_RED || shown == SKULL_BLACK || shown == SKULL_YELLOW ||
	    g_game.getWorldType() != WORLD_TYPE_PVP) {
		return shown;
	}
	return creature && canTakeRevenge(creature->getPlayer()) ? SKULL_ORANGE : shown;
}

Skulls_t Player::getSkullWithoutRevenge(const Creature* creature) const
{
	if (!creature) {
		return SKULL_NONE;
	}

	// Influenced/fiendish: OTC gets skull, Astra gets creature icon via 0x8B
	if (const Monster* monster = creature->getMonster()) {
		if (monster->isFamiliar() && isAstraClient()) {
			return SKULL_NONE;
		}
		if (monster->isInfluenced() || monster->isFiendish()) {
			if (isAstraClient()) {
				return SKULL_NONE;
			}
			return monster->isInfluenced() ? SKULL_GREEN : SKULL_RED;
		}
	}

	if (g_game.getWorldType() != WORLD_TYPE_PVP) {
		return SKULL_NONE;
	}

	const Player* player = creature->getPlayer();
	if (!player || player->getSkull() != SKULL_NONE) {
		return Creature::getSkullClient(creature);
	}

	if (player->hasAttacked(this)) {
		return SKULL_YELLOW;
	}

	if (auto p = party.lock(); p && p == player->party.lock()) {
		return SKULL_GREEN;
	}
	return Creature::getSkullClient(creature);
}

bool Player::hasAttacked(const Player* attacked) const
{
	if (hasFlag(PlayerFlag_NotGainInFight) || !attacked) {
		return false;
	}

	return attackedSet.contains(attacked->guid);
}

void Player::addAttacked(const Player* attacked)
{
	if (hasFlag(PlayerFlag_NotGainInFight) || !attacked || attacked == this) {
		return;
	}

	if (!attackedSet.insert(attacked->guid).second) {
		return;
	}

	if (auto attackedPlayer = g_game.getPlayerByGUID(attacked->guid)) {
		attackedPlayer->attackedBySet.insert(guid);
		g_game.updateCreatureSquare(attackedPlayer.get());
	}

	g_game.updateCreatureSquare(this);
}

void Player::removeAttacked(const Player* attacked)
{
	if (!attacked || attacked == this) {
		return;
	}

	auto it = attackedSet.find(attacked->guid);
	if (it != attackedSet.end()) {
		attackedSet.erase(it);

		if (auto attackedPlayer = g_game.getPlayerByGUID(attacked->guid)) {
			attackedPlayer->removeAttackedBy(this);
			g_game.updateCreatureSquare(attackedPlayer.get());
		}

		g_game.updateCreatureSquare(this);
	}
}

void Player::clearAttacked()
{
	if (attackedSet.empty()) {
		return;
	}

	const auto attackedPlayers = attackedSet;
	attackedSet.clear();

	for (uint32_t attackedGuid : attackedPlayers) {
		auto attackedPlayer = g_game.getPlayerByGUID(attackedGuid);
		if (!attackedPlayer) {
			continue;
		}

		attackedPlayer->removeAttackedBy(this);
		g_game.updateCreatureSquare(attackedPlayer.get());
	}

	g_game.updateCreatureSquare(this);
}

bool Player::hasAttackedBy(const Player* attacker) const
{
	return attacker && attackedBySet.contains(attacker->guid);
}

void Player::removeAttackedBy(const Player* attacker)
{
	if (attacker) {
		attackedBySet.erase(attacker->guid);
	}
}

void Player::clearAttackedBy()
{
	if (attackedBySet.empty()) {
		return;
	}

	const auto attackers = attackedBySet;
	attackedBySet.clear();

	for (uint32_t attackerGuid : attackers) {
		auto attacker = g_game.getPlayerByGUID(attackerGuid);
		if (!attacker) {
			continue;
		}

		attacker->attackedSet.erase(guid);
		g_game.updateCreatureSquare(attacker.get());
	}

	g_game.updateCreatureSquare(this);
}

bool Player::hasPvpActivity(const Player* player, bool guildAndParty) const
{
	if (!player) {
		return false;
	}

	if (hasAttacked(player) || hasAttackedBy(player)) {
		return true;
	}

	if (!guildAndParty) {
		return false;
	}

	auto hasRelatedParticipant = [this](const std::unordered_set<uint32_t>& participants) {
		for (uint32_t participantGuid : participants) {
			auto participant = g_game.getPlayerByGUID(participantGuid);
			if (participant && (isPartner(participant.get()) || isGuildMate(participant.get()))) {
				return true;
			}
		}
		return false;
	};

	return hasRelatedParticipant(player->attackedSet) || hasRelatedParticipant(player->attackedBySet);
}

bool Player::isInPvpSituation() const { return !attackedSet.empty() || !attackedBySet.empty(); }

SquareColor_t Player::getCreatureSquare(const Creature* creature) const
{
	if (!creature) {
		return SQ_COLOR_NONE;
	}

	if (const Monster* monster = creature->getMonster()) {
		if (auto target = monster->getAttackedCreatureShared(); target && target.get() == this) {
			return SQ_COLOR_BLACK;
		}
		return SQ_COLOR_NONE;
	}

	if (g_game.getWorldType() != WORLD_TYPE_PVP) {
		return SQ_COLOR_NONE;
	}

	const Player* targetPlayer = creature->getPlayer();
	if (!targetPlayer) {
		return SQ_COLOR_NONE;
	}

	if (targetPlayer == this) {
		return isInPvpSituation() ? SQ_COLOR_YELLOW : SQ_COLOR_NONE;
	}

	if (hasPvpActivity(targetPlayer, false)) {
		return SQ_COLOR_YELLOW;
	}

	if (targetPlayer->isInPvpSituation()) {
		return hasPvpActivity(targetPlayer, true) ? SQ_COLOR_ORANGE : SQ_COLOR_BROWN;
	}

	return SQ_COLOR_NONE;
}

void Player::updateSkullAfterPzLockEnded()
{
	const Skulls_t currentSkull = getSkull();

	if (currentSkull == SKULL_YELLOW || currentSkull == SKULL_WHITE) {
		setSkull(SKULL_NONE);
		sendIcons();
		return;
	}

	if (currentSkull == SKULL_RED) {
		if (skullTicks < 1) {
			setSkull(SKULL_NONE);
			sendIcons();
		}
	}
}

void Player::addUnjustifiedDead(Player* attacked)
{
	if (hasFlag(PlayerFlag_NotGainInFight) || attacked == this || g_game.getWorldType() == WORLD_TYPE_PVP_ENFORCED) {
		return;
	}

	sendTextMessage(MESSAGE_EVENT_ADVANCE, "Warning! The murder of " + attacked->getName() + " was not justified.");

	g_unjustifiedKills.addKill(guid, getName(), attacked->guid);
	if (UnjustifiedKills::usesPeriods()) {
		updateSkullByPeriods();
		if (attacked->canTakeRevenge(this)) {
			attacked->sendTextMessage(MESSAGE_EVENT_ADVANCE,
			                          fmt::format("You can take revenge on {:s} once until {:s}.", getName(),
			                                      formatDateShort(g_unjustifiedKills.now() +
			                                                      getInteger(ConfigManager::REVENGE_TIME))));
			attacked->sendCreatureSkull(this);
		}
		sendUnjustifiedPoints();
		return;
	}

	skullTicks += getInteger(ConfigManager::FRAG_TIME);

	if (getSkull() != SKULL_BLACK) {
		if (getInteger(ConfigManager::KILLS_TO_BLACK) != 0 &&
		    skullTicks > (getInteger(ConfigManager::KILLS_TO_BLACK) - 1) * getInteger(ConfigManager::FRAG_TIME)) {
			setSkull(SKULL_BLACK);
			sendIcons();
		} else if (getSkull() != SKULL_RED && getInteger(ConfigManager::KILLS_TO_RED) != 0 &&
		           skullTicks > (getInteger(ConfigManager::KILLS_TO_RED) - 1) * getInteger(ConfigManager::FRAG_TIME)) {
			setSkull(SKULL_RED);
			sendIcons();
		}
	}
}

// Judges the kills of the last day, week and month right after a new one.
void Player::updateSkullByPeriods()
{
	const auto kills = g_unjustifiedKills.getCounts(guid);
	const auto red = UnjustifiedKills::getRedRule();
	const auto black = UnjustifiedKills::getBlackRule();

	// Any unjustified kill renews the skull the player already has, and never shortens it.
	const Skulls_t currentSkull = getSkull();
	Skulls_t newSkull = SKULL_NONE;
	if (black.isReachedBy(kills) || currentSkull == SKULL_BLACK) {
		newSkull = SKULL_BLACK;
		skullTicks = std::max(skullTicks, black.duration);
	} else if (red.isReachedBy(kills) || currentSkull == SKULL_RED) {
		newSkull = SKULL_RED;
		skullTicks = std::max(skullTicks, red.duration);
	}

	if (newSkull != SKULL_NONE && newSkull != currentSkull) {
		setSkull(newSkull);
		sendIcons();
	}
}

void Player::checkExpiredRevenges()
{
	for (const auto& revenge : g_unjustifiedKills.removeExpiredRevenges(guid)) {
		if (!UnjustifiedKills::usesPeriods()) {
			continue;
		}
		sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You can no longer take revenge on {:s} for a kill of {:s}.",
		                                                   g_unjustifiedKills.getKillerName(revenge.killerGuid),
		                                                   formatDateShort(revenge.time)));
		if (const auto killer = g_game.getPlayerByGUID(revenge.killerGuid)) {
			sendCreatureSkull(killer.get());
		}
	}
}

void Player::sendUnjustifiedPoints()
{
	if (!isOTC() && !isOTCv8() && !isFonticakClient() && !isAstraClient()) {
		return;
	}

	const auto kills = g_unjustifiedKills.getCounts(guid);
	const bool hasSkull = getSkull() == SKULL_RED || getSkull() == SKULL_BLACK;

	UnjustifiedKills::Counts limits;
	size_t activeSituations = 0;
	if (UnjustifiedKills::usesPeriods()) {
		limits = (hasSkull ? UnjustifiedKills::getBlackRule() : UnjustifiedKills::getRedRule()).limits;
		auto situations = attackedSet;
		situations.insert(attackedBySet.begin(), attackedBySet.end());
		activeSituations = situations.size();
	} else {
		// The kills are only informative here: what counts for the skull is the frag timer.
		const auto limit = static_cast<uint32_t>(std::max<int64_t>(
		    1, getInteger(hasSkull ? ConfigManager::KILLS_TO_BLACK : ConfigManager::KILLS_TO_RED)));
		limits = {limit, limit, limit};
		const int64_t fragTime = std::max<int64_t>(1, getInteger(ConfigManager::FRAG_TIME));
		activeSituations = static_cast<size_t>((std::max<int64_t>(0, skullTicks) + fragTime - 1) / fragTime);
	}

	NetworkMessage msg;
	msg.addByte(0x2F);
	for (const auto& [count, limit] : {std::pair{kills.day, limits.day}, std::pair{kills.week, limits.week},
	                                   std::pair{kills.month, limits.month}}) {
		if (limit == 0) {
			// disabled, it never fills
			msg.addByte(0);
			msg.addByte(0xFF);
			continue;
		}
		msg.addByte(static_cast<uint8_t>(std::min<uint64_t>(100, uint64_t{count} * 100 / limit)));
		msg.addByte(static_cast<uint8_t>(std::min<uint32_t>(0xFF, limit - std::min(count, limit))));
	}
	msg.add<uint32_t>(static_cast<uint32_t>(std::clamp<int64_t>(skullTicks, 0, std::numeric_limits<uint32_t>::max())));
	msg.addByte(static_cast<uint8_t>(std::min<size_t>(0xFF, activeSituations)));
	msg.addByte(getSkull());
	sendNetworkMessage(msg);
}

void Player::checkSkullTicks(int64_t ticks)
{
	if (skullTicks < 1) {
		if (skull == SKULL_RED && !pzLocked) {
			setSkull(SKULL_NONE);
			sendIcons();
		} else if (skull == SKULL_BLACK && !hasCondition(CONDITION_INFIGHT)) {
			setSkull(SKULL_NONE);
			sendIcons();
		}
		return;
	}

	// The skull of the kills by period lasts a fixed time, protection zones do not pause it.
	if (getZone() == ZONE_PROTECTION && !UnjustifiedKills::usesPeriods()) {
		return;
	}

	int64_t newTicks = skullTicks - ticks;
	if (newTicks < 0) {
		skullTicks = 0;
	} else {
		skullTicks = newTicks;
	}

	if (skull == SKULL_RED && skullTicks < 1) {
		if (!pzLocked) {
			setSkull(SKULL_NONE);
			sendIcons();
		}
	} else if (skull == SKULL_BLACK && skullTicks < 1 && !hasCondition(CONDITION_INFIGHT)) {
		setSkull(SKULL_NONE);
		sendIcons();
	}
}

bool Player::isPromoted() const
{
	return vocation->getFromVocation() != vocation->getId();
}

double Player::getLostPercent() const
{
	int64_t deathLosePercent = getInteger(ConfigManager::DEATH_LOSE_PERCENT);

	uint8_t blessCount = getBlessingReduction();

	if (deathLosePercent != -1) {
		if (isPromoted()) {
			deathLosePercent -= 3;
		}

		deathLosePercent -= blessCount;
		deathLosePercent -= totalReduceSkillLoss;

		return std::max<int32_t>(0, deathLosePercent) / 100.;
	}

	double lossPercent;
	if (level >= 25) {
		double tmpLevel = level + (levelPercent / 100.);
		lossPercent =
		    static_cast<double>((tmpLevel + 50) * 50 * ((tmpLevel * tmpLevel) - (5 * tmpLevel) + 8)) / experience;
	} else {
		lossPercent = 10;
	}

	double percentReduction = 0;
	if (isPromoted()) {
		percentReduction += 30;
	}
	percentReduction += blessCount * 8;
	percentReduction += totalReduceSkillLoss;

	return lossPercent * (1 - (percentReduction / 100.)) / 100.;
}

uint8_t Player::getBlessingReduction() const
{
	uint8_t count = 0;
	for (int i = 2; i <= PLAYER_MAX_BLESSINGS; i++) {
		if (blessings[i] > 0) count++;
	}
	return count;
}

double Player::getEquipmentLossPercent(bool isContainer) const
{
	uint8_t blessCount = getBlessingReduction();
	float lossPercent = 0;
	switch (blessCount) {
		case 0: lossPercent = 10; break;
		case 1: lossPercent = 7; break;
		case 2: lossPercent = 4.5; break;
		case 3: lossPercent = 2.5; break;
		case 4: lossPercent = 1; break;
		default: lossPercent = 0; break;
	}
	return isContainer ? lossPercent * 10 : lossPercent;
}

void Player::learnInstantSpell(std::string_view spellName)
{
	if (!hasLearnedInstantSpell(spellName)) {
		learnedInstantSpellList.push_front(std::string{spellName});
	}
}

void Player::forgetInstantSpell(const std::string& spellName) { learnedInstantSpellList.remove(spellName); }

bool Player::hasLearnedInstantSpell(std::string_view spellName) const
{
	if (hasFlag(PlayerFlag_CannotUseSpells)) {
		return false;
	}

	if (hasFlag(PlayerFlag_IgnoreSpellCheck)) {
		return true;
	}

	for (std::string_view learnedSpellName : learnedInstantSpellList) {
		if (caseInsensitiveEqual(learnedSpellName, spellName)) {
			return true;
		}
	}
	return false;
}

bool Player::isInWar(const Player* player) const
{
	const auto guild = getGuild();
	if (!player || !guild) {
		return false;
	}

	const auto& playerGuild = player->getGuild();
	if (!playerGuild) {
		return false;
	}

	return isInWarList(playerGuild->getId()) && player->isInWarList(guild->getId());
}

bool Player::isInWarList(uint32_t guildId) const
{
	return std::find(guildWarVector.begin(), guildWarVector.end(), guildId) != guildWarVector.end();
}

bool Player::isPremium() const
{
	if (getBoolean(ConfigManager::FREE_PREMIUM) || hasFlag(PlayerFlag_IsAlwaysPremium)) {
		return true;
	}

	return premiumEndsAt > time(nullptr);
}

void Player::setPremiumTime(time_t premiumEndsAt) { this->premiumEndsAt = premiumEndsAt; }

bool Player::checkChainSystem() const
{
	if (!ConfigManager::getBoolean(ConfigManager::CHAIN_SYSTEM_ENABLED)) {
		return false;
	}

	if (vocation->canCleave()) {
		return false;
	}

	if (isPaladin()) {
		return false;
	}

	if (!cachedPlayerSettings_) {
		cachedPlayerSettings_ = KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", getGUID()))->scoped("settings");
	}
	auto chainValue = cachedPlayerSettings_->get("chainSystem");
	if (chainValue.has_value()) {
		return chainValue->get<BooleanType>();
	}

	const auto legacyValue = getStorageValue(CHAIN_SYSTEM_STORAGE);
	if (!legacyValue.has_value()) {
		return false;
	}

	const bool enabled = legacyValue.value() == 1;
	cachedPlayerSettings_->set("chainSystem", ValueWrapper(enabled));
	return enabled;
}

bool Player::checkCleaveSystem() const
{
	if (!ConfigManager::getBoolean(ConfigManager::CLEAVE_SYSTEM_ENABLED)) {
		return false;
	}

	if (!vocation->canCleave()) {
		return false;
	}

	if (!cachedPlayerSettings_) {
		cachedPlayerSettings_ = KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", getGUID()))->scoped("settings");
	}
	auto cleaveValue = cachedPlayerSettings_->get("cleaveSystem");
	if (cleaveValue.has_value()) {
		return cleaveValue->get<BooleanType>();
	}

	return true; // enabled by default for vocations that can cleave
}

PartyShields_t Player::getPartyShield(const Player* player) const
{
	if (!player) {
		return SHIELD_NONE;
	}

	if (auto p = party.lock()) {
		if (p->getLeader().get() == player) {
			if (p->isSharedExperienceActive()) {
				if (p->isSharedExperienceEnabled()) {
					return SHIELD_YELLOW_SHAREDEXP;
				}

				if (p->canUseSharedExperience(player)) {
					return SHIELD_YELLOW_NOSHAREDEXP;
				}

				return SHIELD_YELLOW_NOSHAREDEXP_BLINK;
			}

			return SHIELD_YELLOW;
		}

		if (player->party.lock() == p) {
			if (p->isSharedExperienceActive()) {
				if (p->isSharedExperienceEnabled()) {
					return SHIELD_BLUE_SHAREDEXP;
				}

				if (p->canUseSharedExperience(player)) {
					return SHIELD_BLUE_NOSHAREDEXP;
				}

				return SHIELD_BLUE_NOSHAREDEXP_BLINK;
			}

			return SHIELD_BLUE;
		}

		if (isInviting(player)) {
			return SHIELD_WHITEBLUE;
		}
	}

	if (player->isInviting(this)) {
		return SHIELD_WHITEYELLOW;
	}

	return SHIELD_NONE;
}

bool Player::isInviting(const Player* player) const
{
	auto p = party.lock();
	if (!player || !p || p->getLeader().get() != this) {
		return false;
	}
	return p->isPlayerInvited(player);
}

bool Player::isPartner(const Player* player) const
{
	if (!player || party.expired() || player == this) {
		return false;
	}
	return party.lock() == player->party.lock();
}

bool Player::isGuildMate(const Player* player) const
{
	const auto guild = getGuild();
	if (!player || !guild) {
		return false;
	}
	return guild == player->getGuild();
}

void Player::sendPlayerPartyIcons(Player* player)
{
	sendCreatureShield(player);
	sendCreatureSkull(player);
}

bool Player::addPartyInvitation(Party* party)
{
	for (const auto& weakParty : invitePartyList) {
		if (auto shared = weakParty.lock()) {
			if (shared.get() == party) {
				return false;
			}
		}
	}

	auto partyRef = getSharedParty(party);
	if (!partyRef) {
		return false;
	}

	invitePartyList.push_front(std::move(partyRef));
	return true;
}

void Player::removePartyInvitation(Party* party)
{
	invitePartyList.remove_if([party](const std::weak_ptr<Party>& weakParty) {
		if (weakParty.expired()) return true;
		return weakParty.lock().get() == party;
	});
}

void Player::clearPartyInvitations()
{
	for (const auto& weakParty : invitePartyList) {
		if (auto invitingParty = weakParty.lock()) {
			invitingParty->removeInvite(*this, false);
		}
	}
	invitePartyList.clear();
}

GuildEmblems_t Player::getGuildEmblem(const Player* player, bool useGuildMembershipEmblems) const
{
	if (!player) {
		return GUILDEMBLEM_NONE;
	}

	if (player->getEmblem() != GUILDEMBLEM_NONE) {
		return player->getEmblem();
	}

	const auto& playerGuild = player->getGuild();
	if (!playerGuild) {
		return GUILDEMBLEM_NONE;
	}

	const auto guild = getGuild();
	if (isInWar(player)) {
		return GUILDEMBLEM_ENEMY;
	}

	if (guild == playerGuild) {
		if (useGuildMembershipEmblems) {
			return GUILDEMBLEM_MEMBER;
		}
		return GUILDEMBLEM_ALLY;
	}

	if (guild && useGuildMembershipEmblems) {
		return GUILDEMBLEM_OTHER;
	}

	return GUILDEMBLEM_NEUTRAL;
}

void Player::reloadWarList(bool updateVisuals)
{
	const auto guild = getGuild();
	if (!guild) {
		return;
	}

	guildWarVector.clear();

	Database& db = Database::getInstance();
	std::ostringstream query;
	query << "SELECT `guild1`, `guild2` FROM `guild_wars` WHERE (`guild1` = " << guild->getId() << " OR `guild2` = " << guild->getId() << ") AND `status` = 1";
	if (g_game.isMultiWorldEnabled()) {
		query << " AND `world_id` = " << g_game.getCurrentWorldId();
	}

	DBResult_ptr result = db.storeQuery(query.str());
	if (result) {
		do {
			uint32_t guild1 = result->getNumber<uint32_t>("guild1");
			uint32_t guild2 = result->getNumber<uint32_t>("guild2");
			if (guild1 == guild->getId()) {
				guildWarVector.push_back(guild2);
			} else {
				guildWarVector.push_back(guild1);
			}
		} while (result->next());
	}

	if (updateVisuals) {
		g_game.updateCreatureEmblem(this);
	}
}

uint16_t Player::getRandomMount() const
{
	std::vector<uint16_t> mountsId;
	for (const auto& [id, mount] : g_game.mounts.getMounts()) {
		if (hasMount(&mount)) {
			mountsId.push_back(mount.id);
		}
	}

	if (mountsId.empty()) {
		return 0;
	}

	return mountsId[uniform_random(0, mountsId.size() - 1)];
}

uint16_t Player::getCurrentMount() const { return currentMount; }

void Player::setCurrentMount(uint16_t mountId) { currentMount = mountId; }

bool Player::toggleMount(bool mount)
{
	if ((OTSYS_TIME() - lastToggleMount) < 3000 && !wasMounted) {
		int32_t msLeft = 3000 - static_cast<int32_t>(OTSYS_TIME() - lastToggleMount);
		double seconds = msLeft / 1000.0;
		std::string msg = "You must wait " + fmt::format("{:.1f}", seconds) + "s before using the mount again.";
		sendTextMessage(MESSAGE_STATUS_SMALL, msg);
		return false;
	}

	if (mount) {
		if (isMounted()) {
			return false;
		}

		if (!group->access && getTile() && getTile()->hasFlag(TILESTATE_PROTECTIONZONE)
						   && !ConfigManager::getBoolean(ConfigManager::ALLOW_MOUNT_IN_PZ)) {
			sendCancelMessage(RETURNVALUE_ACTIONNOTPERMITTEDINPROTECTIONZONE);
			return false;
		}

		const Outfit* playerOutfit = Outfits::getInstance().getOutfitByLookType(defaultOutfit.lookType);
		if (!playerOutfit) {
			return false;
		}

		uint16_t currentMountId = getCurrentMount();
		if (currentMountId == 0) {
			sendOutfitWindow();
			return false;
		}

		Mount* currentMount = g_game.mounts.getMountByID(currentMountId);
		if (!currentMount) {
			return false;
		}

		if (!hasMount(currentMount)) {
			setCurrentMount(0);
			sendOutfitWindow();
			return false;
		}

		if (currentMount->premium && !isPremium()) {
			sendCancelMessage(RETURNVALUE_YOUNEEDPREMIUMACCOUNT);
			return false;
		}

		if (hasCondition(CONDITION_OUTFIT)) {
			sendCancelMessage(RETURNVALUE_NOTPOSSIBLE);
			return false;
		}

		defaultOutfit.lookMount = currentMount->clientId;

		if (currentMount->speed != 0) {
			g_game.changeSpeed(this, currentMount->speed);
		}

		changeMount(currentMount->id, false);
	} else {
		if (!isMounted()) {
			return false;
		}

		dismount();
	}

	g_game.internalCreatureChangeOutfit(this, defaultOutfit);
	lastToggleMount = OTSYS_TIME();
	return true;
}

bool Player::tameMount(uint16_t mountId)
{
	Mount* mount = g_game.mounts.getMountByID(mountId);
	if (!mount || ownsMount(mount)) {
		return false;
	}

	mounts.insert(mountId);
	if (!isLoading()) {
		sendScreenshotAndBannerUnlockedCosmetic(mount->name, mount->clientId, 3);
	}
	return true;
}

bool Player::untameMount(uint16_t mountId)
{
	Mount* mount = g_game.mounts.getMountByID(mountId);
	if (!mount || !ownsMount(mount)) {
		return false;
	}

	mounts.erase(mountId);

	if (getCurrentMount() == mountId) {
		if (isMounted()) {
			dismount();
			g_game.internalCreatureChangeOutfit(this, defaultOutfit);
		}

		setCurrentMount(0);
	}

	return true;
}

bool Player::ownsMount(const Mount* mount) const
{
	return mount && mounts.contains(mount->id);
}

bool Player::hasMount(const Mount* mount) const
{
	if (isAccessPlayer()) {
		return true;
	}

	if (mount->premium && !isPremium()) {
		return false;
	}

	return ownsMount(mount);
}

bool Player::hasMounts() const
{
	for (const auto& [id, mount] : g_game.mounts.getMounts()) {
		if (hasMount(&mount)) {
			return true;
		}
	}
	return false;
}

void Player::dismount()
{
	Mount* mount = g_game.mounts.getMountByID(getCurrentMount());
	if (mount && mount->speed > 0) {
		g_game.changeSpeed(this, -mount->speed);
	}

	if (mountAttributes && mount) {
		g_game.mounts.removeAttributes(getID(), mount->id);
		mountAttributes = false;
	}

	defaultOutfit.lookMount = 0;
}

bool Player::changeMount(uint16_t mountId, bool checkList)
{
	Mount* mount = g_game.mounts.getMountByID(mountId);
	if (!mount) {
		return false;
	}

	if (checkList && !hasMount(mount)) {
		return false;
	}

	if (mountAttributes) {
		Mount* currentMount = g_game.mounts.getMountByID(getCurrentMount());
		if (currentMount) {
			mountAttributes = !g_game.mounts.removeAttributes(getID(), currentMount->id);
		}
	}

	mountAttributes = g_game.mounts.addAttributes(getID(), mountId);
	setCurrentMount(mountId);
	return true;
}

bool Player::hasModalWindowOpen(uint32_t modalWindowId) const
{
	return find(modalWindows.begin(), modalWindows.end(), modalWindowId) != modalWindows.end();
}

void Player::onModalWindowHandled(uint32_t modalWindowId) { modalWindows.remove(modalWindowId); }

void Player::sendModalWindow(const ModalWindow& modalWindow)
{
	if (!client) {
		return;
	}

	modalWindows.push_front(modalWindow.id);
	client->sendModalWindow(modalWindow);
}

void Player::clearModalWindows() { modalWindows.clear(); }

void Player::sendClosePrivate(uint16_t channelId)
{
	if (channelId == CHANNEL_GUILD || channelId == CHANNEL_PARTY) {
		g_chat->removeUserFromChannel(*this, channelId);
	}

	if (client) {
		client->sendClosePrivate(channelId);
	}
}

uint64_t Player::getMoney() const
{
	std::vector<const Container*> containers;
	uint64_t moneyCount = 0;

	for (int32_t i = CONST_SLOT_FIRST; i <= CONST_SLOT_LAST; ++i) {
		Item* item = inventory[i].get();
		if (!item) {
			continue;
		}

		const Container* container = item->getContainer();
		if (container) {
			containers.push_back(container);
		} else {
			moneyCount += item->getWorth();
		}
	}

	size_t i = 0;
	while (i < containers.size()) {
		const Container* container = containers[i++];
		for (const auto& item : container->getItemList()) {
			const Container* tmpContainer = item->getContainer();
			if (tmpContainer) {
				containers.push_back(tmpContainer);
			} else {
				moneyCount += item->getWorth();
			}
		}
	}
	return moneyCount;
}

size_t Player::getMaxVIPEntries() const
{
	if (group->maxVipEntries != 0) {
		return group->maxVipEntries;
	}

	return getInteger(isPremium() ? ConfigManager::VIP_PREMIUM_LIMIT : ConfigManager::VIP_FREE_LIMIT);
}

size_t Player::getMaxDepotItems() const
{
	if (group->maxDepotItems != 0) {
		return group->maxDepotItems;
	}

	return getInteger(isPremium() ? ConfigManager::DEPOT_PREMIUM_LIMIT : ConfigManager::DEPOT_FREE_LIMIT);
}

std::forward_list<Condition_ptr> Player::getMuteConditions() const
{
	std::forward_list<Condition_ptr> muteConditions;
	for (const auto& condition : conditions) {
		if (condition->getTicks() <= 0) {
			continue;
		}

		ConditionType_t type = condition->getType();
		if (type != CONDITION_MUTED && type != CONDITION_CHANNELMUTEDTICKS && type != CONDITION_YELLTICKS) {
			continue;
		}

		muteConditions.push_front(condition);
	}
	return muteConditions;
}

void Player::setGuild(Guild_ptr guild)
{
	auto oldGuild = getGuild();
	if (guild == oldGuild) {
		return;
	}

	this->guildNick.clear();
	this->guild.reset();
	this->guildRank.reset();

	if (guild) {
		const auto& rank = guild->getRankByLevel(Guild::MEMBER_RANK_LEVEL_DEFAULT);
		if (!rank) {
			return;
		}

		this->guild = guild;
		this->guildRank = rank;
		guild->addMember(this);
	}

	if (oldGuild) {
		oldGuild->removeMember(this);
	}
}

// Autoloot
void Player::sendAutoLootWindow() const
{
	if (!client) {
		return;
	}

	std::string currentText = autolootConfig.text;

	client->sendHouseWindow(std::numeric_limits<uint32_t>().max(), currentText);
}

void Player::parseAutoLootWindow(const std::string& text)
{
	if (text.size() > 4096) {
		sendTextMessage(MESSAGE_STATUS_CONSOLE_RED, "AutoLoot: configuration is too long.");
		return;
	}

	if (!ConfigManager::getBoolean(ConfigManager::AUTOLOOT_ENABLED)) {
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "AutoLoot is currently disabled.");
		return;
	}

	if (text.empty()) {
		autolootConfig.lootAnything = false;
		autolootConfig.text.clear();
		autolootConfig.itemList.clear();
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "AutoLoot list cleared.");
		return;
	}

	if (autolootConfig.text == text) {
		return;
	}

	std::set<ItemId> oldItems;
	for (const auto& pair : autolootConfig.itemList) {
		oldItems.insert(pair.first);
	}

	size_t maxItems = isPremium() ? ConfigManager::getInteger(ConfigManager::AUTOLOOT_MAXITEMS_PREMIUM) : ConfigManager::getInteger(ConfigManager::AUTOLOOT_MAXITEMS_FREE);
	std::string blockConfig = std::string(ConfigManager::getString(ConfigManager::AUTOLOOT_BLOCKIDS));
	std::vector<std::string_view> blockIdStrings = explodeString(blockConfig, ";");
	std::set<ItemId> blockedIds;
	for (const auto& str : blockIdStrings) {
		if (str.empty()) continue;
		try {
			if (const auto id = std::stoul(std::string(str)); id <= MAX_ITEM_ID) {
				blockedIds.insert(static_cast<ItemId>(id));
			}
		} catch (...) {
			continue;
		}
	}

	autolootConfig.itemList.clear();

	std::istringstream stream(text);
	std::string line;
	StringVector vec;
	std::pair<std::map<ItemId, std::pair<ItemId, bool>>::iterator, bool> ret;
	std::ostringstream addedItems;
	bool firstAddedItem = true;
	bool limitReached = false;

	while (getline(stream, line)) {
		trimString(line);

		if (line.empty()) {
			continue;
		}

		if (line.front() == '*') {
			autolootConfig.lootAnything = true;
			autolootConfig.text = text;
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "AutoLoot configuration saved: Loot All enabled.");
			return;
		} else {
			autolootConfig.lootAnything = false;
		}

		if (autolootConfig.itemList.size() >= maxItems) {
			limitReached = true;
			continue;
		}

		std::vector<std::string_view> parts = explodeString(line, ",", 1);
		if (parts.empty()) {
			continue;
		}

		std::string itemName(parts[0]);
		ItemId itemId = Item::items.getItemIdByName(itemName);
		if (itemId == 0) {
			continue;
		}

		if (blockedIds.contains(itemId)) {
			continue; 
		}

		ItemId backpackId = 0;
		if (parts.size() > 1) {
			std::string backpackName(parts[1]);
			trimString(backpackName);
			backpackId = Item::items.getItemIdByName(backpackName);
		}

		ret = autolootConfig.itemList.insert(std::make_pair(itemId, std::make_pair(backpackId, line.front() != '#')));
		if (ret.second) {
			if (line.front() != '#' && !oldItems.contains(itemId)) {
				if (!firstAddedItem) {
					addedItems << ", ";
				}
				addedItems << itemName;
				firstAddedItem = false;
			}
		}
	}
	autolootConfig.text = text;
	
	std::ostringstream removedItems;
	bool firstRemovedItem = true;
	for (ItemId oldId : oldItems) {
		if (!autolootConfig.itemList.contains(oldId)) {
			if (!firstRemovedItem) {
				removedItems << ", ";
			}
			removedItems << Item::items[oldId].name;
			firstRemovedItem = false;
		}
	}

	if (!firstAddedItem) {
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, fmt::format("AutoLoot added: {:s}", addedItems.str()));
	}
	
	if (!firstRemovedItem) {
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, fmt::format("AutoLoot removed: {:s}", removedItems.str()));
	}

	if (limitReached) {
		sendTextMessage(MESSAGE_STATUS_SMALL, fmt::format("AutoLoot limit reached ({:d} items). Some items were not added.", maxItems));
	}

	if (firstAddedItem && firstRemovedItem && !limitReached) {
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "AutoLoot configuration saved.");
	}
}

Container* Player::findNonEmptyContainer(ItemId itemId)
{
	Container* mainBackpack = inventory[CONST_SLOT_BACKPACK] ? inventory[CONST_SLOT_BACKPACK]->getContainer() : nullptr;
	if (!mainBackpack) {
		return nullptr;
	}

	std::vector<Container*> containers;
	for (size_t i = mainBackpack->getFirstIndex(), j = mainBackpack->getLastIndex(); i < j; ++i) {
		Thing* thing = mainBackpack->getThing(i);
		if (!thing) {
			continue;
		}

		Item* item = thing->getItem();
		if (!item) {
			continue;
		}

		Container* container = item->getContainer();
		if (!container) {
			continue;
		}

		if (container->getID() == itemId && container->size() != container->capacity()) {
			return container;
		}

		containers.push_back(container);
	}

	size_t i = 0;
	while (i < containers.size()) {
		Container* container = containers[i++];
		for (const auto& item : container->getItemList()) {
			Container* subContainer = item->getContainer();
			if (subContainer) {
				if (subContainer->getID() == itemId && subContainer->size() != subContainer->capacity()) {
					return subContainer;
				}

				containers.push_back(subContainer);
			}
		}
	}
	return nullptr;
}

Container* Player::findGoldPouch() const
{
	if (storeInbox) {
		for (const auto& storeItem : storeInbox->getItemList()) {
			if (storeItem->getID() == ITEM_GOLD_POUCH) {
				return storeItem->getContainer();
			}

			if (const auto container = storeItem->getContainer()) {
				for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
					auto item = *it;
					if (item && item->getID() == ITEM_GOLD_POUCH) {
						return item->getContainer();
					}
				}
			}
		}
	}

	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* slotItem = inventory[slot].get();
		if (!slotItem) {
			continue;
		}

		if (slotItem->getID() == ITEM_GOLD_POUCH) {
			return slotItem->getContainer();
		}

		Container* container = slotItem->getContainer();
		if (!container) {
			continue;
		}

		for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
			auto item = *it;
			if (item && item->getID() == ITEM_GOLD_POUCH) {
				return item->getContainer();
			}
		}
	}
	return nullptr;
}

Container* Player::getOrCreateGoldPouchPage(Container* pouch)
{
	return pouch;
}

void Player::lootCorpse(Container* container)
{
	const auto corpseRef = g_game.getContainerSharedRef(container);
	const auto playerRef = weak_from_this().lock();
	if (!corpseRef || container->isRemoved()) {
		return;
	}

	if (container->getCorpseOwner() != id) {
		sendCancelMessage(RETURNVALUE_YOUARENOTTHEOWNER);
		return;
	}

	if (!autolootConfig.enabled) {
		return;
	}

	const auto& moneyIds = ConfigManager::getAutoLootMoneyIds();

	const bool autobankEnabled = ConfigManager::getBoolean(ConfigManager::AUTOLOOT_AUTO_BANK);
	const bool autolootGoldPouchEnabled = ConfigManager::getBoolean(ConfigManager::AUTOLOOT_GOLD_POUCH);

	const auto goldPouchRef = g_game.getContainerSharedRef(autolootGoldPouchEnabled ? findGoldPouch() : nullptr);
	const auto storeInboxRef = g_game.getContainerSharedRef(getStoreInbox());
	auto goldPouchDestination = goldPouchRef.get();
	auto storeInboxDestination = storeInboxRef.get();
	if (goldPouchDestination && !storeInboxDestination) {
		sendTextMessage(MESSAGE_EVENT_ORANGE, "Your store inbox is unavailable. Items will fall back to backpack.");
	}

	std::vector<std::pair<std::shared_ptr<Item>, ItemId>> toMove;

	AutoLootMap::iterator iter;
	for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
		auto item = *it;
		if (autolootConfig.lootAnything) {
			toMove.push_back(std::make_pair(item, 0));
		} else {
			iter = autolootConfig.itemList.find(item->getID());
			if (iter != autolootConfig.itemList.end() && iter->second.second) {
				toMove.push_back(std::make_pair(item, iter->second.first));
			}
		}
	}

	std::vector<std::pair<std::shared_ptr<Item>, uint64_t>> moneyItemsToDeposit;
	std::unordered_set<Item*> queuedMoneyItems;
	bool missingGoldPouchMessageSent = false;
	bool skipCoinMessageSent = false;

	auto isPendingLoot = [&](const Item* item) {
		if (!item || item->isRemoved() || container->isRemoved() || isRemoved()) {
			return false;
		}
		for (const Cylinder* parent = item->getParent(); parent; parent = parent->getParent()) {
			// Loot-all may already have moved the enclosing bag to the player.
			if (parent == container || parent == this) {
				return true;
			}
		}
		return false;
	};

	auto moveAutolootItem = [&](Item* item, ItemId backpackId = 0) {
		if (!isPendingLoot(item)) {
			return false;
		}
		ReturnValue ret;
		Cylinder* primaryDestination = nullptr;
		Cylinder* fallbackDestination = nullptr;
		bool usedGoldPouch = false;

		if (autolootGoldPouchEnabled && goldPouchDestination && !goldPouchDestination->isRemoved()) {
			primaryDestination = goldPouchDestination;
			fallbackDestination = storeInboxDestination;
			usedGoldPouch = true;
		} else {
			if (autolootGoldPouchEnabled && !missingGoldPouchMessageSent) {
				sendTextMessage(MESSAGE_EVENT_ORANGE, "You need a Gold Pouch to use AutoLoot.");
				missingGoldPouchMessageSent = true;
			}
			if (backpackId != 0) {
				Container* target = findNonEmptyContainer(backpackId);
				primaryDestination = target ? static_cast<Cylinder*>(target) : static_cast<Cylinder*>(this);
			} else {
				primaryDestination = static_cast<Cylinder*>(this);
			}
			fallbackDestination = storeInboxDestination;
		}

		ret = g_game.internalMoveItem(item->getParent(), primaryDestination, INDEX_WHEREEVER, item,
		                                          item->getItemCount(), nullptr);
		if (ret == RETURNVALUE_NOERROR) {
			return true;
		}
		if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
			sendTextMessage(MESSAGE_STATUS_SMALL, "You do not have enough capacity to autoloot this item.");
			return false;
		}

		if (!isPendingLoot(item)) {
			return false;
		}
		if (fallbackDestination && !fallbackDestination->isRemoved() && fallbackDestination != primaryDestination) {
			ret = g_game.internalMoveItem(item->getParent(), fallbackDestination, INDEX_WHEREEVER, item,
			                                          item->getItemCount(), nullptr);
			if (ret == RETURNVALUE_NOERROR) {
				if (usedGoldPouch) {
					sendTextMessage(MESSAGE_STATUS_SMALL, "Your gold pouch is full. Item sent to store inbox.");
				} else {
					sendTextMessage(MESSAGE_STATUS_SMALL, "Your containers are full. Item sent to store inbox.");
				}
				return true;
			}
			if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
				sendTextMessage(MESSAGE_STATUS_SMALL, "You do not have enough capacity to autoloot this item.");
				return false;
			}
		}

		if (!usedGoldPouch) {
			sendTextMessage(MESSAGE_STATUS_SMALL, "Your containers are full. Item left in corpse.");
			return false;
		}

		if (!isPendingLoot(item)) {
			return false;
		}
		auto backpackItem = getInventoryItem(CONST_SLOT_BACKPACK);
		auto backpack = backpackItem ? backpackItem->getContainer() : nullptr;
		if (backpack) {
			ret = g_game.internalMoveItem(item->getParent(), backpack, INDEX_WHEREEVER, item, item->getItemCount(), nullptr);
			if (ret == RETURNVALUE_NOERROR) {
				sendTextMessage(MESSAGE_STATUS_SMALL, "Your store inbox is full. Item sent to backpack.");
				return true;
			}
			if (ret == RETURNVALUE_NOTENOUGHCAPACITY) {
				sendTextMessage(MESSAGE_STATUS_SMALL, "You do not have enough capacity to autoloot this item.");
				return false;
			}
		}
		
		sendTextMessage(MESSAGE_STATUS_SMALL, "Your containers are full. Item left in corpse.");
		return false;
	};

	for (const auto& pair : toMove) {
		const auto& itemRef = pair.first;
		Item* item = itemRef.get();
		if (!isPendingLoot(item)) {
			continue;
		}
		const ItemId itemId = item->getID();
		const int64_t rawWorth = item->getWorth();
		const uint64_t value = rawWorth > 0 ? static_cast<uint64_t>(rawWorth) : 0;
		const bool isMoneyItem = moneyIds.contains(itemId) && value > 0;

		if (isMoneyItem) {
			queuedMoneyItems.insert(item);
			if (!autolootConfig.goldEnabled) {
				bool explicitlyListed = !autolootConfig.lootAnything &&
				                        autolootConfig.itemList.find(item->getID()) != autolootConfig.itemList.end();
				if (!explicitlyListed) {
					if (!skipCoinMessageSent) {
						sendTextMessage(MESSAGE_STATUS_SMALL, "AutoLoot: Coin collection is disabled. Use !autoloot gold to enable.");
						skipCoinMessageSent = true;
					}
					continue;
				}
			}
			if (autobankEnabled) {
				moneyItemsToDeposit.emplace_back(itemRef, value);
				continue;
			}
		}

		moveAutolootItem(item, pair.second);
	}

	if (autolootConfig.goldEnabled) {
		std::vector<std::shared_ptr<Item>> moneyItemsToMove;
		for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
			auto goldItem = *it;
			const ItemId itemId = goldItem->getID();
			const int64_t rawWorth = goldItem->getWorth();
			const uint64_t worth = rawWorth > 0 ? static_cast<uint64_t>(rawWorth) : 0;
			if (moneyIds.contains(itemId) && worth > 0 && !queuedMoneyItems.contains(goldItem.get())) {
				queuedMoneyItems.insert(goldItem.get());
				if (autobankEnabled) {
					moneyItemsToDeposit.emplace_back(goldItem, worth);
				} else {
					moneyItemsToMove.push_back(goldItem);
				}
			}
		}

		for (const auto& goldItem : moneyItemsToMove) {
			moveAutolootItem(goldItem.get());
		}
	}

	uint64_t totalDepositValue = 0;
	if (autobankEnabled) {
		for (const auto& [item, value] : moneyItemsToDeposit) {
			if (!isPendingLoot(item.get())) {
				continue;
			}
			const LootCollection loot(item->getParent(), nullptr, *item, item->getItemCount());
			if (g_game.internalRemoveItem(item.get(), item->getItemCount()) == RETURNVALUE_NOERROR) {
				totalDepositValue += value;
				loot.finish(this);
			}
		}
	}

	if (totalDepositValue > 0) {
		setBankBalance(bankBalance + totalDepositValue);
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, fmt::format("AutoLoot: Deposited {:d} gold to your bank account.", totalDepositValue));
	}
}

namespace {

bool isValidQuickLootCategory(ObjectCategory_t category)
{
	const uint8_t value = static_cast<uint8_t>(category);
	return value >= OBJECTCATEGORY_FIRST && value <= OBJECTCATEGORY_LAST;
}

std::shared_ptr<KV> getPlayerQuickLootKV(uint32_t guid)
{
	return KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", guid))->scoped("quickloot");
}

ItemId getKVContainerId(const ValueWrapper& value, const std::string& key)
{
	const int32_t number = value.get<IntType>(key);
	if (number <= 0) {
		return 0;
	}
	return std::min(static_cast<ItemId>(number), MAX_ITEM_ID);
}

uint64_t getKVContainerUid(const ValueWrapper& value, const std::string& key)
{
	const std::string text = value.get<StringType>(key);
	if (text.empty()) {
		return 0;
	}

	char* end = nullptr;
	const unsigned long long number = std::strtoull(text.c_str(), &end, 10);
	if (end == text.c_str() || *end != '\0') {
		return 0;
	}
	return static_cast<uint64_t>(number);
}

Container* findHeldContainerByIdentity(Container* parent, ItemId itemId, uint64_t itemUid)
{
	if (!parent) {
		return nullptr;
	}

	for (ContainerIterator it = parent->iterator(); it.hasNext(); it.advance()) {
		auto item = *it;
		if (!item) {
			continue;
		}

		Container* container = item->getContainer();
		if (!container) {
			continue;
		}

		if ((itemUid != 0 && item->getItemUID() == itemUid) ||
		    (itemUid == 0 && (item->getID() == itemId || item->getClientID() == itemId))) {
			return container;
		}

		if (Container* nested = findHeldContainerByIdentity(container, itemId, itemUid)) {
			return nested;
		}
	}
	return nullptr;
}

constexpr uint32_t QUICK_LOOT_SAVE_DEBOUNCE_MS = 250;
constexpr uint32_t QUICK_LOOT_SAVE_MIN_INTERVAL_MS = 500;

void persistPlayerQuickLootValue(uint32_t guid, const std::string& key, const ValueWrapper& value)
{
	getPlayerQuickLootKV(guid)->set(key, value);
}

MapType serializeManagedLootContainers(const Player& player)
{
	MapType serializedContainers;
	for (const auto& [category, containers] : player.getManagedLootContainers()) {
		if (containers.loot == 0 && containers.obtain == 0) {
			continue;
		}

		MapType entry;
		entry.emplace("loot", std::make_shared<ValueWrapper>(static_cast<int32_t>(containers.loot)));
		entry.emplace("obtain", std::make_shared<ValueWrapper>(static_cast<int32_t>(containers.obtain)));
		entry.emplace("lootUid", std::make_shared<ValueWrapper>(std::to_string(containers.lootUid)));
		entry.emplace("obtainUid", std::make_shared<ValueWrapper>(std::to_string(containers.obtainUid)));
		serializedContainers.emplace(std::to_string(static_cast<uint8_t>(category)), std::make_shared<ValueWrapper>(entry));
	}
	return serializedContainers;
}

std::vector<std::pair<std::string, ValueWrapper>> buildQuickLootPersistenceSnapshot(const Player& player)
{
	const std::string prefix = fmt::format("player.{}.quickloot", player.getGUID());
	return {
	    {prefix + ".managedContainers", ValueWrapper(serializeManagedLootContainers(player))},
	    {prefix + ".fallback", ValueWrapper(player.getQuickLootFallbackToMainContainer())},
	};
}

} // namespace

void Player::sendLootContainers() const
{
	if (client && (isAstraClient() || isFonticakClient())) {
		client->sendLootContainers();
	}
}

bool Player::isQuickLootListedItem(const Item* item) const
{
	if (!item) {
		return false;
	}

	return quickLootListItemIds.contains(item->getID()) ||
	       (item->getClientID() != 0 && quickLootListItemIds.contains(item->getClientID()));
}

void Player::setQuickLootBlackWhitelist(QuickLootFilter_t filter, const std::vector<ItemId>& itemIds)
{
	ensureQuickLootStateLoaded();
	quickLootFilter = filter == QUICKLOOTFILTER_ACCEPTEDLOOT ? QUICKLOOTFILTER_ACCEPTEDLOOT : QUICKLOOTFILTER_SKIPPEDLOOT;
	quickLootListItemIds.clear();
	quickLootListItemIds.reserve(itemIds.size());
	for (ItemId itemId : itemIds) {
		if (itemId != 0) {
			quickLootListItemIds.insert(itemId);
		}
	}
}

void Player::setQuickLootFallbackToMainContainer(bool fallback)
{
	ensureQuickLootStateLoaded();
	quickLootFallbackToMainContainer = fallback;
	saveQuickLootState();
}

bool Player::isQuickLootAutoEnabled() const
{
	auto settings = KVStore::getInstance().scoped("player")->scoped(fmt::format("{}", getGUID()))->scoped("settings");
	const auto value = settings->get("quickLoot", true);
	return value.has_value() && value->get<BooleanType>();
}

void Player::ensureQuickLootStateLoaded()
{
	if (quickLootStateLoaded) {
		return;
	}
	quickLootStateLoaded = true;

	auto store = getPlayerQuickLootKV(getGUID());
	if (const auto fallback = store->get("fallback", true); fallback.has_value()) {
		quickLootFallbackToMainContainer = fallback->get<BooleanType>();
	}

	const auto savedContainers = store->get("managedContainers", true);
	if (!savedContainers.has_value()) {
		return;
	}

	managedLootContainers.clear();
	for (const auto& [categoryText, wrappedContainers] : savedContainers->get<MapType>()) {
		if (!wrappedContainers) {
			continue;
		}

		char* end = nullptr;
		const unsigned long rawCategory = std::strtoul(categoryText.c_str(), &end, 10);
		if (end == categoryText.c_str() || *end != '\0' || rawCategory > std::numeric_limits<uint8_t>::max()) {
			continue;
		}

		const auto category = static_cast<ObjectCategory_t>(rawCategory);
		if (!isValidQuickLootCategory(category)) {
			continue;
		}

		ManagedLootContainer entry;
		entry.loot = getKVContainerId(*wrappedContainers, "loot");
		entry.obtain = getKVContainerId(*wrappedContainers, "obtain");
		entry.lootUid = getKVContainerUid(*wrappedContainers, "lootUid");
		entry.obtainUid = getKVContainerUid(*wrappedContainers, "obtainUid");
		if (entry.loot != 0 || entry.obtain != 0) {
			managedLootContainers[category] = entry;
		}
	}
}

void Player::saveQuickLootState() const
{
	const uint32_t guid = getGUID();
	persistPlayerQuickLootValue(guid, "managedContainers", ValueWrapper(serializeManagedLootContainers(*this)));
	persistPlayerQuickLootValue(guid, "fallback", ValueWrapper(quickLootFallbackToMainContainer));
	++quickLootSaveGeneration;
	quickLootSaveDirty = true;
	scheduleQuickLootPersistence();
}

void Player::scheduleQuickLootPersistence() const
{
	if (quickLootSaveEventId != 0) {
		g_scheduler.stopEvent(quickLootSaveEventId);
		quickLootSaveEventId = 0;
	}

	const uint32_t playerId = getID();
	quickLootSaveEventId = g_scheduler.addEvent(QUICK_LOOT_SAVE_DEBOUNCE_MS, [playerId]() {
		auto playerRef = g_game.getPlayerByID(playerId);
		Player* scheduledPlayer = playerRef.get();
		if (!scheduledPlayer) {
			return;
		}

		scheduledPlayer->quickLootSaveEventId = 0;
		const auto now = std::chrono::steady_clock::now();
		const auto elapsed =
		    std::chrono::duration_cast<std::chrono::milliseconds>(now - scheduledPlayer->lastQuickLootDbSave);
		if (elapsed.count() < QUICK_LOOT_SAVE_MIN_INTERVAL_MS) {
			const uint32_t delay = static_cast<uint32_t>(QUICK_LOOT_SAVE_MIN_INTERVAL_MS - elapsed.count());
			scheduledPlayer->quickLootSaveEventId = g_scheduler.addEvent(delay, [playerId]() {
				auto retryRef = g_game.getPlayerByID(playerId);
				Player* retryPlayer = retryRef.get();
				if (retryPlayer) {
					retryPlayer->flushQuickLootPersistence(false);
				}
			});
			return;
		}

		scheduledPlayer->flushQuickLootPersistence(false);
	});
}

bool Player::flushQuickLootPersistence(bool sync) const
{
	if (quickLootSaveEventId != 0) {
		g_scheduler.stopEvent(quickLootSaveEventId);
		quickLootSaveEventId = 0;
	}

	if (!quickLootSaveDirty) {
		return true;
	}

	const uint32_t playerId = getID();

	if (sync) {
		g_databaseTasks.flush();
		static constexpr uint32_t kSyncSaveAttempts = 3;
		for (uint32_t attempt = 0; attempt < kSyncSaveAttempts; ++attempt) {
			if (attempt > 0) {
				g_databaseTasks.flush();
			}
			if (!quickLootSaveDirty) {
				return true;
			}

			const uint64_t flushGeneration = quickLootSaveGeneration;
			const auto snapshot = buildQuickLootPersistenceSnapshot(*this);
			std::string query;
			if (!KVStore::getInstance().buildBatchSaveQuery(snapshot, query)) {
				continue;
			}

			if (query.empty()) {
				if (quickLootSaveGeneration == flushGeneration) {
					quickLootSaveDirty = false;
					return true;
				}
				continue;
			}

			if (Database::getInstance().executeQuery(query)) {
				lastQuickLootDbSave = std::chrono::steady_clock::now();
				if (quickLootSaveGeneration == flushGeneration) {
					quickLootSaveDirty = false;
					return true;
				}
				continue;
			}
		}
		LOG_ERROR(fmt::format("[QuickLoot] Synchronous persistence failed for player id {}", playerId));
		return false;
	}

	const uint64_t flushGeneration = quickLootSaveGeneration;
	const auto snapshot = buildQuickLootPersistenceSnapshot(*this);
	std::string query;
	if (!KVStore::getInstance().buildBatchSaveQuery(snapshot, query)) {
		scheduleQuickLootPersistence();
		return false;
	}

	if (query.empty()) {
		if (quickLootSaveGeneration == flushGeneration) {
			quickLootSaveDirty = false;
		} else {
			scheduleQuickLootPersistence();
		}
		return true;
	}

	if (!g_databaseTasks.addTask(std::move(query), [playerId, flushGeneration](DBResult_ptr, bool success, uint64_t) {
		    auto playerRef = g_game.getPlayerByID(playerId);
		    Player* player = playerRef.get();
		    if (!player) {
			    return;
		    }
		    if (!success) {
			    player->scheduleQuickLootPersistence();
			    return;
		    }
		    player->lastQuickLootDbSave = std::chrono::steady_clock::now();
		    if (player->quickLootSaveGeneration == flushGeneration) {
			    player->quickLootSaveDirty = false;
		    } else {
			    player->scheduleQuickLootPersistence();
		    }
	    })) {
		scheduleQuickLootPersistence();
		return false;
	}
	return true;
}

void Player::setManagedLootContainer(ObjectCategory_t category, ItemId containerId, uint64_t containerUid, bool isLootContainer)
{
	ensureQuickLootStateLoaded();
	if (!isValidQuickLootCategory(category) || containerId == 0) {
		return;
	}

	auto& containers = managedLootContainers[category];
	if (isLootContainer) {
		containers.loot = containerId;
		containers.lootUid = containerUid;
	} else {
		containers.obtain = containerId;
		containers.obtainUid = containerUid;
	}
	saveQuickLootState();
}

void Player::clearManagedLootContainer(ObjectCategory_t category, bool isLootContainer)
{
	ensureQuickLootStateLoaded();
	auto it = managedLootContainers.find(category);
	if (it == managedLootContainers.end()) {
		return;
	}

	if (isLootContainer) {
		it->second.loot = 0;
		it->second.lootUid = 0;
	} else {
		it->second.obtain = 0;
		it->second.obtainUid = 0;
	}

	if (it->second.loot == 0 && it->second.obtain == 0) {
		managedLootContainers.erase(it);
	}
	saveQuickLootState();
}

ItemId Player::getManagedLootContainerId(ObjectCategory_t category, bool isLootContainer) const
{
	auto self = const_cast<Player*>(this);
	self->ensureQuickLootStateLoaded();
	if (category != OBJECTCATEGORY_DEFAULT && category != OBJECTCATEGORY_GOLD && !isPremium()) {
		category = OBJECTCATEGORY_DEFAULT;
	}

	const auto it = managedLootContainers.find(category);
	ItemId containerId = 0;
	if (it != managedLootContainers.end()) {
		containerId = isLootContainer ? it->second.loot : it->second.obtain;
	}

	if (containerId == 0 && category != OBJECTCATEGORY_DEFAULT) {
		return getManagedLootContainerId(OBJECTCATEGORY_DEFAULT, isLootContainer);
	}
	return containerId;
}

uint64_t Player::getManagedLootContainerUid(ObjectCategory_t category, bool isLootContainer) const
{
	auto self = const_cast<Player*>(this);
	self->ensureQuickLootStateLoaded();
	if (category != OBJECTCATEGORY_DEFAULT && category != OBJECTCATEGORY_GOLD && !isPremium()) {
		category = OBJECTCATEGORY_DEFAULT;
	}

	const auto it = managedLootContainers.find(category);
	uint64_t containerUid = 0;
	ItemId containerId = 0;
	if (it != managedLootContainers.end()) {
		containerId = isLootContainer ? it->second.loot : it->second.obtain;
		containerUid = isLootContainer ? it->second.lootUid : it->second.obtainUid;
	}

	if (containerId == 0 && category != OBJECTCATEGORY_DEFAULT) {
		return getManagedLootContainerUid(OBJECTCATEGORY_DEFAULT, isLootContainer);
	}
	return containerUid;
}

Container* Player::getManagedLootContainer(ObjectCategory_t category, bool isLootContainer) const
{
	const ItemId containerId = getManagedLootContainerId(category, isLootContainer);
	const uint64_t containerUid = getManagedLootContainerUid(category, isLootContainer);
	if (containerId == 0) {
		return nullptr;
	}

	if (containerId == ITEM_GOLD_POUCH && containerUid == 0) {
		return findGoldPouch();
	}

	if (storeInbox) {
		for (const auto& storeItem : storeInbox->getItemList()) {
			if (!storeItem) {
				continue;
			}

			Container* container = storeItem->getContainer();
			if (!container) {
				continue;
			}

			if ((containerUid != 0 && storeItem->getItemUID() == containerUid) ||
			    (containerUid == 0 && (storeItem->getID() == containerId || storeItem->getClientID() == containerId))) {
				return container;
			}

			if (Container* nested = findHeldContainerByIdentity(container, containerId, containerUid)) {
				return nested;
			}
		}
	}

	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* slotItem = inventory[slot].get();
		if (!slotItem) {
			continue;
		}

		Container* container = slotItem->getContainer();
		if (!container) {
			continue;
		}

		if ((containerUid != 0 && slotItem->getItemUID() == containerUid) ||
		    (containerUid == 0 && (slotItem->getID() == containerId || slotItem->getClientID() == containerId))) {
			return container;
		}

		if (Container* nested = findHeldContainerByIdentity(container, containerId, containerUid)) {
			return nested;
		}
	}
	return nullptr;
}

ContainerPtr Player::getManagedLootContainerRef(ObjectCategory_t category, bool isLootContainer) const
{
	return g_game.getContainerSharedRef(getManagedLootContainer(category, isLootContainer));
}

void Player::addPendingLoot(std::string monsterName, Container* corpse)
{
	if (!corpse || monsterName.empty()) {
		return;
	}

	std::string groupKey = std::to_string(id) + ":" + monsterName;
	auto& group = m_pendingLootGroups[groupKey];

	if (!group) {
		group = std::make_shared<LootGroup>();
		group->monsterName = std::move(monsterName);
	}

	group->killCount++;

	for (ContainerIterator it = corpse->iterator(); it.hasNext(); it.advance()) {
		auto item = *it;
		if (!item) {
			continue;
		}
		group->items[item->getID()] += item->getItemCount();
	}

	if (group->flushEventId != 0) {
		g_scheduler.stopEvent(group->flushEventId);
	}

	auto groupPtr = std::weak_ptr<LootGroup>(group);
	std::string key = groupKey;
	auto playerId = id;
	group->flushEventId = g_scheduler.addEvent(500, [playerId, groupPtr, key]() {
		auto sharedGroup = groupPtr.lock();
		if (!sharedGroup) {
			return;
		}
		auto player = g_game.getPlayerByID(playerId);
		if (player) {
			player->flushPendingLoot(key);
		}
	});
}

void Player::flushPendingLoot(const std::string& groupKey)
{
	auto it = m_pendingLootGroups.find(groupKey);
	if (it == m_pendingLootGroups.end()) {
		return;
	}

	auto& group = it->second;
	if (!group || group->items.empty()) {
		std::string text;
		if (!group) {
			m_pendingLootGroups.erase(it);
			return;
		}
		text = "Loot of " + group->monsterName + ": nothing.";
		const auto& party = getParty();
		if (party && party->isSharedExperienceEnabled()) {
			if (const auto& leader = party->getLeader()) {
				leader->sendChannelMessage("", text, TALKTYPE_CHANNEL_O, 10);
			}
			for (auto& member : party->getMembers()) {
				if (auto memberPtr = member.lock()) {
					memberPtr->sendChannelMessage("", text, TALKTYPE_CHANNEL_O, 10);
				}
			}
		} else {
			sendChannelMessage("", text, TALKTYPE_CHANNEL_O, 10);
		}
		m_pendingLootGroups.erase(it);
		return;
	}

	std::stringstream ss;
	ss << "Loot of " << group->monsterName;

	if (group->killCount > 1) {
		ss << " (" << group->killCount << "x): ";
	} else {
		ss << ": ";
	}

	const std::string prefix = ss.str();
	const auto buildLootText = [&](bool colorized) {
		std::stringstream text;
		text << prefix;
		bool first = true;
		for (auto& [itemId, count] : group->items) {
			const ItemType& itemType = Item::items[itemId];
			if (!first) {
				text << ", ";
			}
			first = false;
			if (colorized) {
				const uint64_t unitValue = itemType.sellPrice > 0 ? itemType.sellPrice :
				                           (itemType.buyPrice > 0 ? itemType.buyPrice : itemType.worth);
				const uint64_t itemValue = unitValue * count;
				text << "{" << itemId << ":" << itemValue << "|";
			}
			if (count > 1) {
				text << count << " " << itemType.getPluralName();
			} else if (itemType.article.empty() || itemType.stackable) {
				text << "1 " << itemType.name;
			} else {
				text << itemType.article << " " << itemType.name;
			}
			if (colorized) {
				text << "}";
			}
		}
		text << ".";
		return text.str();
	};

	const bool colorizedLootEnabled = ConfigManager::getBoolean(ConfigManager::COLORIZED_LOOT_VALUE);
	std::string plainText;
	std::string colorizedText;
	bool needColorized = false;

	const auto wantsColorizedLoot = [](const Player& recipient) {
		return recipient.isAstraClient() || recipient.isFonticakClient();
	};

	const auto& party = getParty();
	if (colorizedLootEnabled) {
		if (party && party->isSharedExperienceEnabled()) {
			const auto& leader = party->getLeader();
			if (leader && wantsColorizedLoot(*leader)) {
				needColorized = true;
			}
			if (!needColorized) {
				for (auto& member : party->getMembers()) {
					if (auto memberPtr = member.lock(); memberPtr && wantsColorizedLoot(*memberPtr)) {
						needColorized = true;
						break;
					}
				}
			}
		} else if (wantsColorizedLoot(*this)) {
			needColorized = true;
		}
	}

	const auto sendLootText = [&](Player& recipient) {
		const bool useColorized = needColorized && wantsColorizedLoot(recipient);
		if (useColorized) {
			if (colorizedText.empty()) {
				colorizedText = buildLootText(true);
			}
			recipient.sendChannelMessage("", colorizedText, TALKTYPE_CHANNEL_O, 10);
			return;
		}

		if (plainText.empty()) {
			plainText = buildLootText(false);
		}
		recipient.sendChannelMessage("", plainText, TALKTYPE_CHANNEL_O, 10);
	};

	if (party && party->isSharedExperienceEnabled()) {
		const auto& leader = party->getLeader();
		if (leader) {
			sendLootText(*leader);
		}
		for (auto& member : party->getMembers()) {
			if (auto memberPtr = member.lock()) {
				sendLootText(*memberPtr);
			}
		}
	} else {
		sendLootText(*this);
	}

	m_pendingLootGroups.erase(it);
}

void Player::updateRegeneration()
{
	if (!vocation) {
		return;
	}

	auto condition = getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT);
	if (condition) {
		condition->setParam(CONDITION_PARAM_HEALTHGAIN, vocation->getHealthGainAmount());
		condition->setParam(CONDITION_PARAM_HEALTHTICKS, vocation->getHealthGainTicks() * 1000);
		condition->setParam(CONDITION_PARAM_MANAGAIN, vocation->getManaGainAmount());
		condition->setParam(CONDITION_PARAM_MANATICKS, vocation->getManaGainTicks() * 1000);
	}
}

void Player::addItemImbuements(Item* item, slots_t slot) {
	if (item->hasImbuements()) {
		const std::vector<std::shared_ptr<Imbuement>>& imbuementList = item->getImbuements();
		for (auto& imbue : imbuementList) {
			if (imbue->imbuetype == ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST && slot != CONST_SLOT_BACKPACK) {
				continue;
			}

			if (imbue->isSkill()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_FIST_SKILL:
					setVarSkill(SKILL_FIST, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_CLUB_SKILL:
					setVarSkill(SKILL_CLUB, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SWORD_SKILL:
					setVarSkill(SKILL_SWORD, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_AXE_SKILL:
					setVarSkill(SKILL_AXE, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_DISTANCE_SKILL:
					setVarSkill(SKILL_DISTANCE, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SHIELD_SKILL:
					setVarSkill(SKILL_SHIELD, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_FISHING_SKILL:
					setVarSkill(SKILL_FISHING, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_MAGIC_LEVEL:
					setVarStats(STAT_MAGICPOINTS, static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}

			if (imbue->isSpecialSkill()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_MANA_LEECH:
					setVarSpecialSkill(SPECIALSKILL_MANALEECHAMOUNT, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_LIFE_LEECH:
					setVarSpecialSkill(SPECIALSKILL_LIFELEECHAMOUNT, static_cast<int32_t>(imbue->value));
					break;
					case ImbuementType::IMBUEMENT_TYPE_CRITICAL_CHANCE: {
						uint16_t chance = static_cast<uint16_t>(imbue->value & 0xFFFF);
						uint16_t amount = static_cast<uint16_t>((imbue->value >> 16) & 0xFFFF);
						setVarSpecialSkill(SPECIALSKILL_CRITICALHITCHANCE, static_cast<int32_t>(chance));
						setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, static_cast<int32_t>(amount));
					break;
				}
				case ImbuementType::IMBUEMENT_TYPE_CRITICAL_AMOUNT:
					setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}

			if (imbue->isStat()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST:
					setVarStats(STAT_CAPACITY, static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SPEED_BOOST:
					g_game.changeSpeed(this, static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}
		}
	}
	sendSkills();
	sendStats();
}

void Player::removeItemImbuements(Item* item, slots_t slot) {
	if (item->hasImbuements()) {
		const std::vector<std::shared_ptr<Imbuement>>& imbuementList = item->getImbuements();
		for (auto& imbue : imbuementList) {
			if (imbue->imbuetype == ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST && slot != CONST_SLOT_BACKPACK) {
				continue;
			}

			if (imbue->isSkill()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_FIST_SKILL:
					setVarSkill(SKILL_FIST, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_CLUB_SKILL:
					setVarSkill(SKILL_CLUB, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SWORD_SKILL:
					setVarSkill(SKILL_SWORD, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_AXE_SKILL:
					setVarSkill(SKILL_AXE, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_DISTANCE_SKILL:
					setVarSkill(SKILL_DISTANCE, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SHIELD_SKILL:
					setVarSkill(SKILL_SHIELD, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_FISHING_SKILL:
					setVarSkill(SKILL_FISHING, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_MAGIC_LEVEL:
					setVarStats(STAT_MAGICPOINTS, -static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}

			if (imbue->isSpecialSkill()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_MANA_LEECH:
					setVarSpecialSkill(SPECIALSKILL_MANALEECHAMOUNT, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_LIFE_LEECH:
					setVarSpecialSkill(SPECIALSKILL_LIFELEECHAMOUNT, -static_cast<int32_t>(imbue->value));
					break;
					case ImbuementType::IMBUEMENT_TYPE_CRITICAL_CHANCE: {
						uint16_t critChance = static_cast<uint16_t>(imbue->value & 0xFFFF);
						uint16_t critAmount = static_cast<uint16_t>((imbue->value >> 16) & 0xFFFF);
						setVarSpecialSkill(SPECIALSKILL_CRITICALHITCHANCE, -static_cast<int32_t>(critChance));
						setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, -static_cast<int32_t>(critAmount));
					break;
				}
				case ImbuementType::IMBUEMENT_TYPE_CRITICAL_AMOUNT:
					setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, -static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}

			if (imbue->isStat()) {
				switch (imbue->imbuetype) {
				case ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST:
					setVarStats(STAT_CAPACITY, -static_cast<int32_t>(imbue->value));
					break;
				case ImbuementType::IMBUEMENT_TYPE_SPEED_BOOST:
					g_game.changeSpeed(this, -static_cast<int32_t>(imbue->value));
					break;
				default:
					break;
				}
			}
		}
	}
	sendSkills();
	sendStats();
}

void Player::removeImbuementEffect(const std::shared_ptr<Imbuement>& imbue) {


	if (imbue->isSkill()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_FIST_SKILL:
			setVarSkill(SKILL_FIST, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_CLUB_SKILL:
			setVarSkill(SKILL_CLUB, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SWORD_SKILL:
			setVarSkill(SKILL_SWORD, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_AXE_SKILL:
			setVarSkill(SKILL_AXE, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_DISTANCE_SKILL:
			setVarSkill(SKILL_DISTANCE, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SHIELD_SKILL:
			setVarSkill(SKILL_SHIELD, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_FISHING_SKILL:
			setVarSkill(SKILL_FISHING, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_MAGIC_LEVEL:
			setVarStats(STAT_MAGICPOINTS, -static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}

	if (imbue->isSpecialSkill()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_MANA_LEECH:
			setVarSpecialSkill(SPECIALSKILL_MANALEECHAMOUNT, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_LIFE_LEECH:
			setVarSpecialSkill(SPECIALSKILL_LIFELEECHAMOUNT, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_CRITICAL_CHANCE: {
			uint16_t chance = static_cast<uint16_t>(imbue->value & 0xFFFF);
			uint16_t amount = static_cast<uint16_t>((imbue->value >> 16) & 0xFFFF);
			setVarSpecialSkill(SPECIALSKILL_CRITICALHITCHANCE, -static_cast<int32_t>(chance));
			setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, -static_cast<int32_t>(amount));
			break;
		}
		case ImbuementType::IMBUEMENT_TYPE_CRITICAL_AMOUNT:
			setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, -static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}

	if (imbue->isStat()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST:
			setVarStats(STAT_CAPACITY, -static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SPEED_BOOST:
			g_game.changeSpeed(this, -static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}
	sendSkills();
	sendStats();
}

void Player::addImbuementEffect(const std::shared_ptr<Imbuement>& imbue) {


	if (imbue->isSkill()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_FIST_SKILL:
			setVarSkill(SKILL_FIST, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_CLUB_SKILL:
			setVarSkill(SKILL_CLUB, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SWORD_SKILL:
			setVarSkill(SKILL_SWORD, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_AXE_SKILL:
			setVarSkill(SKILL_AXE, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_DISTANCE_SKILL:
			setVarSkill(SKILL_DISTANCE, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SHIELD_SKILL:
			setVarSkill(SKILL_SHIELD, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_FISHING_SKILL:
			setVarSkill(SKILL_FISHING, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_MAGIC_LEVEL:
			setVarStats(STAT_MAGICPOINTS, static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}

	if (imbue->isSpecialSkill()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_MANA_LEECH:
			setVarSpecialSkill(SPECIALSKILL_MANALEECHAMOUNT, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_LIFE_LEECH:
			setVarSpecialSkill(SPECIALSKILL_LIFELEECHAMOUNT, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_CRITICAL_CHANCE: {
				uint16_t chance = static_cast<uint16_t>(imbue->value & 0xFFFF);
				uint16_t amount = static_cast<uint16_t>((imbue->value >> 16) & 0xFFFF);
				setVarSpecialSkill(SPECIALSKILL_CRITICALHITCHANCE, static_cast<int32_t>(chance));
				setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, static_cast<int32_t>(amount));
			break;
		}
		case ImbuementType::IMBUEMENT_TYPE_CRITICAL_AMOUNT:
			setVarSpecialSkill(SPECIALSKILL_CRITICALHITAMOUNT, static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}

	if (imbue->isStat()) {
		switch (imbue->imbuetype) {
		case ImbuementType::IMBUEMENT_TYPE_CAPACITY_BOOST:
			setVarStats(STAT_CAPACITY, static_cast<int32_t>(imbue->value));
			break;
		case ImbuementType::IMBUEMENT_TYPE_SPEED_BOOST:
			g_game.changeSpeed(this, static_cast<int32_t>(imbue->value));
			break;
		default:
			break;
		}
	}
	sendSkills();
	sendStats();
}

bool Player::checkText(std::string_view text, std::string_view match) const
{
	return caseInsensitiveEqual(text, match);
}

void Player::resetTalkState(size_t from, size_t to)
{
	if (to == 0 || to > managerTalkState.size()) {
		to = managerTalkState.size();
	}
	std::fill(managerTalkState.begin() + from, managerTalkState.begin() + to, false);
}

void Player::handleNamelockManager(const std::string& text, std::ostringstream& msg, bool& /*shouldShowHelp*/)
{
	if (checkText(text, "cancel")) {
		resetTalkState();
		managerData.string1.clear();
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "Account Manager: Rename cancelled. Tell me your new character name.");
		return;
	}
	if (!managerTalkState[1]) {
		std::string newName = text;
		trimString(newName);

		if (newName.length() < 4) {
			msg << "Account Manager: Your name you want is too short, please select a longer name.";
		} else if (newName.length() > 20) {
			msg << "Account Manager: The name you want is too long, please select a shorter name.";
		} else if (!validateAndFormatPlayerName(newName)) {
			msg << "Account Manager: That name seems to contain invalid symbols, please choose another name.";
		} else if (IOLoginData::playerNameExists(newName)) {
			msg << "Account Manager: A player with that name already exists, please choose another name.";
		} else {
			std::string tmp = asLowerCaseString(newName);
			if (tmp != "account manager" &&
			    tmp.substr(0, std::min(static_cast<size_t>(4), tmp.length())) != "god " &&
			    tmp.substr(0, std::min(static_cast<size_t>(3), tmp.length())) != "cm " &&
			    tmp.substr(0, std::min(static_cast<size_t>(3), tmp.length())) != "gm ") {
				managerData.string1 = newName;
				managerTalkState[1] = true;
				managerTalkState[2] = true;
				msg << "Account Manager: " << newName << ", are you sure? Type 'yes' or 'no'.";
			} else {
				msg << "Account Manager: Your character is not a staff member, please tell me another name!";
			}
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "no") && managerTalkState[2]) {
		managerTalkState[1] = false;
		managerTalkState[2] = false;
		managerData.string1.clear();
		msg << "Account Manager: What else would you like to name your character?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "yes") && managerTalkState[2]) {
		if (!IOLoginData::playerNameExists(managerData.string1)) {
			uint32_t guid = getGUID();
			if (IOLoginData::renameNamelockedPlayer(guid, managerData.accountId, managerData.string1)) {
				if (auto house = g_game.map.houses.getHouseByPlayerId(guid)) {
					house->updateOwnerName(managerData.string1);
				}

				managerTalkState[1] = true;
				managerTalkState[2] = false;
				msg << "Account Manager: Your character has been successfully renamed, you should now be able to login at it without any problems.";
			} else {
				managerTalkState[1] = false;
				managerTalkState[2] = false;
				msg << "Account Manager: Failed to change your name, please try again.";
			}
		} else {
			managerTalkState[1] = false;
			managerTalkState[2] = false;
			managerData.string1.clear();
			msg << "Account Manager: A player with that name already exists, please choose another name.";
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	msg << "Account Manager: Sorry, but I can't understand you, please try to repeat that!";
	sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
}

bool Player::accountManagerRefreshWorlds(std::ostringstream& msg)
{
	// Read from the database, not the list this process loaded at startup: a world added
	// since then is offered too.
	managerData.worlds.clear();
	if (g_game.getSharedAccountManagerWorldId() == 0) {
		return true;
	}
	Database& db = Database::getInstance();
	if (DBResult_ptr result = db.storeQuery("SELECT `id`, `name` FROM `worlds` ORDER BY `id` ASC")) {
		do {
			managerData.worlds.emplace_back(result->getNumber<uint16_t>("id"), std::string{result->getString("name")});
		} while (result->next());
	}
	// No row at all is a failed read too: the worlds table always holds this world. Never
	// fall back to this world, which would skip the world question.
	if (managerData.worlds.empty() || db.getLastErrno() != 0) {
		managerData.worlds.clear();
		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}
		msg << "The list of worlds is unavailable right now, please try again in a moment.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return false;
	}
	return true;
}

bool Player::accountManagerIsShared() const
{
	// One world only: nothing to choose, the character goes to this world.
	return g_game.getSharedAccountManagerWorldId() != 0 && managerData.worlds.size() > 1;
}

std::string Player::accountManagerWorldPrompt(std::string_view question) const
{
	std::ostringstream prompt;
	prompt << question << " Type the world name or number: ";
	bool first = true;
	for (const auto& [id, name] : managerData.worlds) {
		if (!first) {
			prompt << ", ";
		}
		prompt << id << " - '" << name << '\'';
		first = false;
	}
	prompt << '.';
	return prompt.str();
}

const std::pair<uint16_t, std::string>* Player::accountManagerParseWorld(const std::string& text) const
{
	std::string wanted = text;
	trimString(wanted);
	const bool numeric = !wanted.empty() && wanted.size() <= 5 &&
	                     std::all_of(wanted.begin(), wanted.end(), [](char c) { return c >= '0' && c <= '9'; });
	const int number = numeric ? std::stoi(wanted) : 0;
	toLowerCaseString(wanted);
	for (const auto& world : managerData.worlds) {
		if (numeric ? world.first == number : asLowerCaseString(world.second) == wanted) {
			return &world;
		}
	}
	return nullptr;
}

void Player::accountManagerAskWorld(std::ostringstream& msg)
{
	for (int8_t i = 2; i <= 14; i++) {
		managerTalkState[i] = false;
	}
	managerTalkState[13] = true;
	msg << accountManagerWorldPrompt();
}

bool Player::accountManagerAccountFull() const
{
	if (!accountManagerIsShared()) {
		return IOLoginData::getPlayersByAccountId(managerData.accountId).size() >= 15;
	}
	for (const auto& world : managerData.worlds) {
		if (IOLoginData::countAccountCharacters(managerData.accountId, world.first) < 15) {
			return false;
		}
	}
	return true;
}

bool Player::accountManagerNameTaken(const std::string& name) const
{
	// Names are unique per world. A shared Account Manager checks the name in the world
	// the owner picks, at the world step.
	return !accountManagerIsShared() && IOLoginData::playerNameExists(name);
}

void Player::accountManagerDeleteCharacter(uint32_t playerId, std::ostringstream& msg)
{
	if (playerId > 0) {
		const uint32_t ownerAccountId = IOLoginData::getAccountIdByPlayerId(playerId);
		if (!canAccountDeleteCharacter(managerData.accountId, playerId, ownerAccountId)) {
			LOG_WARN("[Security] Denied character deletion (account={}, guid={}, owner={}).",
			         managerData.accountId, playerId, ownerAccountId);
			playerId = 0;
		}
	}

	if (playerId > 1 && IOLoginData::deletePlayer(playerId, managerData.accountId, managerData.string1)) {
		msg << "Your character has been deleted.";
	} else {
		msg << "An error occurred while deleting your character. Either the character does not belong to you, is currently online, or does not exist.";
	}

	managerData.deleteCandidates.clear();
	managerTalkState[1] = true;
	for (int8_t i = 2; i <= 14; i++) {
		managerTalkState[i] = false;
	}
	sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
}

void Player::accountManagerCreateCharacter()
{
	std::ostringstream msg;
	managerTalkState[1] = true;
	for (int8_t i = 2; i <= 14; i++) {
		managerTalkState[i] = false;
	}

	// The limit counts the characters of the world the character goes to, checked again
	// here in case the account created one elsewhere since the conversation started.
	const uint16_t targetWorld = managerData.worldId != 0 ? managerData.worldId : g_game.getCurrentWorldId();
	if (g_game.isMultiWorldEnabled() && IOLoginData::countAccountCharacters(managerData.accountId, targetWorld) >= 15) {
		msg << "Your account reached the limit of 15 players in that world; you can 'delete' a character if you "
		       "want to create a new one.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	// managerData.vocationId/sex/worldId were validated by the conversation flow;
	// createPlayer re-checks name uniqueness in the world where it creates the character.
	if (IOLoginData::createPlayer(managerData.accountId, managerData.string1,
	                              static_cast<uint16_t>(managerData.vocationId), managerData.sex, managerData.worldId)) {
		msg << "Your character has been created.";
	} else {
		msg << "Your character couldn't be created, please try again.";
	}
	sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
}

void Player::handleAccountManager(const std::string& text, std::ostringstream& msg, bool& /*shouldShowHelp*/)
{
	msg << "Account Manager: ";

	if (managerData.accountId <= 1) {
		LOG_WARN("[Security] Blocked account management request for protected account (account={}).",
		         managerData.accountId);
		msg << "This account cannot be managed.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "cancel") || checkText(text, "account")) {
		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}
		msg << "Do you want to change your 'password', 'recovery key', 'character' or 'delete'?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "delete") && managerTalkState[1]) {
		if (!accountManagerRefreshWorlds(msg)) {
			return;
		}
		managerTalkState[1] = false;
		managerTalkState[2] = true;
		msg << "Which character would you like to delete?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[2]) {
		std::string tmp = text;
		trimString(tmp);
		if (!validateAndFormatPlayerName(tmp)) {
			msg << "That name contains invalid characters, try to say your name again, you might have typed it wrong.";
		} else {
			managerTalkState[2] = false;
			managerTalkState[3] = true;
			managerData.string1 = tmp;
			// Fixed now: the reply deletes one of these characters, never one renamed into
			// this name meanwhile.
			managerData.deleteCandidates = IOLoginData::getAccountCharactersByName(
			    managerData.accountId, managerData.string1, accountManagerIsShared());
			msg << "Do you really want to delete the character named " << managerData.string1
			    << "? Type 'yes' or 'no'.";
		}

		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[3]) {
		// The characters with that name, fixed when the owner named it: this world's only
		// (names are unique per world), or every world's with a shared Account Manager.
		const auto& characters = managerData.deleteCandidates;
		if (characters.size() > 1) {
			managerTalkState[3] = false;
			managerTalkState[14] = true;
			msg << "You have a character named " << managerData.string1 << " in more than one world. "
			    << accountManagerWorldPrompt("From which world should it be deleted?");
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}
		accountManagerDeleteCharacter(characters.empty() ? 0 : characters.front().first, msg);
		return;
	} else if (managerTalkState[14]) {
		const auto* chosen = accountManagerParseWorld(text);
		if (!chosen) {
			msg << "I don't know that world. " << accountManagerWorldPrompt("From which world should it be deleted?");
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}
		uint32_t playerId = 0;
		for (const auto& [guid, worldId] : managerData.deleteCandidates) {
			if (worldId == chosen->first) {
				playerId = guid;
			}
		}
		accountManagerDeleteCharacter(playerId, msg);
		return;
	} else if (checkText(text, "no") && managerTalkState[3]) {
		managerTalkState[2] = true;
		managerTalkState[3] = false;

		msg << "Tell me what character you want to delete, or type 'cancel' to go back.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());

		return;
	} else if (checkText(text, "password") && managerTalkState[1]) {
		managerTalkState[1] = false;
		managerTalkState[4] = true;
		msg << "Tell me your new password please.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[4]) {
		std::string tmp = text;
		trimString(tmp);
		if (tmp.length() < 6) {
			msg << "That password is too short, at least 6 digits are required. Please select a longer password.";
		} else {
			managerTalkState[4] = false;
			managerTalkState[5] = true;
			managerData.string1 = tmp;
			msg << "Should '" << managerData.string1 << "' be your new password? Type 'yes' or 'no'.";
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[5]) {
		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}

		if (IOLoginData::setPassword(managerData.accountId, managerData.string1)) {
			msg << "Your password has been changed.";
		} else {
			msg << "Sorry, an error occurred while changing your password. Please try again later.";
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "no") && managerTalkState[5]) {
		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}
		msg << "Then not.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "character") && managerTalkState[1]) {
		managerData.worldId = 0;
		if (!accountManagerRefreshWorlds(msg)) {
			return;
		}
		if (accountManagerAccountFull()) {
			managerTalkState[1] = true;
			for (int8_t i = 2; i <= 14; i++) {
				managerTalkState[i] = false;
			}
			msg << "Your account reached the limit of 15 players; you can {delete} a character if you want to create a new one.";
		} else {
			managerTalkState[1] = false;
			managerTalkState[6] = true;
			msg << "What would you like as your character name?";
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[6]) {
		managerData.string1 = text;
		trimString(managerData.string1);
		if (managerData.string1.length() < 4) {
			msg << "Your name you want is too short, please select a longer name.";
		} else if (managerData.string1.length() > 20) {
			msg << "The name you want is too long, please select a shorter name.";
		} else if (!validateAndFormatPlayerName(managerData.string1)) {
			msg << "That name seems to contain invalid symbols, please choose another name.";
		} else if (accountManagerNameTaken(managerData.string1)) {
			msg << "A player with that name already exists, please choose another name.";
		} else {
			std::string tmp = managerData.string1;
			toLowerCaseString(tmp);
			if (tmp != "account manager" && tmp.substr(0, 4) != "god " && tmp.substr(0, 3) != "cm " &&
			    tmp.substr(0, 3) != "gm ") {
				managerTalkState[6] = false;
				managerTalkState[7] = true;
				msg << managerData.string1 << ", are you sure? Type 'yes' or 'no'.";
			} else {
				msg << "Your character is not a staff member, please tell me another name!";
			}
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "no") && managerTalkState[7]) {
		managerTalkState[6] = true;
		managerTalkState[7] = false;
		msg << "What else would you like to name your character?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[7]) {
		managerTalkState[7] = false;
		managerTalkState[8] = true;
		msg << "Should your character be 'male' or 'female'.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[8] && (checkText(text, "female") || checkText(text, "male"))) {
		managerTalkState[8] = false;
		managerTalkState[9] = true;
		if (checkText(text, "female")) {
			msg << "A female, are you sure? Type 'yes' or 'no'.";
			;
			managerData.sex = PLAYERSEX_FEMALE;
		} else {
			msg << "A male, are you sure? Type 'yes' or 'no'.";
			managerData.sex = PLAYERSEX_MALE;
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "no") && managerTalkState[9]) {
		managerTalkState[8] = true;
		managerTalkState[9] = false;
		msg << "Tell me... would you like to be 'male' or 'female'?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[9]) {
		if (ConfigManager::getBoolean(ConfigManager::START_CHOOSEVOC)) {
			managerTalkState[9] = false;
			managerTalkState[11] = true;

			msg << "What do you want to be... ";
			bool firstPart = true;
			size_t count = 0;
			const auto& vocationsMap = g_vocations.getVocationsMap();

			for (const auto& it : vocationsMap) {
				const Vocation& voc = *it.second;
				if (voc.getFromVocation() == voc.getId() && voc.getId() != 0) {
					count++;
				}
			}

			size_t current = 0;
			for (const auto& it : vocationsMap) {
				const Vocation& voc = *it.second;
				if (voc.getFromVocation() == voc.getId() && voc.getId() != 0) {
					if (!firstPart) {
						current++;
						if (current == count) {
							msg << " or ";
						} else {
							msg << ", ";
						}
					}
					msg << voc.getVocName();
					firstPart = false;
				}
			}
			msg << ".";
		} else if (!accountManagerNameTaken(managerData.string1)) {
			managerData.vocationId = 1;
			if (accountManagerIsShared()) {
				accountManagerAskWorld(msg);
			} else {
				accountManagerCreateCharacter();
				return;
			}
		} else {
			managerTalkState[6] = true;
			managerTalkState[9] = false;
			msg << "A player with that name already exists, please choose another name.";
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[11]) {
		auto vocationIdOpt = g_vocations.getVocationId(text);
		if (vocationIdOpt.has_value()) {
			uint16_t vocationId = vocationIdOpt.value();
			Vocation* vocation = g_vocations.getVocation(vocationId);
			if (vocation && vocation->getFromVocation() == vocation->getId() && vocation->getId() != 0) {
				msg << "So you would like to be " << vocation->getVocName() << "... are you sure? Type 'yes' or 'no'.";
				managerData.vocationId = vocation->getId();
				managerTalkState[11] = false;
				managerTalkState[12] = true;
			} else {
				msg << "I don't understand what vocation you would like to be... could you please repeat it?";
			}
		} else {
			msg << "I don't understand what vocation you would like to be... could you please repeat it?";
		}

		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[12]) {
		if (!accountManagerNameTaken(managerData.string1)) {
			Vocation* vocation = g_vocations.getVocation(managerData.vocationId);
			if (!vocation) {
				managerTalkState[1] = true;
				for (int8_t i = 2; i <= 14; i++) {
					managerTalkState[i] = false;
				}
				msg << "Your character couldn't be created due to an invalid vocation, please try again.";
			} else if (accountManagerIsShared()) {
				accountManagerAskWorld(msg);
			} else {
				accountManagerCreateCharacter();
				return;
			}
		} else {
			managerTalkState[6] = true;
			managerTalkState[12] = false;
			msg << "A player with that name already exists, please choose another name.";
		}

		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "no") && managerTalkState[12]) {
		managerTalkState[11] = true;
		managerTalkState[12] = false;
		msg << "No? Then what would you like to be?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (managerTalkState[13]) {
		// World step of a shared Account Manager: the name is checked in the chosen world.
		const auto* chosen = accountManagerParseWorld(text);
		if (!chosen) {
			msg << "I don't know that world. " << accountManagerWorldPrompt();
		} else if (IOLoginData::countAccountCharacters(managerData.accountId, chosen->first) >= 15) {
			msg << "Your account reached the limit of 15 players in " << chosen->second << ". "
			    << accountManagerWorldPrompt("Choose another world, or type 'cancel'.");
		} else if (IOLoginData::playerNameExists(managerData.string1, chosen->first)) {
			managerTalkState[13] = false;
			managerTalkState[6] = true;
			msg << "A player with that name already exists in " << chosen->second << ", please choose another name.";
		} else if (chosen->first != g_game.getCurrentWorldId() && !IOLoginData::getNewPlayerDefaults(chosen->first)) {
			// Its starting town and position come from its own config.lua and map, which it
			// publishes when it starts.
			msg << chosen->second << " is not ready for new characters yet. "
			    << accountManagerWorldPrompt("Choose another world, or type 'cancel'.");
		} else {
			managerData.worldId = chosen->first;
			managerTalkState[13] = false;
			accountManagerCreateCharacter();
			return;
		}

		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "recovery key") && managerTalkState[1]) {
		managerTalkState[1] = false;
		managerTalkState[10] = true;
		msg << "Would you like a recovery key?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "yes") && managerTalkState[10]) {
		std::string recoveryKey = generateRecoveryKey(4, 4);
		if (!recoveryKey.empty() && IOLoginData::setRecoveryKey(managerData.accountId, recoveryKey)) {
			msg << "Your recovery key is: " << recoveryKey
			    << ". IMPORTANT: Write this down, it will be hashed and cannot be recovered!";
		} else {
			msg << "A recovery key could not be issued. An existing key cannot be replaced.";
		}

		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else if (checkText(text, "no") && managerTalkState[10]) {
		msg << "Then not.";
		managerTalkState[1] = true;
		for (int8_t i = 2; i <= 14; i++) {
			managerTalkState[i] = false;
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	} else {
		msg << "Please read the latest message that I have specified, I don't understand the current requested action.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}
}

bool Player::canAccountDeleteCharacter(uint32_t sessionAccountId, uint32_t targetPlayerId, uint32_t ownerAccountId)
{
	return sessionAccountId > 1 && targetPlayerId > 1 && ownerAccountId == sessionAccountId;
}

std::string Player::makeAccountRecoveryLimiterKey(std::string_view canonicalAccountName)
{
	std::string normalized = asTrimmedString(canonicalAccountName);
	if (normalized.empty()) {
		return {};
	}
	toLowerCaseString(normalized);
	return "recover:" + normalized;
}

bool Player::isAccountRecoveryAllowed(uint32_t clientIp, std::string_view canonicalAccountName)
{
	return LoginAttemptLimiter::forRecovery().allowLogin(clientIp, makeAccountRecoveryLimiterKey(canonicalAccountName));
}

void Player::recordAccountRecoveryFailure(uint32_t clientIp, std::string_view canonicalAccountName)
{
	LoginAttemptLimiter::forRecovery().recordFailure(clientIp, makeAccountRecoveryLimiterKey(canonicalAccountName));
}

void Player::recordAccountRecoverySuccess(uint32_t clientIp, std::string_view canonicalAccountName)
{
	LoginAttemptLimiter::forRecovery().recordSuccess(clientIp, makeAccountRecoveryLimiterKey(canonicalAccountName));
}

bool Player::verifyAccountRecoveryAttempt(uint32_t accId, std::string_view storedKeyHash, std::string_view recoveryKey,
                                          uint32_t clientIp, std::ostringstream& msg)
{
	if (accId <= 1) {
		LOG_WARN("[Security] Blocked recovery attempt on protected account (account={}).", accId);
		msg << "This account cannot be recovered.";
		managerTalkState[7] = false;
		managerTalkState[1] = false;
		managerData.accountName.clear();
		return false;
	}

	if (managerData.recoveryAttempts >= MAX_RECOVERY_ATTEMPTS_PER_SESSION ||
	    !isAccountRecoveryAllowed(clientIp, managerData.accountName)) {
		LOG_WARN("[Security] Denied rate-limited account recovery (account={}).", accId);
		msg << "Too many failed recovery key attempts. Recovery is temporarily locked; please try again later or contact an administrator.";
		managerTalkState[7] = false;
		managerTalkState[1] = false;
		managerData.accountName.clear();
		return false;
	}

	if (storedKeyHash.empty()) {
		msg << "This account does not have a recovery key set. Please contact an administrator.";
		managerTalkState[7] = false;
		managerTalkState[1] = false;
		managerData.accountName.clear();
		return false;
	}

	const std::string inputKeyHash = transformToSHA1Hex(recoveryKey);
	if (storedKeyHash.size() != inputKeyHash.size() ||
	    CRYPTO_memcmp(storedKeyHash.data(), inputKeyHash.data(), inputKeyHash.size()) != 0) {
		++managerData.recoveryAttempts;
		recordAccountRecoveryFailure(clientIp, managerData.accountName);
		if (managerData.recoveryAttempts >= MAX_RECOVERY_ATTEMPTS_PER_SESSION ||
		    !isAccountRecoveryAllowed(clientIp, managerData.accountName)) {
			LOG_WARN("[Security] Too many failed recovery key attempts (account={}).", accId);
			msg << "Too many failed recovery key attempts. Recovery is temporarily locked; please try again later or contact an administrator.";
			managerTalkState[7] = false;
			managerTalkState[1] = false;
			managerData.accountName.clear();
		} else {
			msg << "The recovery key you entered is incorrect. Please try again or type 'cancel' to start over.";
		}
		return false;
	}

	return true;
}

void Player::handleNewAccountManager(const std::string& text, std::ostringstream& msg, bool& /*shouldShowHelp*/)
{
	const uint32_t clientIp = getIP() != 0 ? getIP() : lastIP;
	msg << "Account Manager: ";

	if (checkText(text, "cancel")) {
		resetTalkState(0, 0);
		if (managerData.accountId > 1) {
			// A generated account number has already been issued. Resume its email prompt.
			managerTalkState[1] = true;
			managerTalkState[13] = true;
			msg << "Your account number is '" << managerData.accountName << "'. What is your email address?";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}
		managerData.string1.clear();
		managerData.string2.clear();
		managerData.accountName.clear();
		msg << "Alright, let's start over. Type 'account' to create a new account or 'recover' to recover an existing one.";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "account") && !managerTalkState[1]) {
		msg << "What would you like your password to be?";
		managerTalkState[1] = true;
		managerTalkState[2] = true;
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "recover") && !managerTalkState[1]) {
		if (managerData.recoveryAttempts >= MAX_RECOVERY_ATTEMPTS_PER_SESSION || !isAccountRecoveryAllowed(clientIp)) {
			LOG_WARN("[Security] Blocked recovery restart after reaching max failed attempts.");
			msg << "Too many failed recovery key attempts. Recovery is temporarily locked; please try again later or contact an administrator.";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}
		msg << "What is your account name or email?";
		managerTalkState[1] = true;
		managerTalkState[6] = true;
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (managerTalkState[6]) {
		if (managerData.recoveryAttempts >= MAX_RECOVERY_ATTEMPTS_PER_SESSION || !isAccountRecoveryAllowed(clientIp)) {
			msg << "Too many failed recovery key attempts. Recovery is temporarily locked; please try again later or contact an administrator.";
			managerTalkState[6] = false;
			managerTalkState[1] = false;
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		std::string tmp = text;
		trimString(tmp);

		if (tmp.length() < 3) {
			msg << "That account name or email is too short, at least 3 characters are required. Please try again.";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		const auto resolvedAccount = IOLoginData::resolveAccountNameByIdentifier(tmp);
		if (!resolvedAccount) {
			msg << "An account with that name or email does not exist, please try again or type 'account' to create a new account.";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		if (!isAccountRecoveryAllowed(clientIp, *resolvedAccount)) {
			LOG_WARN("[Security] Denied rate-limited account recovery.");
			msg << "Too many failed recovery key attempts for this account. Please try again later or contact an administrator.";
			managerTalkState[6] = false;
			managerTalkState[1] = false;
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		managerData.accountName = *resolvedAccount;
		managerTalkState[6] = false;
		managerTalkState[7] = true;
		msg << "What is your recovery key?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (managerTalkState[7]) {
		if (managerData.recoveryAttempts >= MAX_RECOVERY_ATTEMPTS_PER_SESSION ||
		    !isAccountRecoveryAllowed(clientIp, managerData.accountName)) {
			msg << "Too many failed recovery key attempts. Recovery is temporarily locked; please try again later or contact an administrator.";
			managerTalkState[7] = false;
			managerTalkState[1] = false;
			managerData.accountName.clear();
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		std::string recoveryKey = text;
		trimString(recoveryKey);

		Database& db = Database::getInstance();
		DBResult_ptr result = db.storeQuery(fmt::format("SELECT `id`, `recovery_key_hash` FROM `accounts` WHERE `name` = {:s}",
		                                                db.escapeString(managerData.accountName)));

		if (!result) {
			msg << "Account not found. Please try again or type 'cancel' to start over.";
			managerTalkState[7] = false;
			managerTalkState[6] = true;
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		const uint32_t accId = result->getNumber<uint32_t>("id");
		const std::string storedKeyHash = std::string{result->getString("recovery_key_hash")};
		if (!verifyAccountRecoveryAttempt(accId, storedKeyHash, recoveryKey, clientIp, msg)) {
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		std::string newPassword = generateSecurePassword(12);

		if (!newPassword.empty() && IOLoginData::resetPasswordWithRecoveryKey(accId, storedKeyHash, newPassword)) {
			msg << "Your account has been recovered! Your new password is: " << newPassword
			    << ". Please write it down before you logout.";
			managerTalkState[7] = false;
			managerTalkState[1] = false;
			recordAccountRecoverySuccess(clientIp, managerData.accountName);
			managerData.accountName.clear();
			managerData.recoveryAttempts = 0;
		} else {
			msg << "Sorry, an error occurred while recovering your account. Please try again later.";
			managerTalkState[7] = false;
			managerTalkState[1] = false;
			managerData.accountName.clear();
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (managerTalkState[2]) {
		std::string tmp = text;
		trimString(tmp);
		if (tmp.length() < 6) {
			msg << "That password is too short, at least 6 digits are required. Please select a longer password.";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}

		managerData.string1 = tmp;
		managerTalkState[3] = true;
		managerTalkState[2] = false;
		msg << managerData.string1 << " is it? 'yes' or 'no'?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "yes") && managerTalkState[3]) {
		if (ConfigManager::getBoolean(ConfigManager::GENERATE_ACCOUNT_NUMBER)) {
			uint32_t newAccountId = 0;
			bool accountCreated = false;
			int maxAttempts = 100;

			for (int attempt = 0; attempt < maxAttempts && !accountCreated; ++attempt) {
				managerData.accountName = std::to_string(uniform_random(2, 9)) + std::to_string(uniform_random(2, 9)) +
				                          std::to_string(uniform_random(2, 9)) + std::to_string(uniform_random(2, 9)) +
				                          std::to_string(uniform_random(2, 9)) + std::to_string(uniform_random(2, 9)) +
				                          std::to_string(uniform_random(2, 9));

				accountCreated = IOLoginData::createAccount(managerData.accountName, managerData.string1, newAccountId);
			}

			if (accountCreated) {
				managerData.accountId = newAccountId;
				accountNumber = newAccountId;

				for (int8_t i = 2; i <= 13; i++) {
					managerTalkState[i] = false;
				}
				managerTalkState[13] = true;

				msg << "Your account number is '" << managerData.accountName
				    << "'. What is your email address?";
				sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
				return;
			} else {
				msg << "Sorry, your account could not be created (all account numbers taken or system error). Please contact an administrator.";

				for (int8_t i = 2; i <= 5; i++) {
					managerTalkState[i] = false;
				}

				LOG_ERROR(fmt::format("[Error] Failed to create account after {} attempts", maxAttempts));
			}
		} else {
			msg << "What would you like your account name to be?";
			managerTalkState[3] = false;
			managerTalkState[4] = true;
		}

		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "no") && managerTalkState[3]) {
		managerTalkState[2] = true;
		managerTalkState[3] = false;
		msg << "What would you like your password to be then?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (managerTalkState[4]) {
		std::string tmp = text;
		trimString(tmp);
		if (tmp.find('@') != std::string::npos) {
			msg << "That looks like an email address. Please enter your account name only; you will be asked for your email next.";
		} else if (tmp.length() < 3) {
			msg << "That account name is too short, at least 3 characters are required. Please select a longer account name.";
		} else if (tmp.length() > 25) {
			msg << "That account name is too long, not more than 25 characters are allowed. Please select a shorter account name.";
		} else if (IOLoginData::accountNameExists(tmp)) {
			msg << "An account with that name already exists, please try another account name.";
		} else {
			std::string lowerTmp = tmp;
			std::string lowerPassword = managerData.string1;
			toLowerCaseString(lowerTmp);
			toLowerCaseString(lowerPassword);
			if (lowerTmp == lowerPassword) {
				msg << "Your account name cannot be the same as your password, please choose another one.";
			} else {
				managerData.accountName = tmp;
				managerTalkState[4] = false;
				managerTalkState[13] = true;
				msg << "What is your email address?";
			}
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (managerTalkState[13]) {
		std::string email = text;
		trimString(email);

		if (!accountManagerEmailLooksValid(email)) {
			msg << "That email address is invalid. Please enter a valid email address containing '@'.";
		} else if (email.length() > 255) {
			msg << "That email address is too long. Please enter a shorter email address.";
		} else if (IOLoginData::accountEmailExists(email) || IOLoginData::resolveAccountNameByIdentifier(email)) {
			msg << "An account with that email already exists, please try another email address.";
		} else {
			managerData.string2 = email;
			managerTalkState[13] = false;

			if (managerData.accountId != 0) {
				if (IOLoginData::setAccountEmail(managerData.accountId, managerData.string2)) {
					accountManager = ACCOUNT_MANAGER_ACCOUNT;
					managerTalkState[1] = true;

					msg << "Your account has been created, you may manage it now, but remember your account name: '"
					    << managerData.accountName << "', email: '" << managerData.string2 << "' and password: '"
					    << managerData.string1
					    << "'! If the account name is too hard to remember, please note it somewhere.";
					sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());

					std::ostringstream msgWelcome;
					msgWelcome << "Account Manager: Do you want to change your 'password', 'recovery key', 'character' or 'delete'?";
					sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msgWelcome.str());
					return;
				}

				managerTalkState[13] = true;
				msg << "Your account was created but the email could not be saved. Please try again.";
			} else {
				managerTalkState[5] = true;
				msg << "Account name '" << managerData.accountName << "' with email '" << managerData.string2
				    << "', are you sure? Type 'yes' to confirm or 'no' to cancel.";
			}
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "yes") && managerTalkState[5]) {
		uint32_t newAccountId = 0;
		if (IOLoginData::createAccount(managerData.accountName, managerData.string1, newAccountId, managerData.string2)) {
			accountManager = ACCOUNT_MANAGER_ACCOUNT;
			managerData.accountId = newAccountId;
			accountNumber = newAccountId;

			managerTalkState[1] = true;
			for (int8_t i = 2; i <= 14; i++) {
				managerTalkState[i] = false;
			}

			msg << "Your account has been created, you may manage it now, but remember your account name: '"
			    << managerData.accountName << "', email: '" << managerData.string2 << "' and password: '"
			    << managerData.string1 << "'!";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());

			std::ostringstream msgWelcome;
			msgWelcome << "Account Manager: Do you want to change your 'password', 'recovery key', 'character' or 'delete'?";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msgWelcome.str());
			return;
		}

		msg << "Your account could not be created, please try again.";
		managerTalkState[1] = false;
		for (int8_t i = 2; i <= 13; i++) {
			managerTalkState[i] = false;
		}
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	if (checkText(text, "no") && managerTalkState[5]) {
		managerTalkState[5] = false;
		managerTalkState[13] = true;
		msg << "What is your email address?";
		sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
		return;
	}

	// Allow "character" command even in NEW mode if account already exists
	if (checkText(text, "character")) {
		if (managerData.accountId > 1) {
			// Account already exists, switch to ACCOUNT mode
			managerData.worldId = 0;
			if (!accountManagerRefreshWorlds(msg)) {
				return;
			}
			accountManager = ACCOUNT_MANAGER_ACCOUNT;
			managerTalkState[1] = true;
			for (int8_t i = 2; i <= 14; i++) {
				managerTalkState[i] = false;
			}
			if (accountManagerAccountFull()) {
				msg << "Your account reached the limit of 15 players; you can 'delete' a character if you want to create a new one.";
			} else {
				managerTalkState[1] = false;
				managerTalkState[6] = true;
				msg << "What would you like as your character name?";
			}
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		} else {
			msg << "You need to create an account first. Type 'account' to create an account.";
			sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
			return;
		}
	}

	msg << "Sorry, but I can't understand you, please try to repeat that!";
	sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, msg.str());
}

void Player::manageAccount(const std::string& text)
{
	if (!isAccountManager()) {
		return;
	}

	std::ostringstream msg;
	bool shouldShowHelp = false;

	switch (accountManager) {
		case ACCOUNT_MANAGER_NAMELOCK:
			handleNamelockManager(text, msg, shouldShowHelp);
			break;

		case ACCOUNT_MANAGER_ACCOUNT:
			handleAccountManager(text, msg, shouldShowHelp);
			break;

		case ACCOUNT_MANAGER_NEW:
			handleNewAccountManager(text, msg, shouldShowHelp);
			break;

		default:
			break;
	}
}

bool Player::addOfflineTrainingTries(skills_t skill, uint64_t tries)
{
	if (tries == 0 || skill > SKILL_MAGLEVEL) {
		return false;
	}

	bool sendUpdate = false;
	bool loyaltyChanged = false;
	const auto previous = loyaltyProgress[skill];
	uint32_t oldSkillValue, newSkillValue;
	long double oldPercentToNextLevel, newPercentToNextLevel = 0;

	if (skill == SKILL_MAGLEVEL) {
		uint64_t currReqMana = vocation->getReqMana(magLevel);
		uint64_t nextReqMana = vocation->getReqMana(magLevel + 1);

		if (currReqMana >= nextReqMana) {
			return false;
		}

		oldSkillValue = magLevel;
		oldPercentToNextLevel = static_cast<long double>(manaSpent) * 100 / nextReqMana;

		g_events->eventPlayerOnGainSkillTries(this, SKILL_MAGLEVEL, tries, true);
		uint32_t currMagLevel = magLevel;

		while ((manaSpent + tries) >= nextReqMana) {
			tries -= nextReqMana - manaSpent;

			magLevel++;
			manaSpent = 0;
			loyaltyChanged |= updateLoyaltyMagic();

			g_creatureEvents->playerAdvance(this, SKILL_MAGLEVEL, magLevel - 1, magLevel);

			sendUpdate = true;
			currReqMana = nextReqMana;
			nextReqMana = vocation->getReqMana(magLevel + 1);

			if (currReqMana >= nextReqMana) {
				tries = 0;
				break;
			}
		}

		manaSpent += tries;

		if (magLevel != currMagLevel) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE, fmt::format("You advanced to magic level {:d}.", magLevel));
			sendScreenshotAndBannerUpSkill(SKILL_MAGLEVEL, magLevel);
		}

		uint8_t newPercent;
		if (nextReqMana > currReqMana) {
			newPercentToNextLevel = static_cast<long double>(manaSpent) * 100 / nextReqMana;
			newPercent = Player::getBasisPointLevel(manaSpent, nextReqMana) / 100;
		} else {
			newPercent = 0;
		}

		if (newPercent != magLevelPercent) {
			magLevelPercent = newPercent;
			sendUpdate = true;
		}

		newSkillValue = magLevel;
	} else {
		uint64_t currReqTries = vocation->getReqSkillTries(skill, skills[skill].level);
		uint64_t nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);
		if (currReqTries >= nextReqTries) {
			return false;
		}

		oldSkillValue = skills[skill].level;
		oldPercentToNextLevel = static_cast<long double>(skills[skill].tries) * 100 / nextReqTries;

		g_events->eventPlayerOnGainSkillTries(this, skill, tries, true);
		uint32_t currSkillLevel = skills[skill].level;

		while ((skills[skill].tries + tries) >= nextReqTries) {
			tries -= nextReqTries - skills[skill].tries;

			skills[skill].level++;
			skills[skill].tries = 0;
			skills[skill].percent = 0;
			loyaltyChanged |= updateLoyaltySkill(skill);

			g_creatureEvents->playerAdvance(this, skill, (skills[skill].level - 1), skills[skill].level);

			sendUpdate = true;
			currReqTries = nextReqTries;
			nextReqTries = vocation->getReqSkillTries(skill, skills[skill].level + 1);

			if (currReqTries >= nextReqTries) {
				tries = 0;
				break;
			}
		}

		skills[skill].tries += tries;

		if (currSkillLevel != skills[skill].level) {
			sendTextMessage(MESSAGE_EVENT_ADVANCE,
			                fmt::format("You advanced to {:s} level {:d}.", getSkillName(skill), skills[skill].level));
			sendScreenshotAndBannerUpSkill(skill, skills[skill].level);
		}

		uint8_t newPercent;
		if (nextReqTries > currReqTries) {
			newPercentToNextLevel = static_cast<long double>(skills[skill].tries) * 100 / nextReqTries;
			newPercent = Player::getBasisPointLevel(skills[skill].tries, nextReqTries) / 100;
		} else {
			newPercent = 0;
		}

		if (skills[skill].percent != newPercent) {
			skills[skill].percent = newPercent;
			sendUpdate = true;
		}

		newSkillValue = skills[skill].level;
	}

	loyaltyChanged |= skill == SKILL_MAGLEVEL ? updateLoyaltyMagic() : updateLoyaltySkill(skill);
	notifyLoyaltyProgress(skill, previous, loyaltyChanged);
	sendUpdate |= loyaltyChanged;
	if (sendUpdate) {
		if (skill == SKILL_MAGLEVEL) {
			sendStats();
		} else {
			sendSkills();
		}
	}

	sendTextMessage(
	    MESSAGE_EVENT_ADVANCE,
	    fmt::format(
	        "Your {:s} skill changed from level {:d} (with {:.2f}% progress towards level {:d}) to level {:d} (with {:.2f}% progress towards level {:d})",
	        ucwords(getSkillName(skill)), oldSkillValue, oldPercentToNextLevel, (oldSkillValue + 1), newSkillValue,
	        newPercentToNextLevel, (newSkillValue + 1)));
	return sendUpdate;
}

void Player::addResetCount(uint32_t count /*= 1*/)
{
	reset += count;
	Database::getInstance().executeQuery(fmt::format("UPDATE `players` SET `reset` = {:d} WHERE `id` = {:d}", reset, getGUID()));
}

void Player::addReset(uint32_t count /*= 1*/)
{
	addResetCount(count);
}

void Player::applyOfflineTraining(uint32_t trainingTime)
{
	float efficiency = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_EFFICIENCY);
	uint64_t tries = static_cast<uint64_t>(trainingTime * efficiency);
	if (tries == 0) {
		return;
	}

	if (offlineTrainingSkill == SKILL_OFFLINE_AUTO) {
		if (isSorcerer() || isDruid()) {
			float mageML = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_MAGE_ML);
			addOfflineTrainingTries(SKILL_MAGLEVEL, static_cast<uint64_t>(tries * mageML));
		} else if (isPaladin()) {
			float paladinDist = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_PALADIN_DIST);
			float paladinML = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_PALADIN_ML);
			float paladinShield = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_PALADIN_SHIELD);

			addOfflineTrainingTries(SKILL_DISTANCE, static_cast<uint64_t>(tries * paladinDist));
			addOfflineTrainingTries(SKILL_MAGLEVEL, static_cast<uint64_t>(tries * paladinML));
			addOfflineTrainingTries(SKILL_SHIELD, static_cast<uint64_t>(tries * paladinShield));
		} else if (isKnight()) {
			float knightMelee = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_KNIGHT_MELEE);
			float knightShield = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_KNIGHT_SHIELD);

			skills_t bestMelee = SKILL_SWORD;
			uint32_t maxLevel = skills[SKILL_SWORD].level;

			if (skills[SKILL_AXE].level > maxLevel) {
				maxLevel = skills[SKILL_AXE].level;
				bestMelee = SKILL_AXE;
			}

			if (skills[SKILL_CLUB].level > maxLevel) {
				maxLevel = skills[SKILL_CLUB].level;
				bestMelee = SKILL_CLUB;
			}

			addOfflineTrainingTries(bestMelee, static_cast<uint64_t>(tries * knightMelee));
			addOfflineTrainingTries(SKILL_SHIELD, static_cast<uint64_t>(tries * knightShield));
		} else if (isMonk()) {
			float monkMelee = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_MONK_MELEE);
			float monkShield = ConfigManager::getFloat(ConfigManager::OFFLINE_TRAINING_MONK_SHIELD);

			addOfflineTrainingTries(SKILL_FIST, static_cast<uint64_t>(tries * monkMelee));
			addOfflineTrainingTries(SKILL_SHIELD, static_cast<uint64_t>(tries * monkShield));
		}
	} else {
		// Manual mode
		addOfflineTrainingTries(static_cast<skills_t>(offlineTrainingSkill), tries);
	}
}

Inbox* Player::getInbox()
{
	if (!town) {
		return nullptr;
	}
	return getInbox(town->getID());
}

Inbox* Player::getInbox(uint32_t depotId)
{
	DepotLocker* depotLocker = getDepotLocker(depotId);
	if (!depotLocker) {
		return nullptr;
	}

	for (const auto& item : depotLocker->getItemList()) {
		if (item->getID() == ITEM_INBOX) {
			return static_cast<Inbox*>(item.get());
		}
	}
	return nullptr;
}

void Player::clearCooldowns()
{
	for (auto it = conditions.begin(); it != conditions.end(); ++it) {
		const auto& condition = *it;
		if (!condition) {
			continue;
		}

		ConditionType_t type = condition->getType();
		if (type == CONDITION_SPELLCOOLDOWN || type == CONDITION_SPELLGROUPCOOLDOWN) {
			uint32_t subId = condition->getSubId();
			condition->setTicks(0);
			if (type == CONDITION_SPELLGROUPCOOLDOWN) {
				sendSpellGroupCooldown(static_cast<SpellGroup_t>(subId), 0);
			} else if (subId <= std::numeric_limits<uint16_t>::max()) {
				sendSpellCooldown(static_cast<uint16_t>(subId), 0);
			}
		}
	}
}

void Player::sendCharmActivated(uint8_t charmId, const Position* soundPosition) const
{
	if (client) client->sendCharmActivated(charmId);
	const auto* sounds = g_bestiaryCharmSystem.getCharmSounds(charmId);
	if (!sounds || (sounds->castSound == 0 && sounds->impactSound == 0)) return;
	Position impactPosition = soundPosition ? *soundPosition : getPosition();
	if (!soundPosition) {
		if (auto target = getAttackedCreatureShared(); target && !target->isRemoved()) impactPosition = target->getPosition();
	}
	if (sounds->castSound != 0) g_game.addSoundEffect(getPosition(), sounds->castSound, getInstanceID(), const_cast<Player*>(this));
	if (sounds->impactSound != 0) g_game.addSoundEffect(impactPosition, sounds->impactSound, getInstanceID(), const_cast<Player*>(this));
}

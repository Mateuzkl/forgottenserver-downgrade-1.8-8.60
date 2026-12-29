#include "../otpch.h"

#include "../condition.h"
#include "../configmanager.h"
#include "../game.h"
#include "../logger.h"
#include "../player.h"
#include "../tile.h"
#include "../vocation.h"
#include "protocolgame_audit_support.h"
#include "protocolgame_owned_fixture.h"
#include "test_support.h"

extern Vocations g_vocations;

namespace {

struct RestingConfigGuard
{
	const bool premium = ConfigManager::getBoolean(ConfigManager::FREE_PREMIUM);
	const bool pz = ConfigManager::getBoolean(ConfigManager::STAMINA_PZ);
	const int64_t gain = ConfigManager::getInteger(ConfigManager::STAMINA_PZ_GAIN);
	const int64_t orange = ConfigManager::getInteger(ConfigManager::STAMINA_ORANGE_DELAY);
	const int64_t green = ConfigManager::getInteger(ConfigManager::STAMINA_GREEN_DELAY);

	~RestingConfigGuard()
	{
		ConfigManager::setBoolean(ConfigManager::FREE_PREMIUM, premium);
		ConfigManager::setBoolean(ConfigManager::STAMINA_PZ, pz);
		ConfigManager::setInteger(ConfigManager::STAMINA_PZ_GAIN, gain);
		ConfigManager::setInteger(ConfigManager::STAMINA_ORANGE_DELAY, orange);
		ConfigManager::setInteger(ConfigManager::STAMINA_GREEN_DELAY, green);
	}
};

struct RestingArea
{
	RestingConfigGuard config;
	std::shared_ptr<Player> player = std::make_shared<Player>(nullptr);
	std::shared_ptr<StaticTile> tile = std::make_shared<StaticTile>(100, 100, 7);
	const int64_t today = time(nullptr) / 86400;

	RestingArea()
	{
		if (g_vocations.getVocations().empty()) {
			CHECK(initLogger());
			CHECK(g_vocations.loadFromXml());
		}
		ConfigManager::setBoolean(ConfigManager::FREE_PREMIUM, true);
		ConfigManager::setBoolean(ConfigManager::STAMINA_PZ, true);
		ConfigManager::setInteger(ConfigManager::STAMINA_PZ_GAIN, 1);
		ConfigManager::setInteger(ConfigManager::STAMINA_ORANGE_DELAY, 1);
		ConfigManager::setInteger(ConfigManager::STAMINA_GREEN_DELAY, 5);
		player->setGroup(std::make_shared<Group>());
		CHECK(player->setVocation(1));
		tile->setFlag(TILESTATE_PROTECTIONZONE);
		player->setParent(tile.get());
		player->loadStorageValue(STORAGE_DAILY_REWARD_LAST_DAY, today);
	}

	void streak(int day)
	{
		player->loadStorageValue(STORAGE_DAILY_REWARD_STREAK, day);
		player->updateRestingArea();
	}
};

} // namespace

TEST_CASE(resting_regeneration)
{
	RestingArea area;
	auto& player = *area.player;
	player.setMaxHealth(100);
	player.setMaxMana(100);
	for (int day = 1; day <= 8; ++day) {
		area.streak(day);
		CHECK(player.getRestingAreaLevel() == std::min(day, 7));
		player.setHealth(10);
		player.setMana(10);
		ConditionRegeneration regen(CONDITIONID_DEFAULT, CONDITION_REGENERATION, 10000);
		regen.setParam(CONDITION_PARAM_HEALTHTICKS, 1000);
		regen.setParam(CONDITION_PARAM_MANATICKS, 1000);
		regen.setParam(CONDITION_PARAM_HEALTHGAIN, 3);
		regen.setParam(CONDITION_PARAM_MANAGAIN, 4);
		regen.executeCondition(&player, 1000);
		CHECK(player.getHealth() == (day < 2 ? 10 : day < 5 ? 13 : 16));
		CHECK(player.getMana() == (day < 3 ? 10u : day < 6 ? 14u : 18u));
	}
	const auto initial = player.getSoul();
	const uint32_t delay = player.getVocation()->getSoulGainTicks() * 1000u;
	player.updateRestingArea(delay - 1);
	CHECK(player.getSoul() == initial);
	player.updateRestingArea(1);
	CHECK(player.getSoul() == initial + 1);
	ConfigManager::setBoolean(ConfigManager::FREE_PREMIUM, false);
	player.updateRestingArea(delay);
	CHECK(player.getRestingAreaLevel() == 3 && player.getSoul() == initial + 1);
	player.loadStorageValue(STORAGE_DAILY_REWARD_LAST_DAY, area.today - 2);
	player.updateRestingArea();
	CHECK(player.getRestingAreaLevel() == 1);
	player.loadStorageValue(STORAGE_DAILY_REWARD_JOKER_TOKENS, 1);
	player.updateRestingArea();
	CHECK(player.getRestingAreaLevel() == 3);
	area.tile->resetFlag(TILESTATE_PROTECTIONZONE);
	player.updateRestingArea();
	CHECK(player.getRestingAreaLevel() == 0);
}

TEST_CASE(resting_unlock_timers)
{
	RestingArea area;
	auto& player = *area.player;
	player.setMaxHealth(100);
	player.setHealth(10);
	player.setMaxMana(100);
	player.setMana(10);
	ConditionRegeneration regen(CONDITIONID_DEFAULT, CONDITION_REGENERATION, 30000);
	regen.setParam(CONDITION_PARAM_HEALTHTICKS, 2000);
	regen.setParam(CONDITION_PARAM_MANATICKS, 2000);
	regen.setParam(CONDITION_PARAM_HEALTHGAIN, 3);
	regen.setParam(CONDITION_PARAM_MANAGAIN, 4);
	area.streak(1);
	regen.executeCondition(&player, 5000);
	area.streak(2);
	regen.executeCondition(&player, 1000);
	CHECK(player.getHealth() == 10);
	regen.executeCondition(&player, 1000);
	CHECK(player.getHealth() == 13);
	area.streak(3);
	regen.executeCondition(&player, 1000);
	CHECK(player.getMana() == 10);
	regen.executeCondition(&player, 1000);
	CHECK(player.getMana() == 14);
}

TEST_CASE(resting_rollback_and_delayed_soul)
{
	RestingArea area;
	auto& player = *area.player;
	player.loadStorageValue(STORAGE_DAILY_REWARD_LAST_DAY, area.today + 1);
	area.streak(7);
	CHECK(player.getRestingAreaLevel() == 7);
	const uint32_t delay = player.getVocation()->getSoulGainTicks() * 1000u;
	const auto initial = player.getSoul();
	player.updateRestingArea(4 * delay - 1);
	CHECK(player.getSoul() == initial + 3);
	player.updateRestingArea(1);
	CHECK(player.getSoul() == initial + 4);
	player.updateRestingArea(UINT32_MAX);
	CHECK(player.getSoul() == player.getVocation()->getSoulMax());
}

TEST_CASE(resting_stamina)
{
	RestingArea area;
	auto& player = *area.player;
	player.setStaminaMinutes(2100);
	area.streak(3);
	player.onChangeZone(ZONE_PROTECTION);
	player.updateStaminaRegen(60000);
	CHECK(player.getStaminaMinutes() == 2101);
	area.streak(4);
	player.updateStaminaRegen(60000);
	CHECK(player.getStaminaMinutes() == 2103);
	player.setStaminaMinutes(2519);
	player.updateStaminaRegen(299999);
	CHECK(player.getStaminaMinutes() == 2519);
	player.updateStaminaRegen(1);
	CHECK(player.getStaminaMinutes() == 2520);
}

TEST_CASE(resting_packets)
{
	RestingArea area;
	ProtocolGameOwnedFixture owned;
	auto& protocol = *owned.owner;
	ProtocolGameAuditTestAccess::bind(protocol, area.player);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	area.streak(1);
	CHECK(protocol.getCurrentBuffer()->getLength() == 0);
	ProtocolGameAuditTestAccess::effectSource(protocol, true, false, false);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	const auto packet = [&](int day) {
		protocol.getCurrentBuffer() = std::make_shared<OutputMessage>();
		area.streak(day);
		const auto& buffer = *protocol.getCurrentBuffer();
		return std::string(reinterpret_cast<const char*>(buffer.getOutputBuffer()), buffer.getLength());
	};
	const auto first = packet(2);
	CHECK(first.size() > 5 && first.substr(0, 3) == "\xA9\x01\x02");
	CHECK(first.substr(5) == "Active Resting Area Bonuses: Hit Points Regeneration.");
	CHECK(packet(2).empty());
	CHECK(packet(4).find("Double Stamina") != std::string::npos);
	CHECK(packet(7).find("Soul Points") != std::string::npos);
	area.tile->resetFlag(TILESTATE_PROTECTIONZONE);
	CHECK(packet(7) == std::string("\xA9\0\0\0\0", 5));
}

TFS_TEST_MAIN()

// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found
// in the LICENSE file.

#include "otpch.h"

#include "configmanager.h"

#include "game.h"
#include "logger.h"
#include "lua.hpp"
#include "luascript.h"
#include "monster.h"
#include "pugicast.h"
#include "tools.h"

#include <cmath>
#include <fmt/format.h>
#include <fstream>
#include <charconv>
#include <atomic>

#if LUA_VERSION_NUM >= 502
#undef lua_strlen
#define lua_strlen lua_rawlen
#endif

extern Game g_game;

namespace {

std::array<std::string, ConfigManager::String::LAST_STRING> strings = {};
// Workers (e.g. Stats) read these while the dispatcher updates settings.
// Independent scalar options do not publish other objects, so relaxed access
// provides race-free values without a mutex on every hot-path config lookup.
// Scope of the guarantee: only these scalars are atomic. `strings` and the exp
// stages are plain containers (getString returns a view into them), so they must
// only be read on the dispatcher thread. A reload is not a consistent snapshot:
// another thread can observe a mix of old and new scalar values while it runs.
std::array<std::atomic<int64_t>, ConfigManager::Integer::LAST_INTEGER> integers{};
std::array<std::atomic<bool>, ConfigManager::Boolean::LAST_BOOLEAN> booleans{};
std::array<std::atomic<float>, ConfigManager::LAST_FLOAT_CONFIG> floats{};

using ExperienceStages = std::vector<std::tuple<uint32_t, uint32_t, float>>;
ExperienceStages expStages;
ExperienceStages skillStages;
ExperienceStages magicLevelStages;

using BlockedTeleportIds = std::vector<ItemId>;
using TokenProtectionExceptions = std::vector<ItemId>;
using AutoLootMoneyIds = std::set<ItemId>;
BlockedTeleportIds blockedTeleportIds;
TokenProtectionExceptions tokenProtectionExceptions;
AutoLootMoneyIds autoLootMoneyIds;

bool loaded = false;

template <typename T>
auto getEnv(const char* envVar, T&& defaultValue)
{
	if (auto value = std::getenv(envVar)) {
		return pugi::cast<std::decay_t<T>>(value);
	}
	return defaultValue;
}

std::string getGlobalString(lua_State* L, const char* identifier, const char* defaultValue)
{
	lua_getglobal(L, identifier);
	if (!lua_isstring(L, -1)) {
		lua_pop(L, 1);
		return defaultValue;
	}

	size_t len = lua_strlen(L, -1);
	std::string ret{lua_tostring(L, -1), len};
	lua_pop(L, 1);
	return ret;
}

int64_t getGlobalInteger(lua_State* L, const char* identifier, const int64_t defaultValue = 0)
{
	lua_getglobal(L, identifier);
	if (!lua_isinteger(L, -1)) {
		lua_pop(L, 1);
		return defaultValue;
	}

	int64_t val = lua_tointeger(L, -1);
	lua_pop(L, 1);
	return val;
}

bool getGlobalBoolean(lua_State* L, const char* identifier, const bool defaultValue)
{
	lua_getglobal(L, identifier);
	if (!lua_isboolean(L, -1)) {
		if (!lua_isstring(L, -1)) {
			lua_pop(L, 1);
			return defaultValue;
		}

		size_t len = lua_strlen(L, -1);
		std::string ret{lua_tostring(L, -1), len};
		lua_pop(L, 1);
		return booleanString(ret);
	}

	int val = lua_toboolean(L, -1);
	lua_pop(L, 1);
	return val != 0;
}

void setGlobalInteger(lua_State* L, const char* identifier, lua_Integer value)
{
	lua_pushinteger(L, value);
	lua_setglobal(L, identifier);
}

void registerConfigLuaConstants(lua_State* L)
{
	setGlobalInteger(L, "TEXTCOLOR_BLACK", TEXTCOLOR_BLACK);
	setGlobalInteger(L, "TEXTCOLOR_BLUE", TEXTCOLOR_BLUE);
	setGlobalInteger(L, "TEXTCOLOR_GREEN", TEXTCOLOR_GREEN);
	setGlobalInteger(L, "TEXTCOLOR_LIGHTGREEN", TEXTCOLOR_LIGHTGREEN);
	setGlobalInteger(L, "TEXTCOLOR_DARKBROWN", TEXTCOLOR_DARKBROWN);
	setGlobalInteger(L, "TEXTCOLOR_DARKGREY", TEXTCOLOR_DARKGREY);
	setGlobalInteger(L, "TEXTCOLOR_LIGHTBLUE", TEXTCOLOR_LIGHTBLUE);
	setGlobalInteger(L, "TEXTCOLOR_MAYABLUE", TEXTCOLOR_MAYABLUE);
	setGlobalInteger(L, "TEXTCOLOR_DARKRED", TEXTCOLOR_DARKRED);
	setGlobalInteger(L, "TEXTCOLOR_DARKPURPLE", TEXTCOLOR_DARKPURPLE);
	setGlobalInteger(L, "TEXTCOLOR_BROWN", TEXTCOLOR_BROWN);
	setGlobalInteger(L, "TEXTCOLOR_GREY", TEXTCOLOR_GREY);
	setGlobalInteger(L, "TEXTCOLOR_TEAL", TEXTCOLOR_TEAL);
	setGlobalInteger(L, "TEXTCOLOR_DARKPINK", TEXTCOLOR_DARKPINK);
	setGlobalInteger(L, "TEXTCOLOR_PURPLE", TEXTCOLOR_PURPLE);
	setGlobalInteger(L, "TEXTCOLOR_DARKORANGE", TEXTCOLOR_DARKORANGE);
	setGlobalInteger(L, "TEXTCOLOR_LIGHTORANGE", TEXTCOLOR_LIGHTORANGE);
	setGlobalInteger(L, "TEXTCOLOR_RED", TEXTCOLOR_RED);
	setGlobalInteger(L, "TEXTCOLOR_PINK", TEXTCOLOR_PINK);
	setGlobalInteger(L, "TEXTCOLOR_ORANGE", TEXTCOLOR_ORANGE);
	setGlobalInteger(L, "TEXTCOLOR_DARKYELLOW", TEXTCOLOR_DARKYELLOW);
	setGlobalInteger(L, "TEXTCOLOR_YELLOW", TEXTCOLOR_YELLOW);
	setGlobalInteger(L, "TEXTCOLOR_WHITE", TEXTCOLOR_WHITE);
	setGlobalInteger(L, "TEXTCOLOR_NONE", TEXTCOLOR_NONE);

	setGlobalInteger(L, "COLOR_WHITE", TEXTCOLOR_WHITE);
	setGlobalInteger(L, "COLOR_RED", TEXTCOLOR_RED);
	setGlobalInteger(L, "COLOR_GREEN", TEXTCOLOR_GREEN);
	setGlobalInteger(L, "COLOR_BLUE", TEXTCOLOR_BLUE);
	setGlobalInteger(L, "COLOR_ORANGE", TEXTCOLOR_ORANGE);
	setGlobalInteger(L, "COLOR_YELLOW", TEXTCOLOR_YELLOW);
	setGlobalInteger(L, "COLOR_PINK", TEXTCOLOR_PINK);
	setGlobalInteger(L, "COLOR_PURPLE", TEXTCOLOR_PURPLE);
	setGlobalInteger(L, "COLOR_TEAL", TEXTCOLOR_TEAL);
	setGlobalInteger(L, "COLOR_GOLD", TEXTCOLOR_DARKYELLOW);
}

TextColor_t getLuaTextColor(lua_State* L, int index, TextColor_t defaultColor)
{
	if (lua_isinteger(L, index)) {
		const lua_Integer value = lua_tointeger(L, index);
		if (value >= 0 && value <= std::numeric_limits<uint8_t>::max()) {
			return static_cast<TextColor_t>(value);
		}
		return defaultColor;
	}

	if (lua_isstring(L, index)) {
		size_t len = lua_strlen(L, index);
		return getTextColorByName(std::string_view{lua_tostring(L, index), len}, defaultColor);
	}

	return defaultColor;
}

TextColor_t getGlobalTextColor(lua_State* L, const char* identifier, TextColor_t defaultColor)
{
	lua_getglobal(L, identifier);
	TextColor_t color = getLuaTextColor(L, -1, defaultColor);
	lua_pop(L, 1);
	return color;
}


float getGlobalFloat(lua_State* L, const char* identifier, const float defaultValue = 0.0f)
{
	lua_getglobal(L, identifier);
	if (!lua_isnumber(L, -1)) {
		lua_pop(L, 1);
		return defaultValue;
	}
	float val = static_cast<float>(lua_tonumber(L, -1));
	lua_pop(L, 1);
	return val;
}

// A missing or invalid rate keeps the normal reward. Zero turns the reward off.
float getGlobalRewardRate(lua_State* L, const char* identifier)
{
	lua_getglobal(L, identifier);
	const bool missing = lua_isnil(L, -1);
	const float rate = lua_isnumber(L, -1) ? static_cast<float>(lua_tonumber(L, -1)) : -1.0f;
	lua_pop(L, 1);
	if (std::isfinite(rate) && rate >= 0.0f) {
		return rate;
	}
	if (!missing) {
		LOG_WARN(fmt::format("[Warning - ConfigManager::load] {} must be a number from 0 up. Using 1.0.", identifier));
	}
	return 1.0f;
}

// A whole number between min and max; anything else warns and uses the default.
int64_t getGlobalIntegerInRange(lua_State* L, const char* identifier, int64_t defaultValue, int64_t min, int64_t max)
{
	lua_getglobal(L, identifier);
	const bool missing = lua_isnil(L, -1);
	const double number = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : std::nan("");
	lua_pop(L, 1);
	if (number >= static_cast<double>(min) && number <= static_cast<double>(max) && std::floor(number) == number) {
		return static_cast<int64_t>(number);
	}
	if (!missing) {
		LOG_WARN(fmt::format("[Warning - ConfigManager::load] {} must be a whole number from {} to {}. Using {}.", identifier,
		                     min, max, defaultValue));
	}
	return defaultValue;
}

ExperienceStages loadLuaStages(lua_State* L)
{
	ExperienceStages stages;

	lua_getglobal(L, "experienceStages");
	if (!lua_istable(L, -1)) {
		return {};
	}

	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		const auto tableIndex = lua_gettop(L);
		auto minLevel = Lua::getField<uint32_t>(L, tableIndex, "minlevel", 1);
		auto maxLevel = Lua::getField<uint32_t>(L, tableIndex, "maxlevel", std::numeric_limits<uint32_t>::max());
		auto multiplier = Lua::getField<float>(L, tableIndex, "multiplier", 1);
		stages.emplace_back(minLevel, maxLevel, multiplier);
		lua_pop(L, 4);
	}
	lua_pop(L, 1);

	std::ranges::sort(stages);
	return stages;
}

ExperienceStages loadLuaSkillStages(lua_State* L)
{
	ExperienceStages stages;

	lua_getglobal(L, "skillStages");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return {};
	}

	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		const auto tableIndex = lua_gettop(L);
		auto minLevel = Lua::getField<uint32_t>(L, tableIndex, "minlevel", 1);
		auto maxLevel = Lua::getField<uint32_t>(L, tableIndex, "maxlevel", std::numeric_limits<uint32_t>::max());
		auto multiplier = Lua::getField<float>(L, tableIndex, "multiplier", 1);
		stages.emplace_back(minLevel, maxLevel, multiplier);
		lua_pop(L, 4);
	}
	lua_pop(L, 1);

	std::ranges::sort(stages);
	return stages;
}

ExperienceStages loadLuaMagicLevelStages(lua_State* L)
{
	ExperienceStages stages;

	lua_getglobal(L, "magicLevelStages");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		return {};
	}

	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		const auto tableIndex = lua_gettop(L);
		auto minLevel = Lua::getField<uint32_t>(L, tableIndex, "minlevel", 0);
		auto maxLevel = Lua::getField<uint32_t>(L, tableIndex, "maxlevel", std::numeric_limits<uint32_t>::max());
		auto multiplier = Lua::getField<float>(L, tableIndex, "multiplier", 1);
		stages.emplace_back(minLevel, maxLevel, multiplier);
		lua_pop(L, 4);
	}
	lua_pop(L, 1);

	std::ranges::sort(stages);
	return stages;
}

BlockedTeleportIds loadLuaBlockedTeleportIds(lua_State* L)
{
	BlockedTeleportIds ids;

	lua_getglobal(L, "blockedTeleportIds");
	if (!lua_istable(L, -1)) {
		return {};
	}

	ids.reserve(lua_rawlen(L, -1));
	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		const auto id = static_cast<ItemId>(lua_tointeger(L, -1));
		ids.push_back(id);
		lua_pop(L, 1);
	}
	lua_pop(L, 1);
	return ids;
}

TokenProtectionExceptions loadLuaTokenProtectionExceptions(lua_State* L)
{
	TokenProtectionExceptions ids;

	lua_getglobal(L, "tokenProtectionExceptions");
	if (!lua_istable(L, -1)) {
		return {};
	}

	ids.reserve(lua_rawlen(L, -1));
	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		const auto id = static_cast<ItemId>(lua_tointeger(L, -1));
		ids.push_back(id);
		lua_pop(L, 1);
	}
	lua_pop(L, 1);
	return ids;
}

AutoLootMoneyIds parseAutoLootMoneyIds(std::string_view config)
{
	AutoLootMoneyIds ids;
	for (std::string_view str : explodeString(config, ";")) {
		if (str.empty()) {
			continue;
		}

		uint32_t id = 0;
		const auto* begin = str.data();
		const auto* end = str.data() + str.size();
		const auto [ptr, ec] = std::from_chars(begin, end, id);
		if (ec == std::errc() && ptr == end) {
			ids.insert(id);
		}
	}
	return ids;
}

} // namespace

bool ConfigManager::load()
{
	LuaStatePtr ownedL(luaL_newstate());
	if (!ownedL) {
		throw std::runtime_error("Failed to allocate memory");
	}

	lua_State* L = ownedL.get();
	luaL_openlibs(L);
	registerConfigLuaConstants(L);

	if (strings[CONFIG_FILE].empty()) {
		strings[CONFIG_FILE] = "config.lua";
	}
	if (luaL_dofile(L, getString(String::CONFIG_FILE).data())) {
		g_logger().error("{}", lua_tostring(L, -1));
		return false;
	}

	constexpr const char* serverConfigFile = "data/server_config.lua";
	if (std::ifstream customConfig(serverConfigFile); customConfig.good()) {
		if (luaL_dofile(L, serverConfigFile)) {
			g_logger().error("{}", lua_tostring(L, -1));
			return false;
		}
	}

	// parse config
	if (!loaded) { // info that must be loaded one time (unless we reset the modules involved)
		booleans[Boolean::BIND_ONLY_GLOBAL_ADDRESS] = getGlobalBoolean(L, "bindOnlyGlobalAddress", false);
		booleans[Boolean::OPTIMIZE_DATABASE] = getGlobalBoolean(L, "startupDatabaseOptimization", true);
		// The startup checks the kills table before this mode is used.
		booleans[Boolean::UNJUSTIFIED_KILLS_BY_PERIOD] = getGlobalBoolean(L, "unjustifiedKillsByPeriod", false);

		if (strings[String::IP] == "") {
			strings[String::IP] = getGlobalString(L, "ip", "127.0.0.1");
		}

		strings[String::MAP_NAME] = getGlobalString(L, "mapName", "forgotten");
		strings[String::MAP_CACHE_MODE] = getGlobalString(L, "mapCacheMode", "auto");
		strings[String::MAP_CACHE_DIRECTORY] = getGlobalString(L, "mapCacheDirectory", "data/cache/maps");
		strings[String::MAP_AUTHOR] = getGlobalString(L, "mapAuthor", "Unknown");
		strings[String::HOUSE_RENT_PERIOD] = getGlobalString(L, "houseRentPeriod", "never");

		strings[String::MYSQL_HOST] = getGlobalString(L, "mysqlHost", getEnv("MYSQL_HOST", "127.0.0.1"));
		strings[String::MYSQL_USER] = getGlobalString(L, "mysqlUser", getEnv("MYSQL_USER", "forgottenserver"));
		strings[String::MYSQL_PASS] = getGlobalString(L, "mysqlPass", getEnv("MYSQL_PASSWORD", ""));
		strings[String::MYSQL_DB] = getGlobalString(L, "mysqlDatabase", getEnv("MYSQL_DATABASE", "forgottenserver"));
		strings[String::MYSQL_SOCK] = getGlobalString(L, "mysqlSock", getEnv("MYSQL_SOCK", ""));

		integers[Integer::SQL_PORT] = getGlobalInteger(L, "mysqlPort", getEnv<uint16_t>("MYSQL_PORT", 3306));

		if (integers[Integer::GAME_PORT] == 0) {
			integers[Integer::GAME_PORT] = getGlobalInteger(L, "gameProtocolPort", 7172);
		}

		if (integers[Integer::LOGIN_PORT] == 0) {
			integers[Integer::LOGIN_PORT] = getGlobalInteger(L, "loginProtocolPort", 7171);
		}

		integers[Integer::STATUS_PORT] = getGlobalInteger(L, "statusProtocolPort", 7171);
		// The world is selected and its ports bound at startup; a reload must not change
		// the SQL scope of the running world (an unscoped house save deletes every world's items).
		booleans[Boolean::MULTI_WORLD_ENABLED] = getGlobalBoolean(L, "multiWorld", false);
		booleans[Boolean::MULTI_WORLD_LOGIN_SERVER] = getGlobalBoolean(L, "multiWorldLoginServer", true);
		integers[Integer::WORLD_ID] = std::clamp<int64_t>(getGlobalInteger(L, "worldId", 1), 1, std::numeric_limits<uint16_t>::max());
		integers[Integer::WORLD_GAME_PORT] = std::clamp<int64_t>(getGlobalInteger(L, "worldGamePort", integers[Integer::GAME_PORT]), 1, std::numeric_limits<uint16_t>::max());
		integers[Integer::WORLD_STATUS_PORT] = std::clamp<int64_t>(getGlobalInteger(L, "worldStatusPort", integers[Integer::STATUS_PORT]), 1, std::numeric_limits<uint16_t>::max());
		// Multi-world: 0 = every world serves its own Account Manager; otherwise a single
		// Account Manager, served by this world id, asks in which world a new character goes.
		integers[Integer::ACCOUNT_MANAGER_WORLD] = std::clamp<int64_t>(getGlobalInteger(L, "accountManagerWorld", 1), 0, std::numeric_limits<uint16_t>::max());
		integers[Integer::ADMIN_PORT] = getGlobalInteger(L, "adminPort", 7170); // Default admin port to 7170

		integers[Integer::MARKET_OFFER_DURATION] = getGlobalInteger(L, "marketOfferDuration", 30 * 24 * 60 * 60);
	}

	booleans[Boolean::ALLOW_CHANGEOUTFIT] = getGlobalBoolean(L, "allowChangeOutfit", true);
	booleans[Boolean::ONE_PLAYER_ON_ACCOUNT] = getGlobalBoolean(L, "onePlayerOnlinePerAccount", true);
	booleans[Boolean::AIMBOT_HOTKEY_ENABLED] = getGlobalBoolean(L, "hotkeyAimbotEnabled", true);
	booleans[Boolean::SPAWN_START_EFFECT_ENABLED] = getGlobalBoolean(L, "spawnStartEffectEnabled", true);
	booleans[Boolean::REMOVE_RUNE_CHARGES] = getGlobalBoolean(L, "removeChargesFromRunes", true);
	booleans[Boolean::REMOVE_WEAPON_AMMO] = getGlobalBoolean(L, "removeWeaponAmmunition", true);
	booleans[Boolean::REMOVE_WEAPON_CHARGES] = getGlobalBoolean(L, "removeWeaponCharges", true);
	booleans[Boolean::REMOVE_POTION_CHARGES] = getGlobalBoolean(L, "removeChargesFromPotions", true);
	booleans[Boolean::PZLOCK_SKULL_ATTACKER] = getGlobalBoolean(L, "pzLockSkullAttacker", false);
	booleans[Boolean::EXPERIENCE_FROM_PLAYERS] = getGlobalBoolean(L, "experienceByKillingPlayers", false);
	booleans[Boolean::FREE_PREMIUM] = getGlobalBoolean(L, "freePremium", false);
	booleans[Boolean::REPLACE_KICK_ON_LOGIN] = getGlobalBoolean(L, "replaceKickOnLogin", true);
	booleans[Boolean::ALLOW_CLONES] = getGlobalBoolean(L, "allowClones", false);
	booleans[Boolean::ALLOW_WALKTHROUGH] = getGlobalBoolean(L, "allowWalkthrough", true);
	booleans[Boolean::MARKET_PREMIUM] = getGlobalBoolean(L, "premiumToCreateMarketOffer", true);
	booleans[Boolean::EMOTE_SPELLS] = getGlobalBoolean(L, "emoteSpells", false);
	booleans[Boolean::STAMINA_SYSTEM] = getGlobalBoolean(L, "staminaSystem", true);
	booleans[Boolean::WARN_UNSAFE_SCRIPTS] = true;
	booleans[Boolean::CONVERT_UNSAFE_SCRIPTS] = true;
	booleans[Boolean::CLASSIC_EQUIPMENT_SLOTS] = getGlobalBoolean(L, "classicEquipmentSlots", false);
	booleans[Boolean::CLASSIC_ATTACK_SPEED] = getGlobalBoolean(L, "classicAttackSpeed", false);
	booleans[Boolean::SCRIPTS_CONSOLE_LOGS] = getGlobalBoolean(L, "showScriptsLogInConsole", true);
	booleans[Boolean::SERVER_SAVE_NOTIFY_MESSAGE] = getGlobalBoolean(L, "serverSaveNotifyMessage", true);
	booleans[Boolean::SERVER_SAVE_CLEAN_MAP] = getGlobalBoolean(L, "serverSaveCleanMap", false);
	booleans[Boolean::SERVER_SAVE_CLOSE] = getGlobalBoolean(L, "serverSaveClose", false);
	booleans[Boolean::SERVER_SAVE_SHUTDOWN] = getGlobalBoolean(L, "serverSaveShutdown", true);
	booleans[Boolean::ONLINE_OFFLINE_CHARLIST] = getGlobalBoolean(L, "showOnlineStatusInCharlist", false);
	booleans[Boolean::YELL_ALLOW_PREMIUM] = getGlobalBoolean(L, "yellAlwaysAllowPremium", false);
	booleans[Boolean::PREMIUM_TO_SEND_PRIVATE] = getGlobalBoolean(L, "premiumToSendPrivate", false);
	booleans[Boolean::FORCE_MONSTERTYPE_LOAD] = getGlobalBoolean(L, "forceMonsterTypesOnLoad", true);
	booleans[Boolean::DEFAULT_WORLD_LIGHT] = getGlobalBoolean(L, "defaultWorldLight", true);
	booleans[Boolean::HOUSE_OWNED_BY_ACCOUNT] = getGlobalBoolean(L, "houseOwnedByAccount", false);
	booleans[Boolean::CLEAN_PROTECTION_ZONES] = getGlobalBoolean(L, "cleanProtectionZones", false);
	booleans[Boolean::HOUSE_DOOR_SHOW_PRICE] = getGlobalBoolean(L, "houseDoorShowPrice", true);
	booleans[Boolean::ONLY_INVITED_CAN_MOVE_HOUSE_ITEMS] = getGlobalBoolean(L, "onlyInvitedCanMoveHouseItems", true);
	booleans[Boolean::REMOVE_ON_DESPAWN] = getGlobalBoolean(L, "removeOnDespawn", true);
	booleans[Boolean::MONSTER_OVERSPAWN] = getGlobalBoolean(L, "monsterOverspawn", false);
	booleans[Boolean::MANASHIELD_BREAKABLE] = getGlobalBoolean(L, "useBreakableManaShield", false);
	booleans[Boolean::BED_OFFLINE_TRAINING] = getGlobalBoolean(L, "bedOfflineTraining", true);
	booleans[Boolean::ALLOW_AUTO_ATTACK_WITHOUT_EXHAUSTION] =
	    getGlobalBoolean(L, "allowAutoAttackWithoutExhaustion", true);
	booleans[Boolean::POTION_CAN_EXHAUST_ITEM] = getGlobalBoolean(L, "exhaustItemAtUsePotion", true);
	booleans[Boolean::SEPARATE_RING_NECKLACE_EXHAUSTION] =
	    getGlobalBoolean(L, "separateRingNecklaceExhaustion", true);
	booleans[Boolean::ACCOUNT_MANAGER] = getGlobalBoolean(L, "accountManager", false);
	booleans[Boolean::NAMELOCK_MANAGER] = getGlobalBoolean(L, "namelockManager", false);
	booleans[Boolean::START_CHOOSEVOC] = getGlobalBoolean(L, "newPlayerChooseVoc", false);
	booleans[Boolean::GENERATE_ACCOUNT_NUMBER] = getGlobalBoolean(L, "generateAccountNumber", false);
	booleans[Boolean::CHECK_DUPLICATE_STORAGE_KEYS] = getGlobalBoolean(L, "checkDuplicateStorageKeys", false);
	booleans[Boolean::RESET_SYSTEM_ENABLED] = getGlobalBoolean(L, "resetssystem", false);
	booleans[Boolean::NPCS_USING_BANK_MONEY] = getGlobalBoolean(L, "npcsUsingBankMoney", false);
	booleans[Boolean::STAMINA_TRAINER] = getGlobalBoolean(L, "staminaTrainer", false);
	booleans[Boolean::STAMINA_PZ] = getGlobalBoolean(L, "staminaPz", false);
	booleans[Boolean::PUSH_CREATURE_ZONE] = getGlobalBoolean(L, "pushCreatureZone", false);
	booleans[Boolean::REMOVE_SUMMONS_ON_PZ] = getGlobalBoolean(L, "removeSummonsOnPz", false);
	booleans[Boolean::FAMILIAR_ENTER_PZ] = getGlobalBoolean(L, "familiarEnterPz", true);
	booleans[Boolean::TELEPORT_SUMMON] = getGlobalBoolean(L, "teleportSummon", false);
	booleans[Boolean::FORGE_SYSTEM_ENABLED] = getGlobalBoolean(L, "forgeSystemEnabled", false);
	booleans[Boolean::IMBUEMENT_SYSTEM_ENABLED] = getGlobalBoolean(L, "imbuementSystemEnabled", false);
	booleans[Boolean::MONK_VOCATION_ENABLED] = getGlobalBoolean(L, "monkVocationEnabled", false);
	booleans[Boolean::FAMILIAR_SYSTEM_ENABLED] = getGlobalBoolean(L, "familiarSystemEnabled", false);
	booleans[Boolean::WHEEL_SYSTEM_ENABLED] = getGlobalBoolean(L, "wheelSystemEnabled", false);
	booleans[Boolean::VOICE_CHAT_ENABLED] = getGlobalBoolean(L, "voiceChatEnabled", false);
	booleans[Boolean::BESTIARY_SYSTEM_ENABLED] = getGlobalBoolean(L, "bestiarySystemEnabled", false);
	booleans[Boolean::ECHO_RAID_SYSTEM_ENABLED] = getGlobalBoolean(L, "echoRaidSystemEnabled", false);
	booleans[Boolean::MARKET_SYSTEM_ENABLED] = getGlobalBoolean(L, "marketSystemEnabled", false);
	booleans[Boolean::PREY_SYSTEM_ENABLED] = getGlobalBoolean(L, "preySystemEnabled", false);
	booleans[Boolean::BATTLEPASS_SYSTEM_ENABLED] = getGlobalBoolean(L, "battlePassSystemEnabled", false);
	booleans[Boolean::WEAPON_PROFICIENCY_SYSTEM_ENABLED] = getGlobalBoolean(L, "weaponProficiencySystemEnabled", false);
	booleans[Boolean::AUGMENT_SYSTEM_ENABLED] = getGlobalBoolean(L, "augmentSystemEnabled", false);
	booleans[Boolean::MONSTER_LEVEL_ENABLED] = getGlobalBoolean(L, "monsterLevelEnabled", false);
	booleans[Boolean::MONSTER_FACTION_SYSTEM] = getGlobalBoolean(L, "monsterFactionSystem", false);
	booleans[Boolean::MONSTER_FACTION_REQUIRE_PLAYER_NEARBY] =
	    getGlobalBoolean(L, "monsterFactionRequirePlayerNearby", true);
	booleans[Boolean::MONSTER_FACTION_PREFER_PLAYERS] = getGlobalBoolean(L, "monsterFactionPreferPlayers", true);
	booleans[Boolean::LOOT_GROUPING_ENABLED] = getGlobalBoolean(L, "lootGroupingEnabled", true);
	booleans[Boolean::ALLOW_MOUNT_IN_PZ] = getGlobalBoolean(L, "allowMountInPz", false);
	booleans[Boolean::CHAIN_SYSTEM_ENABLED] = getGlobalBoolean(L, "toggleChainSystem", true);
	booleans[Boolean::MODIFY_DAMAGE_IN_K] = getGlobalBoolean(L, "modifyDamageInK", false);
	booleans[Boolean::MODIFY_EXP_IN_K] = getGlobalBoolean(L, "modifyExpInK", false);
	booleans[Boolean::DEFAULT_HEALTH_DISPLAY_PERCENT] =
	    asLowerCaseString(getGlobalString(L, "defaultHealthDisplay", "real")) == "percent";
	booleans[Boolean::ALLOW_DUAL_WIELDING] = getGlobalBoolean(L, "allowDualWielding", false);
	booleans[Boolean::RAID_SPAWN_FILE_ENABLED] = getGlobalBoolean(L, "raidSpawnFileEnabled", true);
	booleans[Boolean::POWERLAW] = getGlobalBoolean(L, "powerlaw", false);
	booleans[Boolean::ASTRA_CLIENT_ONLY] = getGlobalBoolean(L, "astraClientOnly", false);
	booleans[Boolean::FONTICAK_CLIENT_ONLY] = getGlobalBoolean(L, "fonticakClientOnly", false);
	booleans[Boolean::BLOOD_CLIENT_ONLY] = getGlobalBoolean(L, "bloodClientOnly", false);
	booleans[Boolean::ASTRA_ITEM_STATE_ENABLED] = getGlobalBoolean(L, "astraItemStateEnabled", false);
	booleans[Boolean::MELEE_WEAPON_SWING_MARKS_ENABLED] =
	    getGlobalBoolean(L, "meleeWeaponSwingMarksEnabled", true);
	booleans[Boolean::HIRELING_SYSTEM_ENABLED] = getGlobalBoolean(L, "hirelingSystemEnabled", false);
	booleans[Boolean::ASTRA_HIRELING_PROTOCOL_ENABLED] =
	    getGlobalBoolean(L, "astraHirelingProtocolEnabled", false);
	booleans[Boolean::COLORIZED_LOOT_VALUE] = getGlobalBoolean(L, "enableColorizedLootValue", false);
	booleans[Boolean::ITEM_TIER_DISPLAY] = getGlobalBoolean(L, "enableItemTierDisplay", false);
	booleans[Boolean::ITEM_UPGRADE_CLASSIFICATION] = getGlobalBoolean(L, "enableItemUpgradeClassification", false);
	booleans[Boolean::QUICK_LOOT_ENABLED] = getGlobalBoolean(L, "enableQuickLoot", false);
	booleans[Boolean::QUICK_LOOT_ALLOW_ORDINARY_BOSSES] =
	    getGlobalBoolean(L, "quickLootAllowOrdinaryBosses", true);
	booleans[Boolean::LOYALTY_SYSTEM_ENABLED] = getGlobalBoolean(L, "loyaltySystemEnabled", false);
	booleans[Boolean::LOYALTY_COUNT_FREE_PREMIUM] = getGlobalBoolean(L, "loyaltyCountFreePremium", true);
	booleans[Boolean::LOYALTY_SKILL_BONUS_ENABLED] = getGlobalBoolean(L, "loyaltySkillBonusEnabled", true);
	booleans[Boolean::TASK_HUNTING_SYSTEM_ENABLED] = getGlobalBoolean(L, "taskHuntingSystemEnabled", false);
	booleans[Boolean::BOUNTY_TASKS_ENABLED] = getGlobalBoolean(L, "bountyTasksEnabled", false);
	booleans[Boolean::WEEKLY_TASKS_ENABLED] = getGlobalBoolean(L, "weeklyTasksEnabled", false);
	booleans[Boolean::SOULPIT_SYSTEM_ENABLED] = getGlobalBoolean(L, "soulpitSystemEnabled", false);
	booleans[Boolean::SOULSEALS_SYSTEM_ENABLED] = getGlobalBoolean(L, "soulsealsSystemEnabled", false);

	// Normalize: if task hunting is off, dependent features are also off
	if (!booleans[Boolean::TASK_HUNTING_SYSTEM_ENABLED]) {
		booleans[Boolean::BOUNTY_TASKS_ENABLED] = false;
		booleans[Boolean::WEEKLY_TASKS_ENABLED] = false;
		booleans[Boolean::SOULSEALS_SYSTEM_ENABLED] = false;
	}
	// Stress Reactor
	booleans[Boolean::STRESS_TEST] = getGlobalBoolean(L, "stressTest", false);
	booleans[Boolean::STRESS_TEST_SEND] = getGlobalBoolean(L, "stressTestSend", true);
	booleans[Boolean::STRESS_TEST_SCHEDULE] = getGlobalBoolean(L, "stressTestSchedule", true);
	booleans[Boolean::STRESS_TEST_STAGGERED] = getGlobalBoolean(L, "stressTestStaggered", true);
	booleans[Boolean::STRESS_TEST_MIXED] = getGlobalBoolean(L, "stressTestMixed", true);
	booleans[Boolean::STRESS_TEST_CANCEL] = getGlobalBoolean(L, "stressTestCancel", true);
	booleans[Boolean::STRESS_TEST_CONCURRENT_PUSH] = getGlobalBoolean(L, "stressTestConcurrentPush", true);
	booleans[Boolean::STRESS_TEST_CONCURRENT_SCHEDULE] = getGlobalBoolean(L, "stressTestConcurrentSchedule", true);
	booleans[Boolean::STRESS_TEST_HEAP_ORDER] = getGlobalBoolean(L, "stressTestHeapOrder", true);
	booleans[Boolean::STRESS_TEST_UNIQUE_IDS] = getGlobalBoolean(L, "stressTestUniqueIds", true);
	booleans[Boolean::STRESS_TEST_MOVE_ONLY] = getGlobalBoolean(L, "stressTestMoveOnly", true);
	booleans[Boolean::STRESS_TEST_EXPIRATION] = getGlobalBoolean(L, "stressTestExpiration", true);
	booleans[Boolean::STRESS_TEST_BURST] = getGlobalBoolean(L, "stressTestBurst", true);
	booleans[Boolean::STRESS_TEST_REENTRANCY] = getGlobalBoolean(L, "stressTestReentrancy", true);
	booleans[Boolean::STRESS_TEST_SHUTDOWN_PENDING] = getGlobalBoolean(L, "stressTestShutdownPending", true);
	booleans[Boolean::STRESS_TEST_CANCEL_EXTERNAL] = getGlobalBoolean(L, "stressTestCancelExternal", true);
	booleans[Boolean::STRESS_TEST_EXCEPTION] = getGlobalBoolean(L, "stressTestException", true);
	booleans[Boolean::STRESS_TEST_BENCHMARK] = getGlobalBoolean(L, "stressTestBenchmark", true);
	booleans[Boolean::STRESS_TEST_INSPECTION] = getGlobalBoolean(L, "stressTestInspection", true);
	booleans[Boolean::STRESS_TEST_MIXED_DELAYS] = getGlobalBoolean(L, "stressTestMixedDelays", true);
	booleans[Boolean::STRESS_TEST_LEAK] = getGlobalBoolean(L, "stressTestLeak", true);
	booleans[Boolean::STRESS_TEST_SHUTDOWN_SEND] = getGlobalBoolean(L, "stressTestShutdownSend", true);
	booleans[Boolean::CLEAVE_SYSTEM_ENABLED] = getGlobalBoolean(L, "cleavesystem", true);
	booleans[Boolean::CHARACTER_BAZAAR_ENABLED] = getGlobalBoolean(L, "characterBazaarEnabled", false);
	booleans[Boolean::RELOAD_COMMAND_ENABLED] = getGlobalBoolean(L, "reloadCommandEnabled", true);
	booleans[Boolean::GAME_STORE_ENABLED] = getGlobalBoolean(L, "gameStore", true);
	booleans[Boolean::LUA_CREATURE_USERDATA_CACHE] = getGlobalBoolean(L, "luaCreatureUserdataCache", false);
	booleans[Boolean::LUA_CREATURE_USERDATA_CACHE_STATS] = getGlobalBoolean(L, "luaCreatureUserdataCacheStats", false);

	integers[Integer::CLEAVE_DEFAULT_PERCENT] = std::clamp<int64_t>(getGlobalInteger(L, "cleaveDefaultPercent", 30), 0, 100);
	integers[Integer::CLEAVE_FIST_PERCENT] = std::clamp<int64_t>(getGlobalInteger(L, "cleaveFistPercent", 20), 0, 100);
	integers[Integer::CHARACTER_BAZAAR_MIN_LEVEL] = std::max<int64_t>(1, getGlobalInteger(L, "characterBazaarMinLevel", 50));
	integers[Integer::CHARACTER_BAZAAR_MIN_PRICE] = std::max<int64_t>(1, getGlobalInteger(L, "characterBazaarMinPrice", 100));
	integers[Integer::CHARACTER_BAZAAR_AUCTION_FEE] = std::max<int64_t>(0, getGlobalInteger(L, "characterBazaarAuctionFee", 50));
	integers[Integer::CHARACTER_BAZAAR_COMMISSION_PERCENT] =
	    std::clamp<int64_t>(getGlobalInteger(L, "characterBazaarCommissionPercent", 10), 0, 100);
	integers[Integer::CHARACTER_BAZAAR_MIN_DURATION_HOURS] =
	    std::max<int64_t>(1, getGlobalInteger(L, "characterBazaarMinDurationHours", 24));
	integers[Integer::CHARACTER_BAZAAR_MAX_DURATION_DAYS] =
	    std::max<int64_t>(1, getGlobalInteger(L, "characterBazaarMaxDurationDays", 7));
	integers[Integer::STORE_XP_BOOST_PERCENT] =
	    std::clamp<int64_t>(getGlobalInteger(L, "storeXpBoostPercent", 50), 1, 255);
	integers[Integer::STORE_XP_BOOST_DEFAULT_DURATION] =
	    std::clamp<int64_t>(getGlobalInteger(L, "storeXpBoostDefaultDuration", 3600), 60,
	                        std::numeric_limits<uint16_t>::max());

	// Admin Config
	booleans[Boolean::ADMIN_LOCALHOST_ONLY] = getGlobalBoolean(L, "adminLocalhostOnly", true);
	booleans[Boolean::ADMIN_REQUIRE_LOGIN] = getGlobalBoolean(L, "adminRequireLogin", true);
	booleans[Boolean::ADMIN_LOGS] = getGlobalBoolean(L, "adminLogs", false);
	booleans[Boolean::LOG_TO_FILE] = getGlobalBoolean(L, "logToFile", false);
	booleans[Boolean::STARTUP_PROGRESS_BAR] = getGlobalBoolean(L, "startupProgressBar", true);
	booleans[Boolean::STARTUP_DETAILED_LOGS] = getGlobalBoolean(L, "startupDetailedLogs", false);
	booleans[Boolean::CONSOLE_COLORS] = getGlobalBoolean(L, "consoleColors", true);
	booleans[Boolean::SLOW_TASK_WARNING] = getGlobalBoolean(L, "slowTaskWarning", false);
	booleans[Boolean::PERFORMANCE_METRICS_ENABLED] = getGlobalBoolean(L, "performanceMetricsEnabled", false);
	booleans[Boolean::STATS_MONITOR_ENABLED] = getGlobalBoolean(L, "statsEnabled", false);

	strings[String::DEFAULT_PRIORITY] = getGlobalString(L, "defaultPriority", "high");
	strings[String::LOG_LEVEL] = getGlobalString(L, "logLevel", "info");
	strings[String::SERVER_NAME] = getGlobalString(L, "serverName", "");
	strings[String::OWNER_NAME] = getGlobalString(L, "ownerName", "");
	strings[String::OWNER_EMAIL] = getGlobalString(L, "ownerEmail", "");
	strings[String::URL] = getGlobalString(L, "url", "");
	strings[String::LOCATION] = getGlobalString(L, "location", "");
	strings[String::MOTD] = getGlobalString(L, "motd", "");
	strings[String::WORLD_TYPE] = getGlobalString(L, "worldType", "pvp");
	const std::string defaultWorldName = getGlobalString(L, "serverName", "Forgotten");
	const std::string defaultWorldLocation = getGlobalString(L, "location", "South America");
	const std::string defaultWorldIp = getGlobalString(L, "ip", "127.0.0.1");
	strings[String::WORLD_NAME] = getGlobalString(L, "worldName", defaultWorldName.c_str());
	strings[String::WORLD_LOCATION] = getGlobalString(L, "worldLocation", defaultWorldLocation.c_str());
	strings[String::WORLD_IP] = getGlobalString(L, "worldIp", defaultWorldIp.c_str());
	strings[String::NPC_SYSTEM] = getGlobalString(L, "npcSystem", "tfs");
	strings[String::DUAL_WIELDING_MODE] = getGlobalString(L, "dualWieldingMode", "allweapons");
	strings[String::RAID_SPAWNFILE_DIRECTORY] = getGlobalString(L, "raidSpawnFileDirectory", "data/raids");

	Monster::despawnRange = getGlobalInteger(L, "deSpawnRange", 2);
	Monster::despawnRadius = getGlobalInteger(L, "deSpawnRadius", 50);

	integers[Integer::MAX_PLAYERS] = getGlobalInteger(L, "maxPlayers");
	integers[Integer::PZ_LOCKED] = getGlobalInteger(L, "pzLocked", 60000);
	integers[Integer::DEFAULT_DESPAWNRANGE] = Monster::despawnRange;
	integers[Integer::DEFAULT_DESPAWNRADIUS] = Monster::despawnRadius;
	integers[Integer::DEFAULT_WALKTOSPAWNRADIUS] = getGlobalInteger(L, "walkToSpawnRadius", 15);
	integers[Integer::FAMILIAR_TELEPORT_RANGE] = getGlobalInteger(L, "familiarTeleportRange", 15);
	integers[Integer::RATE_EXPERIENCE] = getGlobalInteger(L, "rateExp", 5);
	integers[Integer::RATE_SKILL] = getGlobalInteger(L, "rateSkill", 3);
	integers[Integer::RATE_LOOT] = getGlobalInteger(L, "rateLoot", 2);
	integers[Integer::RATE_MAGIC] = getGlobalInteger(L, "rateMagic", 3);
	integers[Integer::RATE_SPAWN] = getGlobalInteger(L, "rateSpawn", 1);
	integers[Integer::SPAWN_MULTIPLIER] = getGlobalInteger(L, "spawnMultiplier", 1);
	integers[Integer::RATE_START_EFFECT] = getGlobalInteger(L, "timeStartEffect", 4200);
	integers[Integer::RATE_BETWEEN_EFFECT] = getGlobalInteger(L, "timeBetweenTeleportEffects", 1400);
	integers[Integer::HOUSE_LEVEL] = getGlobalInteger(L, "houseLevel", 150);
	integers[Integer::HOUSE_PRICE] = getGlobalInteger(L, "housePriceEachSQM", 1000);
	integers[Integer::KILLS_TO_RED] = getGlobalInteger(L, "killsToRedSkull", 3);
	integers[Integer::KILLS_TO_BLACK] = getGlobalInteger(L, "killsToBlackSkull", 6);
	integers[Integer::ACTIONS_DELAY_INTERVAL] = getGlobalInteger(L, "timeBetweenActions", 200);
	integers[Integer::EX_ACTIONS_DELAY_INTERVAL] = getGlobalInteger(L, "timeBetweenExActions", 1000);
	integers[Integer::NECKLACE_DELAY_INTERVAL] = getGlobalInteger(L, "timeBetweenNecklace", 500);
	integers[Integer::RING_DELAY_INTERVAL] = getGlobalInteger(L, "timeBetweenRing", 500);
	integers[Integer::EXHAUST_POTION_INTERVAL] = getGlobalInteger(L, "exhaustPotionMiliSeconds", 1500);
	integers[Integer::MAX_MESSAGEBUFFER] = getGlobalInteger(L, "maxMessageBuffer", 4);
	integers[Integer::KICK_AFTER_MINUTES] = getGlobalInteger(L, "kickIdlePlayerAfterMinutes", 15);
	integers[Integer::PROTECTION_LEVEL] = getGlobalInteger(L, "protectionLevel", 1);
	integers[Integer::DEATH_LOSE_PERCENT] = getGlobalInteger(L, "deathLosePercent", -1);
	integers[Integer::STATUSQUERY_TIMEOUT] = getGlobalInteger(L, "statusTimeout", 5000);
	integers[Integer::FRAG_TIME] = getGlobalInteger(L, "timeToDecreaseFrags", 24 * 60 * 60);
	integers[Integer::RED_SKULL_DAY_KILLS] = getGlobalInteger(L, "redSkullDayKills", 3);
	integers[Integer::RED_SKULL_WEEK_KILLS] = getGlobalInteger(L, "redSkullWeekKills", 5);
	integers[Integer::RED_SKULL_MONTH_KILLS] = getGlobalInteger(L, "redSkullMonthKills", 10);
	integers[Integer::RED_SKULL_DURATION] = getGlobalInteger(L, "redSkullDuration", 30 * 24 * 60 * 60);
	integers[Integer::BLACK_SKULL_DAY_KILLS] = getGlobalInteger(L, "blackSkullDayKills", 6);
	integers[Integer::BLACK_SKULL_WEEK_KILLS] = getGlobalInteger(L, "blackSkullWeekKills", 10);
	integers[Integer::BLACK_SKULL_MONTH_KILLS] = getGlobalInteger(L, "blackSkullMonthKills", 20);
	integers[Integer::BLACK_SKULL_DURATION] = getGlobalInteger(L, "blackSkullDuration", 45 * 24 * 60 * 60);
	integers[Integer::REVENGE_TIME] = getGlobalInteger(L, "revengeTime", 7 * 24 * 60 * 60);
	integers[Integer::WHITE_SKULL_TIME] = getGlobalInteger(L, "whiteSkullTime", 15 * 60);
	integers[Integer::STAIRHOP_DELAY] = getGlobalInteger(L, "stairJumpExhaustion", 2000);
	integers[Integer::EXP_SHARE_RANGE] = getGlobalInteger(L, "experienceShareRange", 30);
	integers[Integer::EXP_SHARE_FLOORS] = getGlobalInteger(L, "experienceShareFloors", 1);
	integers[Integer::EXP_FROM_PLAYERS_LEVEL_RANGE] = getGlobalInteger(L, "expFromPlayersLevelRange", 75);
	integers[Integer::MAX_PACKETS_PER_SECOND] = getGlobalInteger(L, "maxPacketsPerSecond", 25);
	integers[Integer::BRUTEFORCE_ACCOUNT_FAILURES] = getGlobalInteger(L, "bruteForceAccountFailures", 5);
	integers[Integer::BRUTEFORCE_IP_FAILURES] = getGlobalInteger(L, "bruteForceIpFailures", 20);
	integers[Integer::BRUTEFORCE_BLOCK_SECONDS] = getGlobalInteger(L, "bruteForceBlockSeconds", 300);
	integers[Integer::SERVER_SAVE_NOTIFY_DURATION] = getGlobalInteger(L, "serverSaveNotifyDuration", 5);
	integers[Integer::YELL_MINIMUM_LEVEL] = getGlobalInteger(L, "yellMinimumLevel", 2);
	integers[Integer::MINIMUM_LEVEL_TO_SEND_PRIVATE] = getGlobalInteger(L, "minimumLevelToSendPrivate", 1);
	integers[Integer::VIP_FREE_LIMIT] = getGlobalInteger(L, "vipFreeLimit", 20);
	integers[Integer::VIP_PREMIUM_LIMIT] = getGlobalInteger(L, "vipPremiumLimit", 100);
	integers[Integer::DEPOT_FREE_LIMIT] = getGlobalInteger(L, "depotFreeLimit", 2000);
	integers[Integer::DEPOT_PREMIUM_LIMIT] = getGlobalInteger(L, "depotPremiumLimit", 15000);
	integers[Integer::PROTECTION_TIME] = getGlobalInteger(L, "protectionTime", 10);
	integers[Integer::STAMINA_REGEN_MINUTE] = getGlobalInteger(L, "timeToRegenMinuteStamina", 3 * 60);
	integers[Integer::STAMINA_REGEN_PREMIUM] = getGlobalInteger(L, "timeToRegenMinutePremiumStamina", 6 * 60);
	integers[Integer::STAMINA_PZ_GAIN] = getGlobalInteger(L, "staminaPzGain", 1);
	integers[Integer::STAMINA_ORANGE_DELAY] = getGlobalInteger(L, "staminaOrangeDelay", 1);
	integers[Integer::STAMINA_GREEN_DELAY] = getGlobalInteger(L, "staminaGreenDelay", 5);
	integers[Integer::STAMINA_TRAINER_DELAY] = getGlobalInteger(L, "staminaTrainerDelay", 5);
	integers[Integer::STAMINA_TRAINER_GAIN] = getGlobalInteger(L, "staminaTrainerGain", 1);
	strings[String::STAMINATRAINER_NAMES] = getGlobalString(L, "staminaTrainerNames", "");
	integers[Integer::HEALTH_GAIN_COLOUR] = getGlobalInteger(L, "healthGainColour", TEXTCOLOR_MAYABLUE);
	integers[Integer::MANA_GAIN_COLOUR] = getGlobalInteger(L, "manaGainColour", TEXTCOLOR_MAYABLUE);
	integers[Integer::MANA_LOSS_COLOUR] = getGlobalInteger(L, "manaLossColour", TEXTCOLOR_BLUE);
	integers[Integer::DEFAULT_EXP_COLOR] = getGlobalTextColor(L, "defaultExpColor", TEXTCOLOR_WHITE);
	integers[Integer::MAX_PROTOCOL_OUTFITS] = getGlobalInteger(L, "maxProtocolOutfits", 255);
	integers[Integer::MAX_ADDON_ATTRIBUTES] = getGlobalInteger(L, "maxAddonAttributes", 3);
	integers[Integer::MOVE_CREATURE_INTERVAL] = getGlobalInteger(L, "MOVE_CREATURE_INTERVAL", MOVE_CREATURE_INTERVAL);
	integers[Integer::RANGE_MOVE_CREATURE_INTERVAL] =
	    getGlobalInteger(L, "RANGE_MOVE_CREATURE_INTERVAL", RANGE_MOVE_CREATURE_INTERVAL);
	integers[Integer::RANGE_USE_WITH_CREATURE_INTERVAL] =
	    getGlobalInteger(L, "RANGE_USE_WITH_CREATURE_INTERVAL", RANGE_USE_WITH_CREATURE_INTERVAL);
	integers[Integer::RANGE_MOVE_ITEM_INTERVAL] =
	    getGlobalInteger(L, "RANGE_MOVE_ITEM_INTERVAL", RANGE_MOVE_ITEM_INTERVAL);
	integers[Integer::RANGE_USE_ITEM_INTERVAL] =
	    getGlobalInteger(L, "RANGE_USE_ITEM_INTERVAL", RANGE_USE_ITEM_INTERVAL);
	integers[Integer::RANGE_USE_ITEM_EX_INTERVAL] =
	    getGlobalInteger(L, "RANGE_USE_ITEM_EX_INTERVAL", RANGE_USE_ITEM_EX_INTERVAL);
	integers[Integer::RANGE_ROTATE_ITEM_INTERVAL] =
	    getGlobalInteger(L, "RANGE_ROTATE_ITEM_INTERVAL", RANGE_ROTATE_ITEM_INTERVAL);
	integers[Integer::PLAYER_SPEED_PER_LEVEL] = getGlobalInteger(L, "playerSpeedPerLevel", 2);
	integers[Integer::PLAYER_MIN_SPEED] = getGlobalInteger(L, "playerMinSpeed", 120);
	integers[Integer::PLAYER_MAX_SPEED] = getGlobalInteger(L, "playerMaxSpeed", 900);
	integers[Integer::MAX_GOD_SPEED] = getGlobalInteger(L, "maxGodSpeed", 5000);

	integers[Integer::REWARD_CHEST_EXPIRE_DAYS] = getGlobalInteger(L, "rewardChestExpireDays", 7);

	floats[REWARD_BASE_RATE] = getGlobalFloat(L, "rewardBaseRate", 1.0f);
	floats[REWARD_RATE_DAMAGE_DONE] = getGlobalFloat(L, "rewardRateDamageDone", 1.0f);
	floats[REWARD_RATE_DAMAGE_TAKEN] = getGlobalFloat(L, "rewardRateDamageTaken", 1.0f);
	floats[REWARD_RATE_HEALING_DONE] = getGlobalFloat(L, "rewardRateHealingDone", 1.0f);
	floats[OFFLINE_TRAINING_EFFICIENCY] = getGlobalFloat(L, "offlineTrainingEfficiency", 0.5f);
	floats[OFFLINE_TRAINING_MAGE_ML] = getGlobalFloat(L, "offlineTrainingMageML", 1.0f);
	floats[OFFLINE_TRAINING_PALADIN_DIST] = getGlobalFloat(L, "offlineTrainingPaladinDist", 0.5f);
	floats[OFFLINE_TRAINING_PALADIN_ML] = getGlobalFloat(L, "offlineTrainingPaladinML", 0.25f);
	floats[OFFLINE_TRAINING_PALADIN_SHIELD] = getGlobalFloat(L, "offlineTrainingPaladinShield", 0.25f);
	floats[OFFLINE_TRAINING_KNIGHT_MELEE] = getGlobalFloat(L, "offlineTrainingKnightMelee", 0.5f);
	floats[OFFLINE_TRAINING_KNIGHT_SHIELD] = getGlobalFloat(L, "offlineTrainingKnightShield", 0.5f);
	floats[OFFLINE_TRAINING_MONK_MELEE] = getGlobalFloat(L, "offlineTrainingMonkMelee", 0.5f);
	floats[OFFLINE_TRAINING_MONK_SHIELD] = getGlobalFloat(L, "offlineTrainingMonkShield", 0.5f);

	floats[FORGE_FATAL_A] = getGlobalFloat(L, "forgeFatalA", 0.05f);
	floats[FORGE_FATAL_B] = getGlobalFloat(L, "forgeFatalB", 0.4f);
	floats[FORGE_FATAL_C] = getGlobalFloat(L, "forgeFatalC", 0.05f);
	floats[FORGE_DODGE_A] = getGlobalFloat(L, "forgeDodgeA", 0.0307576f);
	floats[FORGE_DODGE_B] = getGlobalFloat(L, "forgeDodgeB", 0.440697f);
	floats[FORGE_DODGE_C] = getGlobalFloat(L, "forgeDodgeC", 0.026f);
	floats[FORGE_MOMENTUM_A] = getGlobalFloat(L, "forgeMomentumA", 0.05f);
	floats[FORGE_MOMENTUM_B] = getGlobalFloat(L, "forgeMomentumB", 1.9f);
	floats[FORGE_MOMENTUM_C] = getGlobalFloat(L, "forgeMomentumC", 0.05f);
	floats[FORGE_TRANSCENDENCE_A] = getGlobalFloat(L, "forgeTranscendenceA", 0.0127f);
	floats[FORGE_TRANSCENDENCE_B] = getGlobalFloat(L, "forgeTranscendenceB", 0.1070f);
	floats[FORGE_TRANSCENDENCE_C] = getGlobalFloat(L, "forgeTranscendenceC", 0.0073f);
	floats[BOOSTED_EXP_MULTIPLIER] = getGlobalFloat(L, "boostedExpMultiplier", 2.0f);
	floats[BOOSTED_LOOT_MULTIPLIER] = getGlobalFloat(L, "boostedLootMultiplier", 2.0f);
	floats[BOOSTED_SPAWN_MULTIPLIER] = getGlobalFloat(L, "boostedSpawnMultiplier", 0.5f);
	floats[WEAPON_PROFICIENCY_EXPERIENCE_GAIN_MULTIPLIER] =
	    getGlobalFloat(L, "weaponProficiencyExperienceGainMultiplier", 0.01f);
	floats[RATE_HUNTING_TASK_POINTS] = getGlobalRewardRate(L, "rateHuntingTaskPoints");
	floats[RATE_BOUNTY_TASK_EXPERIENCE] = getGlobalRewardRate(L, "rateBountyTaskExperience");
	floats[RATE_BOUNTY_TASK_POINTS] = getGlobalRewardRate(L, "rateBountyTaskPoints");
	floats[RATE_WEEKLY_KILL_TASK_EXPERIENCE] = getGlobalRewardRate(L, "rateWeeklyKillTaskExperience");
	floats[RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE] = getGlobalRewardRate(L, "rateWeeklyDeliveryTaskExperience");
	floats[RATE_WEEKLY_TASK_POINTS] = getGlobalRewardRate(L, "rateWeeklyTaskPoints");
	floats[RATE_WEEKLY_TASK_SOULSEALS] = getGlobalRewardRate(L, "rateWeeklyTaskSoulseals");
	integers[Integer::BOOSTED_BOSS_LOOT_BONUS] = getGlobalInteger(L, "boostedBossLootBonus", 250);
	integers[Integer::BOOSTED_BOSS_KILL_BONUS] = getGlobalInteger(L, "boostedBossKillBonus", 3);

	// Stress Reactor
	integers[Integer::STRESS_TEST_COUNT] = getGlobalInteger(L, "stressTestCount", 10000);
	integers[Integer::STRESS_TEST_THREADS] = getGlobalInteger(L, "stressTestThreads", 8);
	integers[Integer::STRESS_TEST_SEND_COUNT] = getGlobalInteger(L, "stressTestSendCount", 10000);
	integers[Integer::STRESS_TEST_SCHEDULE_COUNT] = getGlobalInteger(L, "stressTestScheduleCount", 10000);
	integers[Integer::STRESS_TEST_STAGGERED_COUNT] = getGlobalInteger(L, "stressTestStaggeredCount", 10000);
	integers[Integer::STRESS_TEST_MIXED_COUNT] = getGlobalInteger(L, "stressTestMixedCount", 10000);
	integers[Integer::STRESS_TEST_CANCEL_COUNT] = getGlobalInteger(L, "stressTestCancelCount", 10000);
	integers[Integer::STRESS_TEST_CONCURRENT_PUSH_COUNT] = getGlobalInteger(L, "stressTestConcurrentPushCount", 10000);
	integers[Integer::STRESS_TEST_CONCURRENT_SCHEDULE_COUNT] = getGlobalInteger(L, "stressTestConcurrentScheduleCount", 10000);
	integers[Integer::STRESS_TEST_HEAP_ORDER_COUNT] = getGlobalInteger(L, "stressTestHeapOrderCount", 5000);
	integers[Integer::STRESS_TEST_UNIQUE_IDS_COUNT] = getGlobalInteger(L, "stressTestUniqueIdsCount", 10000);
	integers[Integer::STRESS_TEST_MOVE_ONLY_COUNT] = getGlobalInteger(L, "stressTestMoveOnlyCount", 1000);
	integers[Integer::STRESS_TEST_EXPIRATION_COUNT] = getGlobalInteger(L, "stressTestExpirationCount", 10000);
	integers[Integer::STRESS_TEST_BURST_COUNT] = getGlobalInteger(L, "stressTestBurstCount", 10000);
	integers[Integer::STRESS_TEST_CONCURRENT_PUSH_THREADS] = getGlobalInteger(L, "stressTestConcurrentPushThreads", 8);
	integers[Integer::STRESS_TEST_CONCURRENT_SCHEDULE_THREADS] = getGlobalInteger(L, "stressTestConcurrentScheduleThreads", 8);
	integers[Integer::STRESS_TEST_UNIQUE_IDS_THREADS] = getGlobalInteger(L, "stressTestUniqueIdsThreads", 8);
	integers[Integer::STRESS_TEST_REENTRANCY_COUNT] = getGlobalInteger(L, "stressTestReentrancyCount", 1000);
	integers[Integer::STRESS_TEST_SHUTDOWN_PENDING_COUNT] = getGlobalInteger(L, "stressTestShutdownPendingCount", 10000);
	integers[Integer::STRESS_TEST_CANCEL_EXTERNAL_COUNT] = getGlobalInteger(L, "stressTestCancelExternalCount", 10000);
	integers[Integer::STRESS_TEST_CANCEL_EXTERNAL_THREADS] = getGlobalInteger(L, "stressTestCancelExternalThreads", 8);
	integers[Integer::STRESS_TEST_EXCEPTION_COUNT] = getGlobalInteger(L, "stressTestExceptionCount", 10000);
	integers[Integer::STRESS_TEST_INSPECTION_COUNT] = getGlobalInteger(L, "stressTestInspectionCount", 100);
	integers[Integer::STRESS_TEST_MIXED_DELAYS_COUNT] = getGlobalInteger(L, "stressTestMixedDelaysCount", 10000);
	integers[Integer::STRESS_TEST_LEAK_COUNT] = getGlobalInteger(L, "stressTestLeakCount", 10000);
	integers[Integer::STRESS_TEST_SHUTDOWN_SEND_COUNT] = getGlobalInteger(L, "stressTestShutdownSendCount", 10000);

	floats[COMBAT_CHAIN_SKILL_FORMULA_AXE] = getGlobalFloat(L, "combatChainSkillFormulaAxe", 0.9f);
	floats[COMBAT_CHAIN_SKILL_FORMULA_CLUB] = getGlobalFloat(L, "combatChainSkillFormulaClub", 0.7f);
	floats[COMBAT_CHAIN_SKILL_FORMULA_SWORD] = getGlobalFloat(L, "combatChainSkillFormulaSword", 1.1f);
	floats[COMBAT_CHAIN_SKILL_FORMULA_FIST] = getGlobalFloat(L, "combatChainSkillFormulaFist", 1.0f);
	floats[COMBAT_CHAIN_SKILL_FORMULA_DISTANCE] = getGlobalFloat(L, "combatChainSkillFormulaDistance", 0.9f);
	floats[COMBAT_CHAIN_SKILL_FORMULA_WANDS_AND_RODS] = getGlobalFloat(L, "combatChainSkillFormulaWandsAndRods", 1.0f);
	floats[POWER_LAW_EXPONENT] = getGlobalFloat(L, "powerLawExponent", 0.3f);
	if (floats[POWER_LAW_EXPONENT] <= 0.0f) {
		LOG_WARN(fmt::format(
		    "[Warning - ConfigManager::load] powerLawExponent ({}) is <= 0, using default 0.3f",
		    floats[POWER_LAW_EXPONENT].load(std::memory_order_relaxed)));
		floats[POWER_LAW_EXPONENT] = 0.3f;
	}

	integers[Integer::NEW_PLAYER_SPAWN_POS_X] = getGlobalInteger(L, "newPlayerSpawnPosX", 0);
	integers[Integer::NEW_PLAYER_SPAWN_POS_Y] = getGlobalInteger(L, "newPlayerSpawnPosY", 0);
	integers[Integer::NEW_PLAYER_SPAWN_POS_Z] = getGlobalInteger(L, "newPlayerSpawnPosZ", 7);
	integers[Integer::NEW_PLAYER_TOWN_ID] = getGlobalInteger(L, "newPlayerTownId", 1);
	integers[Integer::NEW_PLAYER_LEVEL] = getGlobalInteger(L, "newPlayerLevel", 1);
	integers[Integer::NEW_PLAYER_MAGIC_LEVEL] = getGlobalInteger(L, "newPlayerMagicLevel", 0);
	integers[Integer::NEW_PLAYER_HEALTH] = getGlobalInteger(L, "newPlayerHealth", 150);
	integers[Integer::NEW_PLAYER_MANA] = getGlobalInteger(L, "newPlayerMana", 60);
	integers[Integer::NEW_PLAYER_CAP] = getGlobalInteger(L, "newPlayerCap", 400);
	integers[Integer::MAX_ALLOWED_ON_A_DUMMY] = getGlobalInteger(L, "maxAllowedOnADummy", 5);
	integers[Integer::RATE_EXERCISE_TRAINING_SPEED] = getGlobalInteger(L, "rateExerciseTrainingSpeed", 1.0);
	integers[Integer::OFFLINE_TRAINING_THRESHOLD] = getGlobalInteger(L, "offlineTrainingThreshold", 600);
	integers[Integer::BOSS_DEFAULT_TIME_TO_FIGHT_AGAIN] = getGlobalInteger(L, "bossDefaultTimeToFightAgain", 20 * 60 * 60);
	integers[Integer::BOSS_DEFAULT_TIME_TO_DEFEAT] = getGlobalInteger(L, "bossDefaultTimeToDefeat", 10 * 60);

	integers[Integer::STATS_DUMP_INTERVAL] = getGlobalInteger(L, "statsDumpInterval", 30);
	integers[Integer::STATS_SLOW_LOG_TIME] = getGlobalInteger(L, "statsSlowLogTime", 10);
	integers[Integer::STATS_VERY_SLOW_LOG_TIME] = getGlobalInteger(L, "statsVerySlowLogTime", 50);

	expStages = loadLuaStages(L);
	expStages.shrink_to_fit();

	skillStages = loadLuaSkillStages(L);
	skillStages.shrink_to_fit();

	magicLevelStages = loadLuaMagicLevelStages(L);
	magicLevelStages.shrink_to_fit();

	blockedTeleportIds = loadLuaBlockedTeleportIds(L);
	tokenProtectionExceptions = loadLuaTokenProtectionExceptions(L);

	// AutoLoot Config
	booleans[Boolean::AUTOLOOT_ENABLED] = getGlobalBoolean(L, "Autoloot_enabled", true);
	booleans[Boolean::AUTOLOOT_AUTO_BANK] = getGlobalBoolean(L, "AutoBank", true);
	booleans[Boolean::AUTOLOOT_GOLD_POUCH] = getGlobalBoolean(L, "AutoLootGoldPouch", true);
	strings[String::AUTOLOOT_BLOCKIDS] = getGlobalString(L, "AutoLoot_BlockIDs", "");
	strings[String::AUTOLOOT_MONEYIDS] = getGlobalString(L, "AutoLoot_MoneyIDs", "3031;3035;3043;32724");
	autoLootMoneyIds = parseAutoLootMoneyIds(strings[String::AUTOLOOT_MONEYIDS]);
	integers[Integer::AUTOLOOT_MAXITEMS_FREE] = getGlobalInteger(L, "AutoLoot_MaxItemFree", 5);
	integers[Integer::AUTOLOOT_MAXITEMS_PREMIUM] = getGlobalInteger(L, "AutoLoot_MaxItemPremium", 10);

	// Guild War Config
	integers[Integer::GUILD_WAR_MIN_FRAG_LIMIT] = getGlobalInteger(L, "guildWarMinFragLimit", 10);
	integers[Integer::GUILD_WAR_MAX_FRAG_LIMIT] = getGlobalInteger(L, "guildWarMaxFragLimit", 1000);
	integers[Integer::COMBAT_CHAIN_DELAY] = getGlobalInteger(L, "combatChainDelay", 50);
	integers[Integer::COMBAT_CHAIN_TARGETS] = getGlobalInteger(L, "combatChainTargets", 5);
	integers[Integer::DUAL_WIELDING_SPEED_RATE] = getGlobalInteger(L, "dualWieldingSpeedRate", 200);
	integers[Integer::DUAL_WIELDING_DAMAGE_RATE] = getGlobalInteger(L, "dualWieldingDamageRate", 60);
	booleans[Boolean::GUILD_WAR_ANNOUNCE_KILLS] = getGlobalBoolean(L, "guildWarAnnounceKills", true);

	// Raid Spawn Config
	integers[Integer::RAID_SPAWN_FILE_SPAWNTIME] = getGlobalInteger(L, "raidSpawnFileSpawntime", 60);
	integers[Integer::RAID_SPAWN_FILE_RADIUS] = getGlobalInteger(L, "raidSpawnFileRadius", 1);
	integers[Integer::RAID_SPAWN_FILE_DIRECTION] = getGlobalInteger(L, "raidSpawnFileDirection", 2);
	integers[Integer::POWER_LAW_SKILL_THRESHOLD] = getGlobalInteger(L, "powerLawSkillThreshold", 0);
	integers[Integer::POWER_LAW_MAGIC_THRESHOLD] = getGlobalInteger(L, "powerLawMagicThreshold", 0);
	integers[Integer::AUGMENT_INCREASED_DAMAGE_PERCENT] = getGlobalInteger(L, "augmentIncreasedDamagePercent", 5);
	integers[Integer::AUGMENT_POWERFUL_IMPACT_PERCENT] = getGlobalInteger(L, "augmentPowerfulImpactPercent", 7);
	integers[Integer::AUGMENT_STRONG_IMPACT_PERCENT] = getGlobalInteger(L, "augmentStrongImpactPercent", 10);
	integers[Integer::QUICK_LOOT_MAX_CORPSES] = getGlobalInteger(L, "quickLootMaxCorpses", 30);
	integers[Integer::LOYALTY_POINTS_PER_DAY] = getGlobalIntegerInRange(L, "loyaltyPointsPerDay", 1, 1, 100);
	integers[Integer::LOYALTY_MAX_BONUS_PERCENT] = getGlobalIntegerInRange(L, "loyaltyMaxBonusPercent", 50, 0, 50);
	integers[Integer::TASK_BOARD_ACTION_COOLDOWN_MS] =
	    std::max<int64_t>(0, getGlobalInteger(L, "taskBoardActionCooldownMs", 150));
	integers[Integer::ECHO_RAID_PORTAL_SPAWN_NUMERATOR] =
	    getGlobalInteger(L, "echoRaidPortalSpawnNumerator", 100);
	integers[Integer::ECHO_RAID_PORTAL_SPAWN_DENOMINATOR] =
	    getGlobalInteger(L, "echoRaidPortalSpawnDenominator", 200000);
	integers[Integer::BATTLEPASS_REWARD_MAX_STEP] = getGlobalInteger(L, "battlePassRewardMaxStep", 50);
	integers[Integer::BATTLEPASS_SHOP_UNLOCK_STEP] = getGlobalInteger(L, "battlePassShopUnlockStep", 50);

	strings[String::ADMIN_PASSWORD] = getGlobalString(L, "adminPassword", "");
	strings[String::ADMIN_ENCRYPTION] = getGlobalString(L, "adminEncryption", "");
	strings[String::ADMIN_ENCRYPTION_DATA] = getGlobalString(L, "adminEncryptionData", "");
	integers[Integer::ADMIN_CONNECTIONS_LIMIT] = getGlobalInteger(L, "adminConnectionsLimit", 1);

	// Connection Limits
	integers[Integer::MAX_CONNECTIONS] = getGlobalInteger(L, "maxConnections", 2000);
	integers[Integer::MAX_CONNECTIONS_PER_IP] = getGlobalInteger(L, "maxConnectionsPerIP", 10);
	integers[Integer::NETWORK_THREADS] = getGlobalInteger(L, "networkThreads", 2);
	integers[Integer::CONNECTION_RATE_LIMIT_ALLOWED] = getGlobalInteger(L, "connectionRateLimitAllowed", 10);
	integers[Integer::CONNECTION_RATE_LIMIT_MS] = getGlobalInteger(L, "connectionRateLimitMS", 500);

	// Reactor Limits
	integers[Integer::REACTOR_MAX_TASKS_PER_CYCLE] =
	    std::clamp<int64_t>(getGlobalInteger(L, "reactorMaxTasksPerCycle", 1000),
	                        0, std::numeric_limits<uint32_t>::max());
	integers[Integer::REACTOR_TIME_BUDGET_MS] =
	    std::clamp<int64_t>(getGlobalInteger(L, "reactorTimeBudgetMS", 25), 0, 1000);
	integers[Integer::REACTOR_MAX_INBOX_SIZE] =
	    std::clamp<int64_t>(getGlobalInteger(L, "reactorMaxInboxSize", 100000), 1, 10'000'000);

	loaded = true;
	// ownedL destructor calls lua_close via LuaStateDeleter

	return true;
}

bool ConfigManager::getBoolean(Boolean what)
{
	if (what >= Boolean::LAST_BOOLEAN) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::getBoolean] Accessing invalid index: {}", static_cast<int>(what)));
		return false;
	}
	return booleans[what].load(std::memory_order_relaxed);
}

std::string_view ConfigManager::getString(String what)
{
	if (what >= String::LAST_STRING) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::getString] Accessing invalid index: {}", static_cast<int>(what)));
		return "";
	}
	return strings[what];
}

int64_t ConfigManager::getInteger(Integer what)
{
	if (what >= Integer::LAST_INTEGER) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::getInteger] Accessing invalid index: {}", static_cast<int>(what)));
		return 0;
	}
	return integers[what].load(std::memory_order_relaxed);
}

float ConfigManager::getExperienceStage(uint32_t level)
{
	auto it = std::find_if(expStages.begin(), expStages.end(), [level](auto&& stage) {
		auto&& [minLevel, maxLevel, _] = stage;
		return level >= minLevel && level <= maxLevel;
	});

	if (it == expStages.end()) {
		return getInteger(Integer::RATE_EXPERIENCE);
	}

	return std::get<2>(*it);
}

float ConfigManager::getSkillStage(uint32_t level)
{
	auto it = std::find_if(skillStages.begin(), skillStages.end(), [level](auto&& stage) {
		auto&& [minLevel, maxLevel, _] = stage;
		return level >= minLevel && level <= maxLevel;
	});

	if (it == skillStages.end()) {
		return getInteger(Integer::RATE_SKILL);
	}

	return std::get<2>(*it);
}

float ConfigManager::getMagicLevelStage(uint32_t level)
{
	auto it = std::find_if(magicLevelStages.begin(), magicLevelStages.end(), [level](auto&& stage) {
		auto&& [minLevel, maxLevel, _] = stage;
		return level >= minLevel && level <= maxLevel;
	});

	if (it == magicLevelStages.end()) {
		return getInteger(Integer::RATE_MAGIC);
	}

	return std::get<2>(*it);
}

bool ConfigManager::setBoolean(Boolean what, bool value)
{
	if (what >= Boolean::LAST_BOOLEAN) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::setBoolean] Accessing invalid index: {}", static_cast<int>(what)));
		return false;
	}

	booleans[what].store(value, std::memory_order_relaxed);
	return true;
}

bool ConfigManager::setString(String what, std::string_view value)
{
	if (what >= String::LAST_STRING) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::setString] Accessing invalid index: {}", static_cast<int>(what)));
		return false;
	}

	strings[what] = value;
	if (what == String::AUTOLOOT_MONEYIDS) {
		autoLootMoneyIds = parseAutoLootMoneyIds(strings[what]);
	}
	return true;
}

bool ConfigManager::setInteger(Integer what, int64_t value)
{
	if (what >= Integer::LAST_INTEGER) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::setInteger] Accessing invalid index: {}", static_cast<int>(what)));
		return false;
	}

	integers[what].store(value, std::memory_order_relaxed);
	return true;
}

float ConfigManager::getFloat(float_config_t what)
{
	if (what >= LAST_FLOAT_CONFIG) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::getFloat] Accessing invalid index: {}", static_cast<int>(what)));
		return 0.0f;
	}
	return floats[what].load(std::memory_order_relaxed);
}

bool ConfigManager::setFloat(float_config_t what, float value)
{
	if (what >= LAST_FLOAT_CONFIG) {
		LOG_WARN(
		    fmt::format("[Warning - ConfigManager::setFloat] Accessing invalid index: {}", static_cast<int>(what)));
		return false;
	}
	floats[what].store(value, std::memory_order_relaxed);
	return true;
}

const BlockedTeleportIds& ConfigManager::getBlockedTeleportIds() { return blockedTeleportIds; }

const TokenProtectionExceptions& ConfigManager::getTokenProtectionExceptions() { return tokenProtectionExceptions; }

const AutoLootMoneyIds& ConfigManager::getAutoLootMoneyIds() { return autoLootMoneyIds; }

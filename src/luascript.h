// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_LUASCRIPT_H
#define FS_LUASCRIPT_H

#include "database.h"
#include "enums.h"
#include "logger.h"
#include "observer_ptr.h"
#include "position.h"
#include "spectators.h"

#include <algorithm>
#include <memory>

#if LUA_VERSION_NUM >= 502
#ifndef LUA_COMPAT_ALL
#ifndef LUA_COMPAT_MODULE
#define luaL_register(L, libname, l) (luaL_newlib(L, l), lua_pushvalue(L, -1), lua_setglobal(L, libname))
#endif
#undef lua_equal
#define lua_equal(L, i1, i2) lua_compare(L, (i1), (i2), LUA_OPEQ)
#endif
#endif

enum LuaDataType
{
	LuaData_Unknown,

	LuaData_Item,
	LuaData_Container,
	LuaData_Teleport,
	LuaData_Creature,
	LuaData_Player,
	LuaData_Monster,
	LuaData_Npc,
	LuaData_NpcType,
	LuaData_Tile,
	LuaData_Condition,

	LuaData_Combat,
	LuaData_ChatChannel,
	LuaData_Group,
	LuaData_Guild,
	LuaData_House,
	LuaData_ItemType,
	LuaData_ModalWindow,
	LuaData_MonsterType,
	LuaData_NetworkMessage,
	LuaData_Party,
	LuaData_Vocation,
	LuaData_Town,
	LuaData_LuaVariant,
	LuaData_Position,

	LuaData_Outfit,
	LuaData_Loot,
	LuaData_MonsterSpell,
	LuaData_Spell,
	LuaData_Action,
	LuaData_TalkAction,
	LuaData_CreatureEvent,
	LuaData_MoveEvent,
	LuaData_GlobalEvent,
	LuaData_Weapon,

	LuaData_XMLDocument,
	LuaData_XMLNode,
	LuaData_Zone,
	LuaData_KV,
};

template <class T>
inline constexpr LuaDataType LuaDataTypeByClass = LuaData_Unknown;

#define NEW_LUA_DATA_TYPE(CLASS) \
	template <> \
	inline constexpr LuaDataType LuaDataTypeByClass<CLASS> = LuaData_##CLASS; \
	template <> \
	inline constexpr LuaDataType LuaDataTypeByClass<const CLASS> = LuaData_##CLASS;

class Action;
class AreaCombat;
class Combat;
class ChatChannel;
class Condition;
class Container;
class Container;
class Creature;
class CreatureEvent;
class Cylinder;
class GlobalEvent;
class Guild;
class House;
class InstantSpell;
class Item;
class ItemType;
class KV;
class Loot;
class LuaScriptInterface;
class LuaVariant;
class Monster;
class MonsterSpell;
class MonsterType;
class MoveEvent;
class NetworkMessage;
class Npc;
class NpcType;
class Party;
class Player;
class RuneSpell;
class SpectatorVec;
class Spell;
class TalkAction;
class Teleport;
class Thing;
class Tile;
class Town;
class Vocation;
class Weapon;
class WeaponDistance;
class WeaponMelee;
class WeaponWand;
class Zone;
class Game;

struct Group;
struct LootBlock;
struct ModalWindow;
struct Mount;
struct Outfit;
struct Position;

using Combat_ptr = std::shared_ptr<Combat>;

using XMLDocument = pugi::xml_document;
using XMLNode = pugi::xml_node;

extern Game g_game;

inline constexpr int32_t EVENT_ID_LOADING = 1;
inline constexpr int32_t EVENT_ID_USER = 1000;

NEW_LUA_DATA_TYPE(Item)
NEW_LUA_DATA_TYPE(Container)
NEW_LUA_DATA_TYPE(Teleport)
NEW_LUA_DATA_TYPE(Creature)
NEW_LUA_DATA_TYPE(Player)
NEW_LUA_DATA_TYPE(Monster)
NEW_LUA_DATA_TYPE(Npc)
NEW_LUA_DATA_TYPE(NpcType)
NEW_LUA_DATA_TYPE(Tile)
NEW_LUA_DATA_TYPE(Condition)

NEW_LUA_DATA_TYPE(Combat)
NEW_LUA_DATA_TYPE(ChatChannel)
NEW_LUA_DATA_TYPE(Group)
NEW_LUA_DATA_TYPE(Guild)
NEW_LUA_DATA_TYPE(House)
NEW_LUA_DATA_TYPE(ItemType)
NEW_LUA_DATA_TYPE(ModalWindow)
NEW_LUA_DATA_TYPE(MonsterType)
NEW_LUA_DATA_TYPE(NetworkMessage)
NEW_LUA_DATA_TYPE(Party)
NEW_LUA_DATA_TYPE(Vocation)
NEW_LUA_DATA_TYPE(Town)
NEW_LUA_DATA_TYPE(Position)

NEW_LUA_DATA_TYPE(LuaVariant)

NEW_LUA_DATA_TYPE(Outfit)
NEW_LUA_DATA_TYPE(Loot)
NEW_LUA_DATA_TYPE(MonsterSpell)
NEW_LUA_DATA_TYPE(Spell)
NEW_LUA_DATA_TYPE(Action)
NEW_LUA_DATA_TYPE(TalkAction)
NEW_LUA_DATA_TYPE(CreatureEvent)
NEW_LUA_DATA_TYPE(MoveEvent)
NEW_LUA_DATA_TYPE(GlobalEvent)
NEW_LUA_DATA_TYPE(Weapon)

template <>
inline constexpr LuaDataType LuaDataTypeByClass<WeaponMelee> = LuaData_Weapon;
template <>
inline constexpr LuaDataType LuaDataTypeByClass<const WeaponMelee> = LuaData_Weapon;

template <>
inline constexpr LuaDataType LuaDataTypeByClass<WeaponDistance> = LuaData_Weapon;
template <>
inline constexpr LuaDataType LuaDataTypeByClass<const WeaponDistance> = LuaData_Weapon;

template <>
inline constexpr LuaDataType LuaDataTypeByClass<WeaponWand> = LuaData_Weapon;
template <>
inline constexpr LuaDataType LuaDataTypeByClass<const WeaponWand> = LuaData_Weapon;

NEW_LUA_DATA_TYPE(XMLDocument)
NEW_LUA_DATA_TYPE(XMLNode)
NEW_LUA_DATA_TYPE(Zone)

struct LuaTimerEventDesc
{
	int32_t scriptId = -1;
	int32_t function = -1;
	std::vector<int32_t> parameters;
	// Parallel to `parameters`: the creature ID a creature argument had when
	// addEvent ran (unsafe-script conversion), nullopt when none was captured.
	// A captured 0 (a creature not yet placed, e.g. in Monster:onSpawn) is kept
	// as 0 and resolves to nil, as before. Owned by the timer, so no Lua code
	// can change which creature the callback receives; the argument's userdata
	// may be shared with other holders.
	std::vector<std::optional<uint32_t>> creatureIds;
	uint32_t eventId = 0;
	uint32_t effectSourceId = 0;
	std::string origin;

	LuaTimerEventDesc() = default;
	LuaTimerEventDesc(LuaTimerEventDesc&& other) = default;
};

class ScriptEnvironment
{
public:
	ScriptEnvironment();
	~ScriptEnvironment();

	// non-copyable
	ScriptEnvironment(const ScriptEnvironment&) = delete;
	ScriptEnvironment& operator=(const ScriptEnvironment&) = delete;

	void resetEnv();

	void setScriptId(int32_t scriptId, LuaScriptInterface* scriptInterface);
	bool setCallbackId(int32_t callbackId, LuaScriptInterface* scriptInterface);

	int32_t getScriptId() const { return scriptId; }
	int32_t getCallbackId() const { return callbackId; }
	LuaScriptInterface* getScriptInterface() { return interface; }
	void setScriptInterface(LuaScriptInterface* scriptInterface) { interface = scriptInterface; }

	void setTimerEvent(std::string origin = {})
	{
		timerEvent = true;
		timerEventOrigin = std::move(origin);
	}
	const std::string& getTimerEventOrigin() const { return timerEventOrigin; }

	void getEventInfo(int32_t& scriptId, LuaScriptInterface*& scriptInterface, int32_t& callbackId,
	                  bool& timerEvent) const;

	void addTempItem(const std::shared_ptr<Item>& item);
	static void removeTempItem(Item* item);
	uint32_t addThing(Thing* thing);
	void insertItem(uint32_t uid, Item* item);

	// Per-environment. These used to be static, so a nested environment resetting
	// wiped the DB results of every outer environment still mid-execution.
	DBResult_ptr getResultByID(uint32_t id);
	uint32_t addResult(DBResult_ptr res);
	bool removeResult(uint32_t id);

	void setNpc(Npc* npc);
	void setNpc(const std::shared_ptr<Npc>& npc) { curNpc = npc.get(); }
	Npc* getNpc() const { return curNpc; }

	Thing* getThingByUID(uint32_t uid);
	Creature* getCreatureByUID(uint32_t uid);
	Item* getItemByUID(uint32_t uid);
	Container* getContainerByUID(uint32_t uid);
	void removeItemByUID(uint32_t uid);

private:
	using StorageMap = std::unordered_map<uint32_t, int32_t>;
	using DBResultMap = std::unordered_map<uint32_t, DBResult_ptr>;

	ObserverPtr<LuaScriptInterface> interface;

	// for npc scripts
	ObserverPtr<Npc> curNpc = nullptr;

	// temporary item list
	static std::multimap<ScriptEnvironment*, std::shared_ptr<Item>> tempItems;

public:
	static void clearTempItems();

	// local item map
	std::unordered_map<uint32_t, ObserverPtr<Item>> localMap; // items managed by tempItems
	std::vector<std::shared_ptr<Creature>> localCreatureRefs;
	uint32_t lastUID = std::numeric_limits<uint16_t>::max();

	// script file id
	int32_t scriptId;
	int32_t callbackId;
	bool timerEvent;
	std::string timerEventOrigin;
	bool hasOpenTransaction = false;

	// result map
	uint32_t lastResultId = 0;
	DBResultMap tempResults;
};

#define reportErrorFunc(L, a) LuaScriptInterface::reportError(__FUNCTION__, a, L, true)

enum class LuaErrorCode
{
	PLAYER_NOT_FOUND,
	CREATURE_NOT_FOUND,
	ITEM_NOT_FOUND,
	THING_NOT_FOUND,
	TILE_NOT_FOUND,
	HOUSE_NOT_FOUND,
	COMBAT_NOT_FOUND,
	CONDITION_NOT_FOUND,
	AREA_NOT_FOUND,
	CONTAINER_NOT_FOUND,
	VARIANT_NOT_FOUND,
	VARIANT_UNKNOWN,
	SPELL_NOT_FOUND,
	CALLBACK_NOT_FOUND,
};

struct LuaStateDeleter {
	void operator()(lua_State* L) const { lua_close(L); }
};
using LuaStatePtr = std::unique_ptr<lua_State, LuaStateDeleter>;

class LuaScriptInterface
{
public:
	explicit LuaScriptInterface(std::string_view interfaceName);
	virtual ~LuaScriptInterface();

	// non-copyable
	LuaScriptInterface(const LuaScriptInterface&) = delete;
	LuaScriptInterface& operator=(const LuaScriptInterface&) = delete;

	virtual bool initState();
	bool reInitState();

	int32_t loadFile(std::string_view file, Npc* npc = nullptr);
	int32_t loadFile(std::string_view file, const std::shared_ptr<Npc>& npc);

	std::string_view getFileById(int32_t scriptId);
	const std::string& getFileByIdForStats(int32_t scriptId);
	int32_t getEvent(std::string_view eventName);
	int32_t getEvent();
	int32_t getMetaEvent(std::string_view globalName, std::string_view eventName);
	void removeEvent(int32_t scriptId);

	// Depth of the nested script environment stack. Bounds every access below.
	static constexpr int32_t SCRIPT_ENV_COUNT = 16;

	// Returns the innermost reserved environment. 63 call sites dereference the
	// result unconditionally, so this must never return nullptr; on a bounds
	// violation it clamps and reports instead, which keeps a release build out of
	// the array's tail rather than trading one bug for 63 null dereferences.
	static ScriptEnvironment* getScriptEnv()
	{
		assert(scriptEnvIndex >= 0 && scriptEnvIndex < SCRIPT_ENV_COUNT);
		if (scriptEnvIndex < 0 || scriptEnvIndex >= SCRIPT_ENV_COUNT) {
			reportScriptEnvOutOfBounds(__func__, scriptEnvIndex);
			return scriptEnv + std::clamp(scriptEnvIndex, 0, SCRIPT_ENV_COUNT - 1);
		}
		return scriptEnv + scriptEnvIndex;
	}

	static bool hasScriptEnv() { return scriptEnvIndex >= 0 && scriptEnvIndex < SCRIPT_ENV_COUNT; }

	// Reserves the next environment slot. The index must only advance when a slot
	// is actually available: incrementing first and reporting failure afterwards
	// leaves the index past the end permanently, because no caller unwinds it on
	// the failure path, which poisons every later script call.
	static bool reserveScriptEnv()
	{
		if (scriptEnvIndex + 1 >= SCRIPT_ENV_COUNT) {
			return false;
		}
		++scriptEnvIndex;
		return true;
	}

	static void resetScriptEnv();

	static void reportError(const char* function, std::string_view error_desc, lua_State* L = nullptr,
	                        bool stack_trace = false);

	std::string_view getInterfaceName() const { return interfaceName; }
	std::string_view getLastLuaError() const { return lastLuaError; }

	lua_State* getLuaState() const { return luaState; }

	bool pushFunction(int32_t functionId);

	static int luaErrorHandler(lua_State* L);
	bool callFunction(int params);
	void callVoidFunction(int params);
	ReturnValue callReturnValueFunction(int params);

	static std::string escapeString(std::string string);

	static const luaL_Reg luaConfigManagerTable[5];
	static const luaL_Reg luaDatabaseTable[15];
	static const luaL_Reg luaResultTable[6];

	static int protectedCall(lua_State* L, int nargs, int nresults);

	// Typed GC finalizer for std::shared_ptr<T> stored as Lua full userdata.
	// destroy_at + construct_at makes a second __gc call a safe no-op.
	template<typename T>
	static int luaSharedPtrGC(lua_State* L)
	{
		auto* ptr = static_cast<std::shared_ptr<T>*>(lua_touserdata(L, 1));
		if (ptr) {
			std::destroy_at(ptr);
			std::construct_at(ptr);
		}
		return 0;
	}

	// Push a co-owning shared_ptr<T> into Lua full userdata.
	// Copies the shared_ptr and increments its refcount, so Lua extends the lifetime until __gc.
	// Uses std::construct_at; this project is C++23.
	template<typename T>
	static void pushSharedPtrCopy(lua_State* L, const std::shared_ptr<T>& ptr)
	{
		auto* userdata = static_cast<std::shared_ptr<T>*>(lua_newuserdatauv(L, sizeof(std::shared_ptr<T>), 0));
		std::construct_at(userdata, ptr);
	}

	static int luaLogMigration(lua_State* L);

	static std::string_view getErrorDesc(LuaErrorCode code);

protected:
	virtual bool closeState();

	void registerFunctions();

	// lua modules
	void registerGame();
	void registerVariant();
	void registerPosition();
	void registerZone();
	void registerTile();
	void registerNetworkMessage();
	void registerItem();
	void registerImbuement();
	void registerContainer();
	void registerTeleport();
	void registerCreature();
	void registerPlayer();
	void registerModalWindow();
	void registerMonster();
	void registerNpc();
	void registerNpcType();
	void registerGuild();
	void registerGroup();
	void registerVocation();
	void registerTown();
	void registerHouse();
	void registerItemType();
	void registerCombat();
	void registerChatChannel();
	void registerCondition();
	void registerOutfit();
	void registerMonsterType();
	void registerLoot();
	void registerMonsterSpell();
	void registerParty();
	void registerSpells();
	void registerActions();
	void registerTalkActions();
	void registerCreatureEvents();
	void registerMoveEvents();
	void registerGlobalEvents();
	void registerWeapons();
	void registerXML();
	void registerKV();
	void registerStressReactor();

	void registerMethod(std::string_view globalName, std::string_view methodName, lua_CFunction func);

	lua_State* luaState = nullptr;

	int32_t eventTableRef = -1;
	int32_t runningEventId = EVENT_ID_USER;

	// script file cache
	std::map<int32_t, std::string> cacheFiles;

private:
    void registerClass(const std::string& className, const std::string& baseClass, lua_CFunction newFunction = nullptr);
    void registerTable(std::string_view tableName);
    void registerMetaMethod(std::string_view className, std::string_view methodName, lua_CFunction func);
    void registerGlobalMethod(std::string_view functionName, lua_CFunction func);
	void registerVariable(std::string_view tableName, std::string_view name, lua_Integer value);
	void registerGlobalVariable(std::string_view name, lua_Integer value);
	void registerGlobalBoolean(std::string_view name, bool value);

	static std::string getStackTrace(lua_State* L, std::string_view error_desc);

	static bool getArea(lua_State* L, std::vector<uint32_t>& vec, uint32_t& rows);

	// lua functions
	static int luaDoPlayerAddItem(lua_State* L);

	// get item info
	static int luaGetDepotId(lua_State* L);

	// get world infoAdd commentMore actions
	static int luaGetWorldTime(lua_State* L);
	static int luaGetWorldUpTime(lua_State* L);
	static int luaGetWorldLight(lua_State* L);
	static int luaSetWorldLight(lua_State* L);

	// get subtype name
	static int luaGetSubTypeName(lua_State* L);

	// type validation
	static int luaIsDepot(lua_State* L);
	static int luaIsMoveable(lua_State* L);
	static int luaIsValidUID(lua_State* L);

	// container
	static int luaDoAddContainerItem(lua_State* L);

	// combat
	static int luaCreateCombatArea(lua_State* L);

	static int luaDoAreaCombat(lua_State* L);
	static int luaDoTargetCombat(lua_State* L);

	static int luaDoChallengeCreature(lua_State* L);

	static int luaDebugPrint(lua_State* L);
	static int luaLogDebug(lua_State* L);
	static int luaLogInfo(lua_State* L);
	static int luaLogWarning(lua_State* L);
	static int luaLogError(lua_State* L);
	static int luaAddEvent(lua_State* L);
	static int luaStopEvent(lua_State* L);

	static int luaSaveServer(lua_State* L);
	static int luaGetPeriodicSaveOutcome(lua_State* L);
	static int luaCleanMap(lua_State* L);

	static int luaIsInWar(lua_State* L);

	static int luaGetWaypointPositionByName(lua_State* L);

	static int luaSendChannelMessage(lua_State* L);
	static int luaSendGuildChannelMessage(lua_State* L);

	static int luaIsScriptsInterface(lua_State* L);

	static int luaConfigManagerGetString(lua_State* L);
	static int luaConfigManagerGetNumber(lua_State* L);
	static int luaConfigManagerGetBoolean(lua_State* L);
	static int luaConfigManagerGetFloat(lua_State* L);

	static int luaDatabaseExecute(lua_State* L);
	static int luaDatabaseAsyncExecute(lua_State* L);
	static int luaDatabaseFlushAsyncTasks(lua_State* L);
	static int luaDatabaseStoreQuery(lua_State* L);
	static int luaDatabaseAsyncStoreQuery(lua_State* L);
	static int luaDatabaseEscapeString(lua_State* L);
	static int luaDatabaseEscapeBlob(lua_State* L);
	static int luaDatabaseLastInsertId(lua_State* L);
	static int luaDatabaseTableExists(lua_State* L);
	static int luaDatabaseBeginTransaction(lua_State* L);
	static int luaDatabaseCommit(lua_State* L);
	static int luaDatabaseRollback(lua_State* L);
	static int luaDatabaseAffectedRows(lua_State* L);
	static int luaDatabaseTransaction(lua_State* L);


	static int luaResultGetNumber(lua_State* L);
	static int luaResultGetString(lua_State* L);
	static int luaResultGetStream(lua_State* L);
	static int luaResultNext(lua_State* L);
	static int luaResultFree(lua_State* L);

	static int luaUserdataCompare(lua_State* L);
	static int luaCreatureGC(lua_State* L);
	static int luaTileGC(lua_State* L);
	static int luaItemGC(lua_State* L);

	static int luaIsType(lua_State* L);
	static int luaRawGetMetatable(lua_State* L);

	static int luaSystemTime(lua_State* L);
	static int luaSystemNanoTime(lua_State* L);

    static int luaTableCreate(lua_State* L);

	// KV
	static int luaKVScoped(lua_State* L);
	static int luaKVSet(lua_State* L);
	static int luaKVGet(lua_State* L);
	static int luaKVKeys(lua_State* L);
	static int luaKVRemove(lua_State* L);

    // global helper declared to satisfy registration in luascript.cpp
    static int luaTransformToSHA1(lua_State* L);

	// Auto Loot System
	static int luaPlayerSendAutoLootWindow(lua_State* L);
	static int luaPlayerGetAutoLootItemCount(lua_State* L);
	static int luaPlayerSetAutoLootEnabled(lua_State* L);
	static int luaPlayerIsAutoLootEnabled(lua_State* L);
	static int luaPlayerSetAutoLootGold(lua_State* L);
	static int luaPlayerIsAutoLootGoldEnabled(lua_State* L);
	static int luaPlayerClearAutoLoot(lua_State* L);

	// Familiar System
	static int luaPlayerGetFamiliarName(lua_State* L);
	static int luaPlayerCreateFamiliar(lua_State* L);
	static int luaPlayerDispellFamiliar(lua_State* L);
	static int luaPlayerCreateFamiliarSpell(lua_State* L);

	// Cast System
	static int luaPlayerGetSpectators(lua_State* L);
	static int luaPlayerSetSpectators(lua_State* L);
	static int luaPlayerSendCastChannelMessage(lua_State* L);

	// Item Imbuement
	static int luaItemGetImbuementSlots(lua_State* L);
	static int luaItemGetFreeImbuementSlots(lua_State* L);
	static int luaItemCanImbue(lua_State* L);
	static int luaItemAddImbuementSlots(lua_State* L);
	static int luaItemRemoveImbuementSlots(lua_State* L);
	static int luaItemHasImbuementType(lua_State* L);
	static int luaItemHasImbuement(lua_State* L);
	static int luaItemHasImbuements(lua_State* L);
	static int luaItemAddImbuement(lua_State* L);
	static int luaItemRemoveImbuement(lua_State* L);
	static int luaItemGetImbuements(lua_State* L);
	static int luaItemCanApplyImbuement(lua_State* L);

	// Item Forge Tier
	static int luaItemGetTier(lua_State *L);
	static int luaItemSetTier(lua_State *L);
	static int luaItemGetClassification(lua_State *L);
	static int luaItemSetClassification(lua_State *L);
	static int luaItemGetFatalChance(lua_State *L);
	static int luaItemGetDodgeChance(lua_State *L);
	static int luaItemGetMomentumChance(lua_State *L);
	static int luaItemGetTranscendenceChance(lua_State *L);

	// Imbuement
	static int luaImbuementCreate(lua_State* L);
	static int luaImbuementGetType(lua_State* L);
	static int luaImbuementIsSkill(lua_State* L);
	static int luaImbuementIsSpecialSkill(lua_State* L);
	static int luaImbuementIsStat(lua_State* L);
	static int luaImbuementIsDamage(lua_State* L);
	static int luaImbuementIsResist(lua_State* L);
	static int luaImbuementGetValue(lua_State* L);
	static int luaImbuementSetValue(lua_State* L);
	static int luaImbuementGetDuration(lua_State* L);
	static int luaImbuementSetDuration(lua_State* L);
	static int luaImbuementSetEquipDecay(lua_State* L);
	static int luaImbuementSetInfightDecay(lua_State* L);
	static int luaImbuementIsEquipDecay(lua_State* L);
	static int luaImbuementIsInfightDecay(lua_State* L);
	static int luaImbuementGetBaseId(lua_State* L);
	static int luaGameGetImbuementByScroll(lua_State* L);
	static int luaGameGetImbuementBases(lua_State* L);
	static int luaGameGetImbuementCategories(lua_State* L);
	static int luaGameGetImbuementDefinitions(lua_State* L);


	std::string lastLuaError;

	std::string interfaceName;

	static void reportScriptEnvOutOfBounds(const char* function, int32_t index);

	static ScriptEnvironment scriptEnv[SCRIPT_ENV_COUNT];
	static int32_t scriptEnvIndex;

	std::string loadingFile;
};

class LuaEnvironment : public LuaScriptInterface
{
public:
	LuaEnvironment();
	~LuaEnvironment();

	// non-copyable
	LuaEnvironment(const LuaEnvironment&) = delete;
	LuaEnvironment& operator=(const LuaEnvironment&) = delete;

	bool initState() override;
	bool reInitState();
	bool closeState() override;
	static void shutdown();

	LuaScriptInterface* getTestInterface();

	Combat_ptr getCombatObject(uint32_t id) const;
	Combat_ptr createCombatObject(LuaScriptInterface* interface);
	void clearCombatObjects(LuaScriptInterface* interface);

	AreaCombat* getAreaObject(uint32_t id) const;
	uint32_t createAreaObject(LuaScriptInterface* interface);
	void clearAreaObjects(LuaScriptInterface* interface);

private:
	void executeTimerEvent(uint32_t eventIndex);

	std::unordered_map<uint32_t, LuaTimerEventDesc> timerEvents;
	std::unordered_map<uint32_t, Combat_ptr> combatMap;
	std::unordered_map<uint32_t, std::unique_ptr<AreaCombat>> areaMap;

	std::unordered_map<LuaScriptInterface*, std::vector<uint32_t>> combatIdMap;
	std::unordered_map<LuaScriptInterface*, std::vector<uint32_t>> areaIdMap;

	std::unique_ptr<LuaScriptInterface> testInterface;
	LuaStatePtr ownedLuaState_;

	uint32_t lastEventTimerId = 1;
	uint32_t lastCombatId = 0;
	uint32_t lastAreaId = 0;

	friend class LuaScriptInterface;
	friend class CombatSpell;
};

namespace Lua {
// push/pop common structures
bool pushItem(lua_State* L, Item* item);
void pushThing(lua_State* L, Thing* thing);
void pushVariant(lua_State* L, const LuaVariant& var);
void pushString(lua_State* L, std::string_view value);
void pushCallback(lua_State* L, int32_t callback);
void pushCylinder(lua_State* L, Cylinder* cylinder);

std::string popString(lua_State* L);
int32_t popCallback(lua_State* L);

// Metatables
void setMetatable(lua_State* L, int32_t index, std::string_view name);
void setWeakMetatable(lua_State* L, int32_t index, std::string_view name);

void setItemMetatable(lua_State* L, int32_t index, const Item* item);
void setCreatureMetatable(lua_State* L, int32_t index, const Creature* creature);

// Creature userdata identity.
//
// Every creature userdata carries, in user value 1, a lifetime token: a
// userdata with its own "_tfs_creature_lifetime" metatable holding a
// std::weak_ptr<Creature> to the exact object it was created for. The token is
// the only identity a creature userdata has; the raw pointer next to it is just
// an "not explicitly invalidated" flag and is never trusted on its own, because
// a freed Creature's address can be handed out to a new one (ABA).
//
// bindCreatureLifetime() is called by pushUserdata<T> for every Creature type,
// so no push path can forget it. It is idempotent.
inline constexpr const char* CreatureLifetimeMetatable = "_tfs_creature_lifetime";

struct CreatureLifetimeToken
{
	// Provenance check: the metatable alone does not prove the layout, since
	// debug.setmetatable can attach it to any userdata. Scripts cannot write
	// raw bytes into a userdata, so the exact size plus this value at offset 0
	// can only come from bindCreatureLifetime.
	static constexpr uint64_t Magic = 0x544653434c544b31ULL; // "TFSCLTK1"
	uint64_t magic = Magic;
	// Serial of the creature userdata this token was created for. A token only
	// vouches for that handle: moved into another one (debug.setuservalue) it
	// is not accepted, even if the creature it names now sits at the other
	// handle's address. Not an address: a script can keep a token after its
	// handle is collected, and a new handle can reuse that memory. Serials are
	// never reused, and live in handle memory no Lua code can write.
	uint64_t ownerSerial = 0;
	std::weak_ptr<Creature> ref;
};

// Memory of every creature userdata: the raw pointer first (code reads it as
// T** / Creature**), then the handle's never-reused serial.
struct CreatureHandleBlock
{
	void* raw;
	uint64_t serial;
};

// A new, never-reused creature handle serial.
uint64_t nextCreatureHandleSerial();

// The token at `index` if it is a genuine CreatureLifetimeToken, else nullptr.
CreatureLifetimeToken* toCreatureLifetimeToken(lua_State* L, int32_t index);

void bindCreatureLifetime(lua_State* L, int32_t index, const Creature* creature);
CreatureLifetimeToken* getCreatureLifetimeToken(lua_State* L, int32_t arg);
// True when both creature userdata were created for the same object, even if
// it has since been destroyed. Never true for two different objects that
// happened to share an address.
bool isSameCreatureIdentity(lua_State* L, int32_t argA, int32_t argB);

// Experimental creature userdata cache (per lua_State).
//
// A registry table with weak values maps creature ID -> the creature's
// userdata, so pushing the same live creature again reuses its userdata
// instead of allocating a new one (and its lifetime token). A cached entry is
// reused only if its lifetime token is unexpired AND names the object being
// pushed (same live address), so neither address reuse nor an ID collision can
// hand out another creature's userdata. Entries are added only once the
// userdata carries its creature's canonical metatable, and a reused userdata's
// metatable is never changed afterwards. Weak values: the cache never keeps a
// userdata (or creature) alive; an entry disappears when its userdata is
// collected, before its finalizer runs.
#define TFS_HAS_CREATURE_USERDATA_CACHE 1

struct CreatureUserdataCacheStats
{
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t stale = 0;   // an entry existed but was dead or invalidated
	uint64_t inserts = 0;
};

CreatureUserdataCacheStats getCreatureUserdataCacheStats();
void resetCreatureUserdataCacheStats();
void setCreatureUserdataCacheEnabled(bool enabled);
bool isCreatureUserdataCacheEnabled();
// Counters are only updated while enabled (default off).
void setCreatureUserdataCacheStatsEnabled(bool enabled);
bool isCreatureUserdataCacheStatsEnabled();
// Pushes the cached userdata for this creature and returns true, or pushes
// nothing and returns false.
bool pushCachedCreatureUserdata(lua_State* L, const Creature* creature);
// Diagnostics/tests: pushes this state's cache table (creating it if needed).
void pushCreatureUserdataCacheTable(lua_State* L);

// Get
LuaVariant getVariant(lua_State* L, int32_t arg);

template <typename T>
inline typename std::enable_if<std::is_enum<T>::value, T>::type getInteger(lua_State* L, int32_t arg)
{
    int isNum = 0;
    lua_Integer integer = lua_tointegerx(L, arg, &isNum);
    if (isNum == 0) {
        // Se não for inteiro, tenta pegar como número decimal e arredonda
        lua_Number number = lua_tonumber(L, arg);
        if (number == 0 && !lua_isnumber(L, arg)) {
            // Não é um número válido
            return static_cast<T>(0);
        }
        // Arredonda o número decimal para inteiro
        integer = static_cast<lua_Integer>(std::floor(number));
    }

    return static_cast<T>(static_cast<typename std::underlying_type<T>::type>(integer));
}

template <typename T>
inline typename std::enable_if<std::is_integral<T>::value, T>::type getInteger(lua_State* L, int32_t arg)
{
    int isNum = 0;
    lua_Integer integer = lua_tointegerx(L, arg, &isNum);
    if (isNum == 0) {
        // Se não for inteiro, tenta pegar como número decimal e arredonda
        lua_Number number = lua_tonumber(L, arg);
        if (number == 0 && !lua_isnumber(L, arg)) {
            // Não é um número válido
            return 0;
        }
        // Arredonda o número decimal para inteiro
        integer = static_cast<lua_Integer>(std::floor(number));
    }

    return static_cast<T>(integer);
}

template <typename T>
inline T getInteger(lua_State* L, int32_t arg, T defaultValue)
{
	if (lua_isinteger(L, arg) == 0) {
		return defaultValue;
	}
	return getInteger<T>(L, arg);
}

template <typename T>
inline typename std::enable_if<std::is_enum<T>::value, T>::type getNumber(lua_State* L, int32_t arg)
{
	int isNum = 0;
	lua_Number num = lua_tonumberx(L, arg, &isNum);
	if (isNum == 0) {
		return static_cast<T>(0);
	} else if (num < std::numeric_limits<lua_Number>::lowest()) {
		reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
		return static_cast<T>(std::numeric_limits<typename std::underlying_type<T>::type>::lowest());
	} else if (num > std::numeric_limits<lua_Number>::max()) {
		reportErrorFunc(L, fmt::format("Argument {} has out-of-range value for {}: {}", arg, typeid(T).name(), num));
		return static_cast<T>(std::numeric_limits<typename std::underlying_type<T>::type>::max());
	}

	return static_cast<T>(static_cast<typename std::underlying_type<T>::type>(num));
}

template <typename T>
inline typename std::enable_if<std::is_integral<T>::value || std::is_floating_point<T>::value, T>::type getNumber(
    lua_State* L, int32_t arg)
{
	int isNum = 0;
	lua_Number num = lua_tonumberx(L, arg, &isNum);
	if (isNum == 0) {
		return 0;
	}

	return static_cast<T>(num);
}

template <typename T>
inline T getNumber(lua_State* L, int32_t arg, T defaultValue)
{
	if (lua_isnumber(L, arg) == 0) {
		return defaultValue;
	}
	return getNumber<T>(L, arg);
}

template <class T>
inline bool isType(lua_State* L, int32_t arg);

template <class T>
inline T** getRawUserdata(lua_State* L, int32_t arg, const bool checkType = true)
{
	if (checkType && !isType<T>(L, arg)) {
		return nullptr;
	}
	return static_cast<T**>(lua_touserdata(L, arg));
}

struct OwnedUserdataHeader {
	void* value;
	void (*destroy)(OwnedUserdataHeader*) noexcept;
	void* (*release)(OwnedUserdataHeader*) noexcept;
	uintptr_t magic;
};

inline constexpr uintptr_t OwnedUserdataMagic = 0x5446534F574E4544ULL;

template <class T, class ExposedT = T>
struct OwnedUserdata {
	ExposedT* value;
	void (*destroy)(OwnedUserdataHeader*) noexcept;
	void* (*release)(OwnedUserdataHeader*) noexcept;
	uintptr_t magic;
	std::unique_ptr<T> owner;

	explicit OwnedUserdata(std::unique_ptr<T> ptr) noexcept :
		value(static_cast<ExposedT*>(ptr.get())),
		destroy([](OwnedUserdataHeader* header) noexcept {
			auto* userdata = reinterpret_cast<OwnedUserdata<T, ExposedT>*>(header);
			userdata->value = nullptr;
			userdata->owner.reset();
		}),
		release([](OwnedUserdataHeader* header) noexcept -> void* {
			auto* userdata = reinterpret_cast<OwnedUserdata<T, ExposedT>*>(header);
			userdata->value = nullptr;
			return userdata->owner.release();
		}),
		magic(OwnedUserdataMagic),
		owner(std::move(ptr))
	{}
};

inline int deleteOwnedUserdata(lua_State* L)
{
	auto* header = static_cast<OwnedUserdataHeader*>(lua_touserdata(L, 1));
	if (header && header->value && header->magic == OwnedUserdataMagic && header->destroy) {
		header->destroy(header);
	}
	return 0;
}

template <class T>
inline T* releaseOwnedUserdata(lua_State* L, int32_t arg)
{
	T** rawUserdata = getRawUserdata<T>(L, arg);
	if (!rawUserdata || !*rawUserdata) {
		return nullptr;
	}

	auto* header = static_cast<OwnedUserdataHeader*>(lua_touserdata(L, arg));
	if (!header || header->magic != OwnedUserdataMagic || !header->release) {
		T* value = *rawUserdata;
		*rawUserdata = nullptr;
		return value;
	}

	T* value = *rawUserdata;
	header->release(header);
	return value;
}

template <class T>
inline std::unique_ptr<T> releaseOwnedUserdataPtr(lua_State* L, int32_t arg)
{
	return std::unique_ptr<T>(releaseOwnedUserdata<T>(L, arg));
}

Creature* getValidatedCreatureUserdata(lua_State* L, int32_t arg);
// Replaces the creature argument at the top of the stack before a timer
// callback runs: by the creature now holding scheduledCreatureId when one was
// captured (nil if none, ID 0 included), else by the argument itself if it is
// still valid; nil otherwise.
void resolveTimerCreatureArgument(lua_State* L, std::optional<uint32_t> scheduledCreatureId);
// Replaces any timer argument at the top of the stack before the callback
// runs. With a recorded creature ID it resolves the creature from that ID
// only, without looking at the argument's metatable; otherwise it validates
// creature and item arguments by their metatable type.
void resolveTimerArgument(lua_State* L, std::optional<uint32_t> scheduledCreatureId);
Tile* getValidatedTileUserdata(lua_State* L, int32_t arg);

template <class T>
inline T* getUserdata(lua_State* L, int32_t arg, const bool checkType = true)
{
	using RawT = std::remove_const_t<T>;
	if constexpr (std::is_base_of_v<Creature, RawT>) {
		if (checkType && !isType<T>(L, arg)) {
			return nullptr;
		}

		Creature* creature = getValidatedCreatureUserdata(L, arg);
		return creature ? dynamic_cast<T*>(creature) : nullptr;
	} else if constexpr (std::is_base_of_v<Tile, RawT>) {
		if (checkType && !isType<T>(L, arg)) {
			return nullptr;
		}

		Tile* tile = getValidatedTileUserdata(L, arg);
		return tile ? dynamic_cast<T*>(tile) : nullptr;
	}

	T** userdata = getRawUserdata<T>(L, arg, checkType);
	if (!userdata) {
		return nullptr;
	}
	return *userdata;
}

template <typename T>
T* getUserdataOrPushNil(lua_State* L, int32_t index)
{
	T* value = getUserdata<T>(L, index);
	if (!value) {
		lua_pushnil(L);
	}
	return value;
}

template <class T>
inline std::shared_ptr<T>& getSharedPtr(lua_State* L, int32_t arg)
{
	static thread_local std::shared_ptr<T> sentinel;
	void* ud = lua_touserdata(L, arg);
	if (!ud) {
		sentinel.reset();
		return sentinel;
	}
	return *static_cast<std::shared_ptr<T>*>(ud);
}

template <class T>
inline T* getSharedUserdata(lua_State* L, int32_t arg, const bool checkType = true)
{
	using RawT = std::remove_const_t<T>;
	if (checkType && !isType<T>(L, arg)) {
		return nullptr;
	}

	auto* userdata = static_cast<std::shared_ptr<RawT>*>(lua_touserdata(L, arg));
	return userdata ? userdata->get() : nullptr;
}

template <class T>
inline void pushCreatureWeakPtr(lua_State* L, std::weak_ptr<T> value, int nuvalue = 1)
{
	new (lua_newuserdatauv(L, sizeof(std::weak_ptr<T>), nuvalue)) std::weak_ptr<T>(std::move(value));
}

template <class T>
T* getItemUserdata(lua_State* L, int32_t arg);

bool getBoolean(lua_State* L, int32_t arg);
bool getBoolean(lua_State* L, int32_t arg, bool defaultValue);

std::string getString(lua_State* L, int32_t arg);
std::string_view getStringView(lua_State *L, int32_t arg);
Position getPosition(lua_State* L, int32_t arg, int32_t& stackpos);
Position getPosition(lua_State* L, int32_t arg);
Outfit_t getOutfit(lua_State* L, int32_t arg);
Outfit getOutfitClass(lua_State* L, int32_t arg);
InstantSpell* getInstantSpell(lua_State* L, int32_t arg);
Reflect getReflect(lua_State* L, int32_t arg);

Thing* getThing(lua_State* L, int32_t arg);
Creature* getCreature(lua_State* L, int32_t arg);
Player* getPlayer(lua_State* L, int32_t arg);

template <typename T>
inline typename std::enable_if<std::is_enum<T>::value || std::is_integral<T>::value, T>::type getField(
    lua_State* L, int32_t arg, std::string_view key)
{
	lua_getfield(L, arg, key.data());
	return getInteger<T>(L, -1);
}

template <typename T, typename... Args>
inline typename std::enable_if<std::is_enum<T>::value || std::is_integral<T>::value, T>::type getField(
    lua_State* L, int32_t arg, std::string_view key, T&& defaultValue)
{
	lua_getfield(L, arg, key.data());
	return getInteger<T>(L, -1, std::forward<T>(defaultValue));
}

template <typename T>
inline typename std::enable_if<std::is_floating_point<T>::value, T>::type getField(lua_State* L, int32_t arg,
                                                                                   std::string_view key)
{
	lua_getfield(L, arg, key.data());
	return getNumber<T>(L, -1);
}

template <typename T, typename... Args>
inline typename std::enable_if<std::is_floating_point<T>::value, T>::type getField(lua_State* L, int32_t arg,
                                                                                   std::string_view key,
                                                                                   T&& defaultValue)
{
	lua_getfield(L, arg, key.data());
	return getNumber<T>(L, -1, std::forward<T>(defaultValue));
}

std::string getFieldString(lua_State* L, int32_t arg, std::string_view key);

LuaDataType getUserdataType(lua_State* L, int32_t arg);
std::optional<uint8_t> getBlessingId(lua_State* L, int32_t arg);

inline bool getAssociatedValue(lua_State* L, int32_t arg, int32_t index)
{
	const int32_t valueType = lua_getiuservalue(L, arg, index);
	if (valueType == LUA_TNONE || valueType == LUA_TNIL) {
		lua_pop(L, 1);
		return false;
	}
	return true;
}

// Is
bool isNone(lua_State* L, int32_t arg);
bool isNumber(lua_State* L, int32_t arg);
bool isInteger(lua_State* L, int32_t arg);
bool isString(lua_State* L, int32_t arg);
bool isBoolean(lua_State* L, int32_t arg);
bool isTable(lua_State* L, int32_t arg);
bool isFunction(lua_State* L, int32_t arg);
bool isUserdata(lua_State* L, int32_t arg);

//
template <typename T>
inline typename std::enable_if<std::is_enum<T>::value || std::is_integral<T>::value, void>::type setField(
    lua_State* L, const char* index, T value)
{
	lua_pushinteger(L, value);
	lua_setfield(L, -2, index);
}

template <typename T>
inline typename std::enable_if<std::is_floating_point<T>::value, void>::type setField(lua_State* L, const char* index,
                                                                                      T value)
{
	lua_pushnumber(L, value);
	lua_setfield(L, -2, index);
}

inline void setField(lua_State* L, const char* index, std::string_view value)
{
	pushString(L, value);
	lua_setfield(L, -2, index);
}

template <class T>
inline bool isType(lua_State* L, int32_t arg)
{
	const LuaDataType classType = LuaDataTypeByClass<T>;
	if (classType == LuaData_Unknown) {
		return false;
	}

	const LuaDataType userdataType = getUserdataType(L, arg);
	if (classType == LuaData_Creature) {
		return userdataType >= LuaData_Creature && userdataType <= LuaData_Npc;
	} else if (classType == LuaData_Item) {
		return userdataType >= LuaData_Item && userdataType <= LuaData_Teleport;
	}

	return userdataType == classType;
}

// Push
void pushBoolean(lua_State* L, bool value);
void pushCombatDamage(lua_State* L, const CombatDamage& damage);
void pushInstantSpell(lua_State* L, const InstantSpell& spell);
void pushSpell(lua_State* L, const Spell& spell);
void pushPosition(lua_State* L, const Position& position, int32_t stackpos = 0, uint32_t instanceId = 0);
void pushOutfit(lua_State* L, const Outfit_t& outfit);
void pushOutfit(lua_State* L, const Outfit* outfit);
void pushMount(lua_State* L, const Mount* mount);
void pushLoot(lua_State* L, const std::vector<LootBlock>& lootList);
void pushReflect(lua_State* L, const Reflect& reflect);

// Userdata
template <class T>
inline void pushUserdata(lua_State* L, T* value, int nuvalue = 1)
{
	using RawT = std::remove_const_t<T>;
	int uservalueCount = nuvalue;
	if constexpr (std::is_base_of_v<Creature, RawT> || std::is_base_of_v<Tile, RawT>) {
		if (uservalueCount < 2) {
			uservalueCount = 2;
		}
	}

	if constexpr (std::is_base_of_v<Creature, RawT>) {
		if (pushCachedCreatureUserdata(L, value)) {
			return;
		}
	}

	if constexpr (std::is_base_of_v<Creature, RawT>) {
		void* block = lua_newuserdatauv(L, sizeof(CreatureHandleBlock), uservalueCount);
		*static_cast<T**>(block) = value;
		static_cast<CreatureHandleBlock*>(block)->serial = nextCreatureHandleSerial();
		bindCreatureLifetime(L, -1, value);
	} else {
		T** userdata = static_cast<T**>(lua_newuserdatauv(L, sizeof(T*), uservalueCount));
		*userdata = value;
	}
}

template <class T>
inline void pushOwnedUserdata(lua_State* L, std::unique_ptr<T> value, int nuvalue = 1)
{
	new (lua_newuserdatauv(L, sizeof(OwnedUserdata<T>), nuvalue)) OwnedUserdata<T>(std::move(value));
}

template <class ExposedT, class T>
inline void pushOwnedUserdataAs(lua_State* L, std::unique_ptr<T> value, int nuvalue = 1)
{
	new (lua_newuserdatauv(L, sizeof(OwnedUserdata<T, ExposedT>), nuvalue)) OwnedUserdata<T, ExposedT>(std::move(value));
}

// Shared Ptr
template <class T>
inline void pushSharedPtr(lua_State* L, T value, int nuvalue = 1)
{
	new (lua_newuserdatauv(L, sizeof(T), nuvalue)) T(std::move(value));
}

template <class T>
inline int luaSharedPtrDelete(lua_State* L)
{
	auto ptr = static_cast<std::shared_ptr<T>*>(lua_touserdata(L, 1));
	if (ptr) {
		ptr->reset();
	}
	return 0;
}

// Extra
inline void logSpectatorLockFailure([[maybe_unused]] int32_t arg, [[maybe_unused]] size_t entryIndex,
                                    [[maybe_unused]] const void* creature)
{
#if !defined(NDEBUG) || defined(DEBUG_LOG)
	LOG_DEBUG("[Lua::getSpectators] Failed to lock spectator shared reference at arg {}, entry {}, pointer {}",
	          arg, entryIndex, creature);
#endif
}

template <class T>
inline void getSpectators(lua_State* L, int32_t arg, SpectatorVec& spectators)
{
	if (isUserdata(L, arg)) {
		if (T* creature = getUserdata<T>(L, arg)) {
			if (auto creatureRef = creature->weak_from_this().lock()) {
				spectators.emplace_back(std::move(creatureRef));
			} else {
				logSpectatorLockFailure(arg, 0, creature);
				spectators.emplaceNull();
			}
		}
		return;
	} else if (!isTable(L, arg)) {
		return;
	}

	lua_pushnil(L);
	size_t entryIndex = 0;
	while (lua_next(L, arg) != 0) {
		++entryIndex;
		if (isUserdata(L, -1)) {
			if (T* creature = getUserdata<T>(L, -1)) {
				if (auto creatureRef = creature->weak_from_this().lock()) {
					spectators.emplace_back(std::move(creatureRef));
				} else {
					logSpectatorLockFailure(arg, entryIndex, creature);
					spectators.emplaceNull();
				}
			}
		}
		lua_pop(L, 1);
	}

	lua_pop(L, 1);
}
} // namespace Lua

#endif

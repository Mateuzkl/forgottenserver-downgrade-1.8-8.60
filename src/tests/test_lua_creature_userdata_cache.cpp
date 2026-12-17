// Tests for the experimental creature userdata cache (Lua::pushCachedCreatureUserdata).
//
// The cache must only ever hand out a userdata that is bound to the very
// creature being pushed. In particular it must survive the ABA case where a
// creature dies, another is allocated at the same address and (by an ID
// collision) under the same ID.

#include "../otpch.h"

#include "../configmanager.h"
#include "../creature.h"
#include "../game.h"
#include "../luascript.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "test_support.h"

#include <cstring>
#include <memory>
#include <new>

extern LuaEnvironment g_luaEnvironment;

namespace {

// A monster-typed creature (canonical metatable "Monster") whose ID the test
// controls, so ID collisions can be forced.
class FixedIdCreature final : public Creature
{
public:
	FixedIdCreature(uint32_t fixedId, std::string name) : fixedId(fixedId), name(std::move(name)) {}
	const std::string& getName() const override { return name; }
	const std::string& getNameDescription() const override { return name; }
	std::string getDescription(int32_t) const override { return name; }
	CreatureType_t getType() const override { return CREATURETYPE_MONSTER; }
	void setID() override { id = fixedId; }
	void removeList() override {}
	void addList() override {}

private:
	uint32_t fixedId;
	std::string name;
};

class SameAddressArena
{
public:
	std::shared_ptr<FixedIdCreature> make(uint32_t id, const char* name)
	{
		auto* raw = new (storage) FixedIdCreature(id, name);
		std::shared_ptr<FixedIdCreature> creature(raw, [](FixedIdCreature* c) { std::destroy_at(c); });
		creature->setID();
		return creature;
	}
	const void* address() const { return storage; }

private:
	alignas(FixedIdCreature) unsigned char storage[sizeof(FixedIdCreature)];
};

SameAddressArena& arena()
{
	static auto* instance = new SameAddressArena();
	return *instance;
}

std::shared_ptr<FixedIdCreature> makeCreature(uint32_t id, const char* name)
{
	auto creature = std::make_shared<FixedIdCreature>(id, name);
	creature->setID();
	return creature;
}

struct LuaFixture
{
	LuaFixture()
	{
		CHECK(g_luaEnvironment.initState());
		Lua::setCreatureUserdataCacheEnabled(true);
		Lua::setCreatureUserdataCacheStatsEnabled(true);
		Lua::resetCreatureUserdataCacheStats();
	}
	~LuaFixture()
	{
		Lua::setCreatureUserdataCacheEnabled(false);
		Lua::setCreatureUserdataCacheStatsEnabled(false);
		g_luaEnvironment.closeState();
	}
	lua_State* L() const { return g_luaEnvironment.getLuaState(); }
};

void pushCreature(lua_State* L, Creature* creature)
{
	Lua::pushUserdata<Creature>(L, creature);
	Lua::setCreatureMetatable(L, -1, creature);
}

size_t cacheEntries(lua_State* L)
{
	Lua::pushCreatureUserdataCacheTable(L);
	size_t count = 0;
	lua_pushnil(L);
	while (lua_next(L, -2) != 0) {
		++count;
		lua_pop(L, 1);
	}
	lua_pop(L, 1);
	return count;
}

std::string metatableName(lua_State* L, int index)
{
	if (lua_getmetatable(L, index) == 0) {
		return "none";
	}
	std::string result = "other";
	for (const char* name : {"Player", "Monster", "Npc", "Creature"}) {
		luaL_getmetatable(L, name);
		if (lua_rawequal(L, -1, -2)) {
			result = name;
		}
		lua_pop(L, 1);
	}
	lua_pop(L, 1);
	return result;
}

} // namespace

// Registered first so it runs before any fixture changes the switches: the
// cache is experimental and must stay off unless config.lua enables it.
TEST_CASE(cache_and_its_counters_are_off_by_default)
{
	CHECK(!Lua::isCreatureUserdataCacheEnabled());
	CHECK(!Lua::isCreatureUserdataCacheStatsEnabled());
}

TEST_CASE(counters_stay_at_zero_unless_enabled)
{
	LuaFixture f;
	lua_State* L = f.L();
	Lua::setCreatureUserdataCacheStatsEnabled(false);
	auto player = makeCreature(0x40001000, "Counted");
	pushCreature(L, player.get());
	pushCreature(L, player.get());
	CHECK(lua_rawequal(L, -1, -2)); // the cache itself still works
	const auto stats = Lua::getCreatureUserdataCacheStats();
	CHECK(stats.hits == 0 && stats.misses == 0 && stats.stale == 0 && stats.inserts == 0);
	lua_pop(L, 2);
}

TEST_CASE(repeated_push_of_a_live_creature_reuses_its_userdata)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001001, "Cached");
	const long ownersBefore = creature.use_count();
	pushCreature(L, creature.get());
	pushCreature(L, creature.get());
	// The production pattern for players: pushUserdata<T> + setMetatable(name).
	Lua::pushUserdata<Creature>(L, creature.get());
	Lua::setMetatable(L, -1, "Monster");

	CHECK(lua_rawequal(L, top + 1, top + 2));
	CHECK(lua_rawequal(L, top + 1, top + 3));
	CHECK(Lua::getUserdata<Creature>(L, top + 1) == creature.get());
	const auto stats = Lua::getCreatureUserdataCacheStats();
	CHECK(stats.misses == 1 && stats.hits == 2 && stats.inserts == 1);
	// The cache holds no strong reference to the creature.
	CHECK(creature.use_count() == ownersBefore);
	lua_settop(L, top);
}

TEST_CASE(disabled_cache_allocates_a_fresh_userdata_every_time)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);
	Lua::setCreatureUserdataCacheEnabled(false);

	auto creature = makeCreature(0x40001002, "Uncached");
	pushCreature(L, creature.get());
	pushCreature(L, creature.get());
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(cacheEntries(L) == 0);
	lua_settop(L, top);
}

// ABA with an ID collision: the dead creature's cached userdata is keyed by the
// same ID and points at the same address as the new creature.
TEST_CASE(dead_entry_with_same_id_and_same_address_is_never_reused)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);
	constexpr uint32_t sharedId = 0x40001003;

	auto first = arena().make(sharedId, "First");
	pushCreature(L, first.get());
	lua_setglobal(L, "oldHandle");
	first.reset();

	auto second = arena().make(sharedId, "Second");
	CHECK(static_cast<const void*>(second.get()) == arena().address());
	pushCreature(L, second.get());
	const int fresh = lua_gettop(L);

	lua_getglobal(L, "oldHandle");
	const int old = lua_gettop(L);
	CHECK(!lua_rawequal(L, old, fresh));
	CHECK(Lua::getUserdata<Creature>(L, old) == nullptr);
	CHECK(Lua::getUserdata<Creature>(L, fresh) == second.get());
	CHECK(Lua::getCreatureUserdataCacheStats().stale == 1);

	// The replacement now owns the slot.
	pushCreature(L, second.get());
	CHECK(lua_rawequal(L, fresh, -1));
	lua_settop(L, top);
	lua_pushnil(L);
	lua_setglobal(L, "oldHandle");
}

// A live creature at a different address under a colliding ID must not be
// handed out either.
TEST_CASE(live_entry_for_another_creature_under_the_same_id_is_never_reused)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);
	constexpr uint32_t sharedId = 0x40001004;

	auto a = makeCreature(sharedId, "A");
	auto b = makeCreature(sharedId, "B");
	pushCreature(L, a.get());
	pushCreature(L, b.get());
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(Lua::getUserdata<Creature>(L, top + 1) == a.get());
	CHECK(Lua::getUserdata<Creature>(L, top + 2) == b.get());
	lua_settop(L, top);
}

TEST_CASE(handle_invalidated_by_remove_is_not_reused)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001005, "Removed");
	pushCreature(L, creature.get());
	// What creature:remove() does to the handle it was called on.
	*static_cast<Creature**>(lua_touserdata(L, -1)) = nullptr;
	pushCreature(L, creature.get());
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(Lua::getUserdata<Creature>(L, top + 2) == creature.get());
	lua_settop(L, top);
}

// debug.setuservalue can move another creature's (live) token into a cached
// handle. The entry must not be a hit: the token no longer names the object
// the handle points at.
TEST_CASE(token_moved_into_a_cached_handle_is_not_a_hit)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto victim = makeCreature(0x40001010, "Victim");
	auto other = makeCreature(0x40001011, "Other");
	pushCreature(L, victim.get());
	pushCreature(L, other.get());
	lua_getiuservalue(L, top + 2, 1);
	lua_setiuservalue(L, top + 1, 1);
	CHECK(Lua::getUserdata<Creature>(L, top + 1) == nullptr);

	pushCreature(L, victim.get());
	CHECK(!lua_rawequal(L, top + 1, top + 3));
	CHECK(Lua::getUserdata<Creature>(L, top + 3) == victim.get());
	CHECK(Lua::getCreatureUserdataCacheStats().stale >= 1);
	lua_settop(L, top);
}

// debug.setmetatable can change a cached handle's metatable. Later pushes must
// get a handle with the canonical metatable, not the modified one.
TEST_CASE(metatable_changed_under_the_holders_is_not_served)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001012, "Retyped");
	pushCreature(L, creature.get());
	lua_newtable(L);
	lua_setmetatable(L, top + 1);
	CHECK(metatableName(L, top + 1) == "other");

	pushCreature(L, creature.get());
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(metatableName(L, top + 2) == "Monster");
	CHECK(Lua::getUserdata<Creature>(L, top + 2) == creature.get());
	// The fresh, canonical handle replaces the entry and is reused from now on.
	pushCreature(L, creature.get());
	CHECK(lua_rawequal(L, top + 2, top + 3));
	lua_settop(L, top);
}

TEST_CASE(a_shared_userdata_metatable_is_never_changed)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001006, "Shared");
	pushCreature(L, creature.get());
	CHECK(metatableName(L, -1) == "Monster");
	// A caller asking for another class must not retype the shared handle.
	Lua::pushUserdata<Creature>(L, creature.get());
	Lua::setMetatable(L, -1, "Creature");
	CHECK(lua_rawequal(L, top + 1, top + 2));
	CHECK(metatableName(L, top + 1) == "Monster");
	lua_settop(L, top);
}

TEST_CASE(non_canonical_metatable_is_not_cached)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001007, "Generic");
	Lua::pushUserdata<Creature>(L, creature.get());
	Lua::setMetatable(L, -1, "Creature");
	CHECK(metatableName(L, -1) == "Creature");
	pushCreature(L, creature.get());
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(metatableName(L, top + 2) == "Monster");
	lua_settop(L, top);
}

TEST_CASE(user_values_survive_reuse)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001008, "UserValues");
	pushCreature(L, creature.get());
	Lua::CreatureLifetimeToken* token = Lua::getCreatureLifetimeToken(L, -1);
	// Any value a script puts in slot 2 (debug.setuservalue) stays with the
	// shared userdata.
	lua_pushinteger(L, creature->getID());
	lua_setiuservalue(L, -2, 2);

	pushCreature(L, creature.get());
	CHECK(lua_rawequal(L, top + 1, top + 2));
	CHECK(Lua::getCreatureLifetimeToken(L, -1) == token);
	CHECK(lua_getiuservalue(L, -1, 2) == LUA_TNUMBER);
	CHECK(lua_tointeger(L, -1) == creature->getID());
	lua_settop(L, top);
}

struct CreatureUserdataCacheTestAccess
{
	static void registerCreature(const std::shared_ptr<Creature>& creature)
	{
		g_game.creatureSharedRefs[creature->getID()] = creature;
	}
	static void unregisterCreature(uint32_t id) { g_game.creatureSharedRefs.erase(id); }
};

namespace {

// Registers creatures in Game's ID registry for the duration of a test.
struct RegisteredCreatures
{
	std::vector<uint32_t> ids;
	void add(const std::shared_ptr<FixedIdCreature>& creature)
	{
		CreatureUserdataCacheTestAccess::registerCreature(creature);
		ids.push_back(creature->getID());
	}
	void remove(uint32_t id)
	{
		CreatureUserdataCacheTestAccess::unregisterCreature(id);
		std::erase(ids, id);
	}
	~RegisteredCreatures()
	{
		for (uint32_t id : ids) {
			CreatureUserdataCacheTestAccess::unregisterCreature(id);
		}
	}
};

struct ConvertUnsafeScripts
{
	ConvertUnsafeScripts() { ConfigManager::setBoolean(ConfigManager::CONVERT_UNSAFE_SCRIPTS, true); }
	~ConvertUnsafeScripts() { ConfigManager::setBoolean(ConfigManager::CONVERT_UNSAFE_SCRIPTS, false); }
};

} // namespace

// addEvent used to store the scheduled creature's ID in the argument's user
// value 2. With the cache that userdata is shared with every other holder of
// the creature, so another callback could rewrite which creature the timer
// receives. The ID is now kept by the timer; the userdata is not written.
TEST_CASE(add_event_does_not_write_into_a_shared_creature_userdata)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);
	ConvertUnsafeScripts convert;
	CHECK(LuaScriptInterface::reserveScriptEnv());

	auto creature = makeCreature(0x40001020, "Scheduled");
	RegisteredCreatures registered;
	registered.add(creature);

	pushCreature(L, creature.get());
	lua_setglobal(L, "scheduled");
	CHECK(luaL_dostring(L, "addEvent(function() end, 100, scheduled)") == LUA_OK);
	lua_settop(L, top);

	// Another holder of the same creature gets the same (shared) userdata.
	pushCreature(L, creature.get());
	lua_getglobal(L, "scheduled");
	CHECK(lua_rawequal(L, -1, -2));
	CHECK(lua_getiuservalue(L, -1, 2) == LUA_TNIL);
	lua_settop(L, top);

	while (LuaScriptInterface::hasScriptEnv()) {
		LuaScriptInterface::resetScriptEnv();
	}
}

// When the timer fires, the creature argument is resolved from the ID the
// timer recorded. A forged user value on the shared userdata (the debug
// library, or another callback holding the same handle) changes nothing.
TEST_CASE(timer_argument_is_resolved_from_the_recorded_id_only)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto scheduled = makeCreature(0x40001021, "Scheduled");
	auto other = makeCreature(0x40001022, "Other");
	RegisteredCreatures registered;
	registered.add(scheduled);
	registered.add(other);

	pushCreature(L, scheduled.get());
	lua_pushinteger(L, other->getID());
	lua_setiuservalue(L, -2, 2);

	// Recorded ID: the creature that holds it now, never the forged one.
	lua_pushvalue(L, -1);
	Lua::resolveTimerCreatureArgument(L, scheduled->getID());
	CHECK(Lua::getUserdata<Creature>(L, -1) == scheduled.get());
	lua_pop(L, 1);

	// No recorded ID: the argument itself, while it is valid.
	lua_pushvalue(L, -1);
	Lua::resolveTimerCreatureArgument(L, std::nullopt);
	CHECK(Lua::getUserdata<Creature>(L, -1) == scheduled.get());
	lua_pop(L, 1);

	// A recorded ID of 0 (a creature that had no ID yet when addEvent ran,
	// e.g. in Monster:onSpawn) resolves to nil, as it did before, even though
	// the handle itself is valid.
	lua_pushvalue(L, -1);
	Lua::resolveTimerCreatureArgument(L, 0u);
	CHECK(lua_isnil(L, -1));
	lua_pop(L, 1);

	// The recorded creature left: nil, not the creature in the forged slot.
	registered.remove(scheduled->getID());
	lua_pushvalue(L, -1);
	Lua::resolveTimerCreatureArgument(L, scheduled->getID());
	CHECK(lua_isnil(L, -1));
	CHECK(lua_gettop(L) == top + 2);
	lua_settop(L, top);
}

// debug.setmetatable can remove a pending creature argument's metatable, or
// give it Item's, before the timer fires. The recorded ID decides alone: the
// argument is never left unresolved and never read as an item.
TEST_CASE(timer_argument_with_a_replaced_metatable_is_resolved_from_the_recorded_id)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto scheduled = makeCreature(0x40001023, "Scheduled");
	RegisteredCreatures registered;
	registered.add(scheduled);

	pushCreature(L, scheduled.get());
	luaL_getmetatable(L, "Item");
	CHECK(lua_istable(L, -1));
	lua_setmetatable(L, top + 1);

	lua_pushvalue(L, top + 1);
	Lua::resolveTimerArgument(L, scheduled->getID());
	CHECK(lua_gettop(L) == top + 2);
	CHECK(!lua_rawequal(L, top + 1, top + 2));
	CHECK(Lua::getUserdata<Creature>(L, -1) == scheduled.get());
	CHECK(metatableName(L, -1) == "Monster");
	lua_pop(L, 1);

	// Recorded as 0 (no live creature when addEvent ran): nil, item or not.
	lua_pushvalue(L, top + 1);
	Lua::resolveTimerArgument(L, 0u);
	CHECK(lua_gettop(L) == top + 2);
	CHECK(lua_isnil(L, -1));
	lua_pop(L, 1);

	// Metatable removed: still resolved, not passed through untouched.
	lua_pushnil(L);
	lua_setmetatable(L, top + 1);
	lua_pushvalue(L, top + 1);
	Lua::resolveTimerArgument(L, scheduled->getID());
	CHECK(lua_gettop(L) == top + 2);
	CHECK(Lua::getUserdata<Creature>(L, -1) == scheduled.get());
	CHECK(metatableName(L, -1) == "Monster");
	lua_settop(L, top);
}

// A non-creature argument still goes by its metatable, and leaves the stack
// as it found it.
TEST_CASE(timer_argument_without_a_recorded_id_keeps_its_metatable_path)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	lua_pushinteger(L, 7);
	Lua::resolveTimerArgument(L, std::nullopt);
	CHECK(lua_gettop(L) == top + 1);
	CHECK(lua_tointeger(L, -1) == 7);
	lua_pop(L, 1);

	auto creature = makeCreature(0x40001024, "Unrecorded");
	pushCreature(L, creature.get());
	Lua::resolveTimerArgument(L, std::nullopt);
	CHECK(lua_gettop(L) == top + 1);
	CHECK(Lua::getUserdata<Creature>(L, -1) == creature.get());
	lua_settop(L, top);
}

// debug.getregistry() reaches the cache table, so a script can store any
// userdata under a creature's ID. Such an entry is rejected before its
// contents are read (ASan flags the read of a block smaller than a pointer).
TEST_CASE(foreign_userdata_in_the_cache_table_is_never_read)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001025, "Planted");
	for (size_t size : {size_t{0}, size_t{1}, sizeof(void*) * 2}) {
		Lua::pushCreatureUserdataCacheTable(L);
		void* planted = lua_newuserdatauv(L, size, 0);
		if (size >= sizeof(void*)) {
			// Same size as a handle and pointing at the creature, but no token.
			std::memset(planted, 0, size);
			*static_cast<Creature**>(planted) = creature.get();
			luaL_getmetatable(L, "Monster");
			lua_setmetatable(L, -2);
		}
		lua_rawseti(L, -2, creature->getID());
		lua_pop(L, 1);

		Lua::resetCreatureUserdataCacheStats();
		pushCreature(L, creature.get());
		CHECK(Lua::getCreatureUserdataCacheStats().hits == 0);
		CHECK(Lua::getCreatureUserdataCacheStats().stale == 1);
		CHECK(Lua::getCreatureLifetimeToken(L, -1) != nullptr);
		CHECK(Lua::getUserdata<Creature>(L, -1) == creature.get());
		CHECK(metatableName(L, -1) == "Monster");
		lua_settop(L, top);
	}
}

// Weak values: entries vanish with their userdata; the cache does not grow
// with the number of creatures that ever existed.
TEST_CASE(cache_does_not_grow_without_bound)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	for (uint32_t i = 0; i < 5000; ++i) {
		auto creature = makeCreature(0x40100000 + i, "Transient");
		pushCreature(L, creature.get());
		lua_settop(L, top);
	}
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);
	CHECK(cacheEntries(L) == 0);
	CHECK(Lua::getCreatureUserdataCacheStats().inserts == 5000);
}

// A collected entry is gone before its finalizer runs, so a push after a
// collection never sees a finalized userdata.
TEST_CASE(collected_userdata_is_replaced_by_a_fresh_one)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x40001009, "Collected");
	pushCreature(L, creature.get());
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);
	CHECK(cacheEntries(L) == 0);

	pushCreature(L, creature.get());
	CHECK(Lua::getUserdata<Creature>(L, -1) == creature.get());
	CHECK(Lua::getCreatureUserdataCacheStats().misses == 2);
	lua_settop(L, top);
}

// A Lua finalizer that resurrects a cached handle during collection must not
// leave a finalized userdata in the cache.
TEST_CASE(resurrected_handle_is_not_served_from_the_cache)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto creature = makeCreature(0x4000100A, "Resurrected");
	const std::string setup =
	    "auditHolder = setmetatable({}, {__gc = function(self) auditResurrected = self.h end})";
	CHECK(luaL_dostring(L, setup.c_str()) == LUA_OK);
	pushCreature(L, creature.get());
	lua_setglobal(L, "incoming");
	CHECK(luaL_dostring(L, "auditHolder.h = incoming; incoming = nil; auditHolder = nil") == LUA_OK);
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);

	pushCreature(L, creature.get());
	lua_getglobal(L, "auditResurrected");
	// Whatever the resurrected handle is now, the push must return a handle
	// that resolves to the creature, and the cache must never return a
	// finalized one (its raw pointer is cleared by __gc).
	CHECK(Lua::getUserdata<Creature>(L, top + 1) == creature.get());
	if (lua_type(L, top + 2) == LUA_TUSERDATA && !lua_rawequal(L, top + 1, top + 2)) {
		CHECK(Lua::getUserdata<Creature>(L, top + 2) == nullptr);
	}
	lua_settop(L, top);
	CHECK(luaL_dostring(L, "auditResurrected = nil") == LUA_OK);
}

TFS_TEST_MAIN()

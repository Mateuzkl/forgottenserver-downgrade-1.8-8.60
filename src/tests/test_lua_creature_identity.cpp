// Regression tests for the identity of creature userdata in Lua (ABA).
//
// A creature userdata stores a raw Creature* next to a lifetime token. Before
// the fix, any userdata created by pushUserdata<Player|Monster|Npc>() followed
// by setMetatable(L, -1, "Player") (instead of setCreatureMetatable) had no
// token, and validation fell back to "is *some* creature alive at this raw
// address?" (Creature::isAlive). Once the original creature was freed and a new
// one was allocated at the same address, a handle kept by a script (global,
// addEvent argument, cached table entry) silently operated on the new creature.
//
// Address reuse is made deterministic here by constructing successive players
// in the same storage, which is exactly what the allocator may do on its own.

#include "../otpch.h"

#include "../game.h"
#include "../luascript.h"
#include "../monster.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "test_support.h"

#include <algorithm>
#include <memory>
#include <new>
#include <utility>

extern LuaEnvironment g_luaEnvironment;

namespace {

struct LuaFixture
{
	LuaFixture() { CHECK(g_luaEnvironment.initState()); }
	~LuaFixture() { g_luaEnvironment.closeState(); }
	lua_State* L() const { return g_luaEnvironment.getLuaState(); }
};

// Constructs players one at a time in one fixed slot, so every player made by
// the same arena has the same address. The shared_ptr owns only the lifetime;
// the deleter runs the destructor and leaves the storage for the next player.
class SameAddressArena
{
public:
	std::shared_ptr<Player> make(const char* name)
	{
		auto* raw = new (storage) Player(nullptr);
		std::shared_ptr<Player> player(raw, [](Player* p) { std::destroy_at(p); });
		player->setName(name);
		player->setGroup(std::make_shared<Group>());
		return player;
	}
	const void* address() const { return storage; }

private:
	alignas(Player) unsigned char storage[sizeof(Player)];
};

SameAddressArena& arena()
{
	static auto* instance = new SameAddressArena();
	return *instance;
}

std::shared_ptr<Player> makePlayer(const char* name)
{
	auto player = std::make_shared<Player>(nullptr);
	player->setName(name);
	player->setGroup(std::make_shared<Group>());
	return player;
}

std::string runString(lua_State* L, const char* code)
{
	const int top = lua_gettop(L);
	if (luaL_dostring(L, code) != LUA_OK) {
		std::string error = lua_tostring(L, -1);
		lua_settop(L, top);
		throw std::runtime_error("lua error: " + error);
	}
	std::string result = lua_isstring(L, -1) ? lua_tostring(L, -1) : std::string(luaL_typename(L, -1));
	lua_settop(L, top);
	return result;
}

} // namespace

// The exact pattern used by most call sites (events.cpp, npc.cpp, actions.cpp,
// movement.cpp, talkaction.cpp, ...): pushUserdata<Player> + setMetatable.
TEST_CASE(stale_player_handle_does_not_resolve_to_new_player_at_same_address)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto first = arena().make("First");
	Lua::pushUserdata<Player>(L, first.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "staleHandle");

	CHECK(runString(L, "return staleHandle:getName()") == "First");

	first.reset();
	auto second = arena().make("Second");
	CHECK(static_cast<const void*>(second.get()) == arena().address());
	CHECK(Creature::isAlive(second.get()));

	lua_getglobal(L, "staleHandle");
	CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	CHECK(Lua::getUserdata<Creature>(L, -1) == nullptr);
	lua_pop(L, 1);
	CHECK(runString(L, "return staleHandle:getName()") == "nil");

	runString(L, "staleHandle = nil; collectgarbage('collect')");
}

TEST_CASE(stale_creature_handle_does_not_resolve_after_address_reuse_via_set_creature_metatable)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto first = arena().make("First");
	Lua::pushUserdata<Creature>(L, first.get());
	Lua::setCreatureMetatable(L, -1, first.get());
	lua_setglobal(L, "staleHandle");

	CHECK(runString(L, "return staleHandle:getName()") == "First");
	first.reset();
	auto second = arena().make("Second");
	CHECK(static_cast<const void*>(second.get()) == arena().address());

	CHECK(runString(L, "return staleHandle:getName()") == "nil");
	runString(L, "staleHandle = nil; collectgarbage('collect')");
}

// A handle that a delayed callback (addEvent argument, closure upvalue, table)
// kept across the death of its creature must not reach the replacement.
TEST_CASE(stale_handle_in_closure_and_table_does_not_reach_replacement)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto first = arena().make("First");
	Lua::pushUserdata<Player>(L, first.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "incoming");
	runString(L,
	          "local kept = incoming; incoming = nil; "
	          "auditCache = {kept}; "
	          "auditDelayed = function() return kept:getName() end");

	first.reset();
	auto second = arena().make("Second");

	CHECK(runString(L, "return auditDelayed()") == "nil");
	CHECK(runString(L, "return auditCache[1]:getName()") == "nil");
	runString(L, "auditCache = nil; auditDelayed = nil; collectgarbage('collect')");
}

TEST_CASE(fresh_handle_to_replacement_works_and_never_equals_stale_handle)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto first = arena().make("First");
	Lua::pushUserdata<Player>(L, first.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "staleHandle");
	Lua::pushUserdata<Player>(L, first.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "staleTwin");

	CHECK(runString(L, "return tostring(staleHandle == staleTwin)") == "true");

	first.reset();
	auto second = arena().make("Second");
	Lua::pushUserdata<Player>(L, second.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "freshHandle");

	CHECK(runString(L, "return freshHandle:getName()") == "Second");
	// Same address, different creature: never equal.
	CHECK(runString(L, "return tostring(staleHandle == freshHandle)") == "false");
	// Two handles to the same dead creature keep their identity.
	CHECK(runString(L, "return tostring(staleHandle == staleTwin)") == "true");
	runString(L, "staleHandle = nil; staleTwin = nil; freshHandle = nil; collectgarbage('collect')");
}

TEST_CASE(handles_to_two_different_dead_creatures_are_not_equal)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto a = makePlayer("A");
	auto b = makePlayer("B");
	Lua::pushUserdata<Player>(L, a.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "handleA");
	Lua::pushUserdata<Player>(L, b.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "handleB");

	CHECK(runString(L, "return tostring(handleA == handleB)") == "false");
	a.reset();
	b.reset();
	// Previously both resolved to nil and compared equal.
	CHECK(runString(L, "return tostring(handleA == handleB)") == "false");
	runString(L, "handleA = nil; handleB = nil; collectgarbage('collect')");
}

// A creature handle with the current layout (pointer + serial, two user
// values) and creature metatable, but no token in user value 1. It must be
// rejected even though a live creature sits at that address. The pre-fix layout
// (a bare pointer) is rejected too, by its size alone.
TEST_CASE(creature_userdata_without_lifetime_token_is_rejected)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto player = makePlayer("Live");
	auto* block = static_cast<Lua::CreatureHandleBlock*>(lua_newuserdatauv(L, sizeof(Lua::CreatureHandleBlock), 2));
	block->raw = player.get();
	block->serial = Lua::nextCreatureHandleSerial();
	luaL_getmetatable(L, "Player");
	lua_setmetatable(L, -2);

	CHECK(Creature::isAlive(player.get()));
	CHECK(Lua::getCreatureLifetimeToken(L, -1) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	lua_pop(L, 1);

	auto** raw = static_cast<Player**>(lua_newuserdatauv(L, sizeof(Player*), 2));
	*raw = player.get();
	luaL_getmetatable(L, "Player");
	lua_setmetatable(L, -2);
	CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	lua_pop(L, 1);
}

// debug.setuservalue (or any C code) can put an arbitrary userdata in slot 1.
// It must not be reinterpreted as a weak_ptr.
TEST_CASE(forged_lifetime_token_is_rejected)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	CHECK(Lua::getUserdata<Player>(L, -1) == player.get());

	auto* forged = static_cast<unsigned char*>(lua_newuserdatauv(L, sizeof(std::weak_ptr<Creature>), 0));
	std::fill_n(forged, sizeof(std::weak_ptr<Creature>), static_cast<unsigned char>(0xAB));
	lua_setiuservalue(L, -2, 1);

	CHECK(Lua::getCreatureLifetimeToken(L, -1) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	lua_settop(L, top);
}

// debug.getmetatable + debug.setmetatable can give any userdata the token's
// metatable (and so its __gc). Neither validation nor the finalizer may then
// treat its bytes as a token.
TEST_CASE(token_metatable_on_a_foreign_userdata_is_not_trusted)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	const int handle = lua_gettop(L);
	lua_getiuservalue(L, handle, 1);
	CHECK(lua_getmetatable(L, -1) == 1);
	const int tokenMetatable = lua_gettop(L);

	// Too small for a token: the finalizer must not write a weak_ptr into it.
	lua_newuserdatauv(L, 1, 0);
	lua_pushvalue(L, tokenMetatable);
	lua_setmetatable(L, -2);
	CHECK(Lua::toCreatureLifetimeToken(L, -1) == nullptr);
	lua_pop(L, 1);

	// Right size, wrong content (no magic): rejected as well.
	auto* sameSize = static_cast<unsigned char*>(lua_newuserdatauv(L, sizeof(Lua::CreatureLifetimeToken), 0));
	std::fill_n(sameSize, sizeof(Lua::CreatureLifetimeToken), static_cast<unsigned char>(0xCD));
	lua_pushvalue(L, tokenMetatable);
	lua_setmetatable(L, -2);
	CHECK(Lua::toCreatureLifetimeToken(L, -1) == nullptr);
	lua_setiuservalue(L, handle, 1);
	CHECK(Lua::getCreatureLifetimeToken(L, handle) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, handle) == nullptr);

	lua_settop(L, top);
	// Both forgeries are now garbage; their (token) finalizer runs here.
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);
}

// A genuine token moved onto another creature's handle must not redirect that
// handle to the token's creature.
TEST_CASE(token_moved_from_another_handle_does_not_redirect)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto victim = makePlayer("Victim");
	auto other = makePlayer("Other");
	Lua::pushUserdata<Player>(L, victim.get());
	Lua::setMetatable(L, -1, "Player");
	const int victimHandle = lua_gettop(L);
	Lua::pushUserdata<Player>(L, other.get());
	Lua::setMetatable(L, -1, "Player");
	const int otherHandle = lua_gettop(L);

	lua_getiuservalue(L, otherHandle, 1);
	lua_setiuservalue(L, victimHandle, 1);
	CHECK(Lua::getUserdata<Player>(L, victimHandle) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, otherHandle) == other.get());
	lua_settop(L, top);
}

// The ABA variant of the above: the replacement lives at the stale handle's
// address, so its genuine token would pass the address check. A token only
// vouches for the userdata it was created for, and the stale handle's
// finalizer must not empty the replacement's token.
TEST_CASE(token_moved_into_a_stale_handle_at_the_same_address_is_rejected)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto first = arena().make("First");
	Lua::pushUserdata<Player>(L, first.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "staleHandle");
	first.reset();
	auto second = arena().make("Second");
	CHECK(static_cast<const void*>(second.get()) == arena().address());
	Lua::pushUserdata<Player>(L, second.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "freshHandle");

	lua_getglobal(L, "staleHandle");
	lua_getglobal(L, "freshHandle");
	lua_getiuservalue(L, -1, 1);
	lua_setiuservalue(L, -3, 1); // move second's token into the stale handle
	CHECK(Lua::getCreatureLifetimeToken(L, -2) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, -2) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, -1) == second.get());
	lua_settop(L, top);
	CHECK(runString(L, "return tostring(staleHandle:getName())") == "nil");
	CHECK(runString(L, "return freshHandle:getName()") == "Second");

	// Collect the stale handle; its finalizer must leave the token alone.
	runString(L, "staleHandle = nil; collectgarbage('collect'); collectgarbage('collect')");
	CHECK(runString(L, "return freshHandle:getName()") == "Second");
	runString(L, "freshHandle = nil; collectgarbage('collect')");
}

// Lua-side address reuse, made deterministic: the allocator parks the memory
// of the first userdata allocated while recording, and hands that exact block
// to the next userdata of the same size once it is freed (also under ASan,
// whose quarantine would otherwise delay the reuse).
struct UserdataReuseAllocator
{
	UserdataReuseAllocator() = default;
	UserdataReuseAllocator(const UserdataReuseAllocator&) = delete;
	UserdataReuseAllocator& operator=(const UserdataReuseAllocator&) = delete;
	// RAII: a failed CHECK unwinds past the end of the test, and the state
	// (closed later by LuaFixture) must not keep this object as its allocator.
	~UserdataReuseAllocator() { uninstall(); }

	lua_State* installedOn = nullptr;
	lua_Alloc base = nullptr;
	void* baseUd = nullptr;
	bool recording = false;
	void* target = nullptr;
	size_t targetSize = 0;
	void* parked = nullptr;

	static void* alloc(void* ud, void* ptr, size_t osize, size_t nsize)
	{
		auto* self = static_cast<UserdataReuseAllocator*>(ud);
		if (ptr && nsize == 0 && ptr == self->target && !self->parked) {
			self->parked = ptr; // freed by the GC: keep it for the next handle
			self->target = nullptr;
			return nullptr;
		}
		if (!ptr && osize == LUA_TUSERDATA && nsize == self->targetSize && self->parked) {
			return std::exchange(self->parked, nullptr);
		}
		void* result = self->base(self->baseUd, ptr, osize, nsize);
		if (self->recording && !ptr && osize == LUA_TUSERDATA && result) {
			self->recording = false;
			self->target = result;
			self->targetSize = nsize;
		}
		return result;
	}
	void install(lua_State* L)
	{
		base = lua_getallocf(L, &baseUd);
		lua_setallocf(L, &UserdataReuseAllocator::alloc, this);
		installedOn = L;
	}
	void uninstall()
	{
		if (!installedOn) {
			return;
		}
		if (parked) {
			base(baseUd, std::exchange(parked, nullptr), targetSize, 0);
		}
		lua_setallocf(std::exchange(installedOn, nullptr), base, baseUd);
	}
};

// A script keeps a handle's token, detaches it (so the handle's finalizer
// cannot empty it) and lets the handle be collected. A new handle then gets
// the collected handle's memory. The kept token must not be accepted by it:
// identity is not an address that Lua can reuse.
TEST_CASE(retained_token_is_not_accepted_by_a_new_handle_at_the_collected_owners_address)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);
	auto victim = makePlayer("Victim");
	auto other = makePlayer("Other");

	UserdataReuseAllocator reuse;
	reuse.install(L);
	reuse.recording = true;
	Lua::pushUserdata<Player>(L, victim.get()); // the handle is the first userdata allocated
	Lua::setMetatable(L, -1, "Player");
	CHECK(reuse.target != nullptr);
	const void* collectedAddress = lua_touserdata(L, -1);
	lua_getiuservalue(L, -1, 1);
	lua_setglobal(L, "retainedToken");
	lua_pushnil(L);
	lua_setiuservalue(L, -2, 1); // detach: the finalizer no longer reaches the token
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);
	CHECK(reuse.parked != nullptr); // the handle was collected

	Lua::pushUserdata<Player>(L, other.get());
	Lua::setMetatable(L, -1, "Player");
	const int reused = lua_gettop(L);
	CHECK(lua_touserdata(L, reused) == collectedAddress);
	lua_getglobal(L, "retainedToken");
	lua_setiuservalue(L, reused, 1);
	CHECK(Lua::getCreatureLifetimeToken(L, reused) == nullptr);
	CHECK(Lua::getUserdata<Player>(L, reused) == nullptr);

	// It must not compare equal to a genuine handle of the token's creature.
	Lua::pushUserdata<Player>(L, victim.get());
	Lua::setMetatable(L, -1, "Player");
	const int genuine = lua_gettop(L);
	CHECK(!Lua::isSameCreatureIdentity(L, reused, genuine));
	lua_pushvalue(L, reused);
	lua_setglobal(L, "reusedHandle");
	lua_pushvalue(L, genuine);
	lua_setglobal(L, "victimHandle");
	CHECK(runString(L, "return tostring(reusedHandle == victimHandle)") == "false");
	CHECK(runString(L, "return victimHandle:getName()") == "Victim");

	lua_settop(L, top);
	runString(L, "retainedToken = nil; reusedHandle = nil; victimHandle = nil");
	lua_gc(L, LUA_GCCOLLECT);
	reuse.uninstall();
}

// debug.setmetatable can give a creature metatable (so luaCreatureGC and
// every Creature method) to a userdata of any size and content. Neither the
// finalizer nor remove() may write into it.
TEST_CASE(creature_metatable_on_a_foreign_userdata_is_not_written)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	auto* tiny = static_cast<unsigned char*>(lua_newuserdatauv(L, 1, 0)); // smaller than a pointer
	*tiny = 0x5A;
	luaL_getmetatable(L, "Player");
	lua_setmetatable(L, -2);
	const int tinyHandle = lua_gettop(L);
	// Exactly a handle's size, a live creature's address in front, no token.
	auto* sameSize = static_cast<Player**>(lua_newuserdatauv(L, sizeof(Lua::CreatureHandleBlock), 2));
	*sameSize = player.get();
	luaL_getmetatable(L, "Player");
	lua_setmetatable(L, -2);
	const int sameSizeHandle = lua_gettop(L);

	for (int handle : {tinyHandle, sameSizeHandle}) {
		CHECK(Lua::getUserdata<Player>(L, handle) == nullptr);
		lua_pushvalue(L, handle);
		lua_setglobal(L, "foreign");
		runString(L, "Creature.remove(foreign); foreign = nil");
		luaL_getmetatable(L, "Player");
		lua_getfield(L, -1, "__gc");
		lua_pushvalue(L, handle);
		CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
		lua_settop(L, sameSizeHandle);
	}
	CHECK(*tiny == 0x5A);
	CHECK(*sameSize == player.get());
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
}

// Creature.remove(x) with another userdata type, from plain Lua (no debug
// library), must not write into it.
TEST_CASE(creature_remove_on_another_userdata_type_does_not_touch_it)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "someCreature");
	auto* other = static_cast<Player**>(lua_newuserdatauv(L, sizeof(Player*), 0));
	*other = player.get();
	lua_setglobal(L, "notACreature");
	runString(L, "Creature.remove(notACreature)");
	lua_getglobal(L, "notACreature");
	CHECK(*static_cast<Player**>(lua_touserdata(L, -1)) == player.get());
	lua_pop(L, 1);
	CHECK(runString(L, "return someCreature:getName()") == "Live");
	runString(L, "someCreature = nil; notACreature = nil; collectgarbage('collect')");
}

TEST_CASE(binding_is_idempotent_and_set_creature_metatable_keeps_the_original_token)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	auto other = makePlayer("Other");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::CreatureLifetimeToken* token = Lua::getCreatureLifetimeToken(L, -1);
	CHECK(token != nullptr);

	// A second bind (setCreatureMetatable after pushUserdata) must neither
	// replace the token nor rebind it to another creature.
	Lua::setCreatureMetatable(L, -1, player.get());
	Lua::bindCreatureLifetime(L, -1, other.get());
	CHECK(Lua::getCreatureLifetimeToken(L, -1) == token);
	CHECK(Lua::getUserdata<Player>(L, -1) == player.get());
	CHECK(lua_gettop(L) == top + 1);
	lua_settop(L, top);
}

TEST_CASE(validation_does_not_leak_lua_stack_slots)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	for (int i = 0; i < 1000; ++i) {
		CHECK(Lua::getUserdata<Player>(L, -1) == player.get());
	}
	player.reset();
	for (int i = 0; i < 1000; ++i) {
		CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	}
	// A handle-sized userdata with no user values at all: passes the size
	// check and reaches lua_getiuservalue, which returns LUA_TNONE.
	lua_newuserdatauv(L, sizeof(Lua::CreatureHandleBlock), 0);
	for (int i = 0; i < 1000; ++i) {
		CHECK(Lua::getCreatureLifetimeToken(L, -1) == nullptr);
	}
	CHECK(lua_gettop(L) == top + 2);
	lua_settop(L, top);
}

TEST_CASE(type_conversions_follow_the_bound_creature)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Creature>(L, player.get());
	Lua::setCreatureMetatable(L, -1, player.get());
	// Absolute index: getThing() pushes the metatable before reading the value.
	const int handle = lua_gettop(L);
	CHECK(Lua::getUserdata<Creature>(L, handle) == player.get());
	CHECK(Lua::getUserdata<Player>(L, handle) == player.get());
	CHECK(Lua::getUserdata<Monster>(L, handle) == nullptr);
	CHECK(Lua::getCreature(L, handle) == player.get());
	CHECK(Lua::getPlayer(L, handle) == player.get());
	CHECK(Lua::getThing(L, handle) == player.get());
	lua_settop(L, top);
}

TEST_CASE(removed_creature_is_not_resolved_while_still_owned)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	player->setRemoved();
	CHECK(Lua::getUserdata<Player>(L, -1) == nullptr);
	lua_settop(L, top);
}

// Logout + relogin: the character comes back as a new Player object (possibly
// at the old address). The old session's handle must stay dead.
TEST_CASE(relogin_does_not_revive_old_session_handle)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto session1 = arena().make("Knight");
	Lua::pushUserdata<Player>(L, session1.get());
	Lua::setMetatable(L, -1, "Player");
	lua_setglobal(L, "oldSession");
	session1->setRemoved();
	session1.reset();

	auto session2 = arena().make("Knight");
	CHECK(static_cast<const void*>(session2.get()) == arena().address());
	CHECK(runString(L, "return oldSession:getName()") == "nil");
	runString(L, "oldSession = nil; collectgarbage('collect')");
}

TEST_CASE(repeated_finalizers_are_safe_and_invalidate_the_handle)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get());
	Lua::setMetatable(L, -1, "Player");
	const int handle = lua_gettop(L);

	luaL_getmetatable(L, "Player");
	lua_getfield(L, -1, "__gc");
	CHECK(lua_isfunction(L, -1));
	for (int i = 0; i < 3; ++i) {
		lua_pushvalue(L, -1);
		lua_pushvalue(L, handle);
		CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
	}
	CHECK(Lua::getUserdata<Player>(L, handle) == nullptr);

	// The token finalizer is idempotent as well.
	lua_getiuservalue(L, handle, 1);
	const int token = lua_gettop(L);
	CHECK(lua_getmetatable(L, token) == 1);
	lua_getfield(L, -1, "__gc");
	for (int i = 0; i < 3; ++i) {
		lua_pushvalue(L, -1);
		lua_pushvalue(L, token);
		CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
	}
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
}

// A Lua finalizer that runs after the creature handle (and its token) were
// finalized in the same cycle must still see a safe, expired handle.
TEST_CASE(handle_reached_from_a_later_lua_finalizer_is_expired_not_dangling)
{
	LuaFixture f;
	lua_State* L = f.L();

	// Lua runs finalizers in reverse order of marking. The holder is marked
	// first and the handle (and its token) after it, so in the collection the
	// handle and token are finalized BEFORE the holder's __gc reads the handle.
	// The creature stays alive throughout, so only the finalizers can make the
	// handle read as nil, and only the token finalizer can empty the token.
	lua_register(L, "auditTokenIsEmpty", [](lua_State* L) -> int {
		const Lua::CreatureLifetimeToken* token = Lua::getCreatureLifetimeToken(L, 1);
		lua_pushboolean(L, token && token->ref.expired());
		return 1;
	});
	runString(L,
	          "auditSeen = 'unset'; auditTokenEmpty = 'unset'; "
	          "auditHolder = setmetatable({}, {__gc = function(self) "
	          "  auditSeen = tostring(self.h:getName()); "
	          "  auditTokenEmpty = tostring(auditTokenIsEmpty(self.h)) "
	          "end})");
	auto player = makePlayer("Live");
	Lua::pushUserdata<Player>(L, player.get()); // token marked for finalization here
	Lua::setMetatable(L, -1, "Player");          // handle marked here, after it
	lua_setglobal(L, "incoming");
	runString(L, "auditHolder.h = incoming; incoming = nil; auditHolder = nil");
	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);
	// Marking order holder -> token -> handle, so finalization order is
	// handle -> token -> holder: the holder sees both already finalized.
	CHECK(runString(L, "return auditSeen") == "nil");
	CHECK(runString(L, "return auditTokenEmpty") == "true");
}

// Shutdown: the Lua state is closed while handles to live and dead creatures
// are still reachable. Finalizers must run without touching freed objects.
TEST_CASE(closing_the_state_with_outstanding_handles_is_safe)
{
	auto survivor = makePlayer("Survivor");
	{
		LuaFixture f;
		lua_State* L = f.L();
		auto dead = makePlayer("Dead");
		Lua::pushUserdata<Player>(L, survivor.get());
		Lua::setMetatable(L, -1, "Player");
		lua_setglobal(L, "survivorHandle");
		Lua::pushUserdata<Player>(L, dead.get());
		Lua::setMetatable(L, -1, "Player");
		lua_setglobal(L, "deadHandle");
		dead.reset();
	}
	CHECK(survivor.use_count() == 1);
}

// Stress: many generations of creatures at one address, each leaving a
// handle behind. Only the current generation may ever resolve.
TEST_CASE(many_generations_at_one_address_never_cross_resolve)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	std::shared_ptr<Player> current;
	constexpr int generations = 200;
	// Each push needs one slot to keep plus two transient ones.
	CHECK(lua_checkstack(L, generations + 8));
	for (int i = 0; i < generations; ++i) {
		current.reset();
		current = arena().make("Gen");
		Lua::pushUserdata<Player>(L, current.get());
		Lua::setMetatable(L, -1, "Player");
	}
	CHECK(lua_gettop(L) == top + generations);
	for (int i = 1; i < generations; ++i) {
		CHECK(Lua::getUserdata<Player>(L, top + i) == nullptr);
	}
	CHECK(Lua::getUserdata<Player>(L, top + generations) == current.get());
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
}

TFS_TEST_MAIN()

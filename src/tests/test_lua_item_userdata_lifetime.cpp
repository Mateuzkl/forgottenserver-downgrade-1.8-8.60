// Regression tests for item userdata (Item / Container / Teleport) finalization
// and released handles.
//
// 1. luaItemGC used std::destroy_at on the handle's shared_ptr without
//    constructing a new one. Lua runs finalizers in reverse order of marking,
//    so a Lua __gc that runs later in the same cycle can still reach the item
//    handle; it then read a destroyed shared_ptr whose stale bits pointed at an
//    Item that the destruction had just freed (use-after-free), and a second
//    finalization decremented the reference count again (double release).
// 2. Lua::getThing dereferenced the handle's shared_ptr for Container and
//    Teleport handles without a null check. The pointer is empty after
//    item:remove() on an already-removed item or a failed removal, so a plain
//    `container == other` from a script dereferenced null.

#include "../otpch.h"

#include "../container.h"
#include "../game.h"
#include "../item.h"
#include "../luascript.h"
#include "../scriptmanager.h"
#include "../teleport.h"
#include "test_support.h"

#include <memory>

extern LuaEnvironment g_luaEnvironment;

namespace {

struct LuaFixture
{
	LuaFixture() { CHECK(g_luaEnvironment.initState()); }
	~LuaFixture() { g_luaEnvironment.closeState(); }
	lua_State* L() const { return g_luaEnvironment.getLuaState(); }
};

void pushItemHandle(lua_State* L, const std::shared_ptr<Item>& item)
{
	Lua::pushSharedPtr(L, item);
	Lua::setItemMetatable(L, -1, item.get());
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

TEST_CASE(released_container_handle_compares_without_dereferencing_null)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto container = std::make_shared<Container>(0, 1);
	pushItemHandle(L, container);
	lua_setglobal(L, "released");
	pushItemHandle(L, container);
	lua_setglobal(L, "other");

	// Not on a tile, so isRemoved(): remove() releases the handle's pointer.
	CHECK(runString(L, "return tostring(released:remove())") == "false");
	CHECK(runString(L, "return tostring(released == other)") == "false");
	CHECK(runString(L, "return tostring(other == released)") == "false");

	// Two released handles name no item at all: not equal either (they used
	// to compare nil == nil).
	CHECK(runString(L, "return tostring(other:remove())") == "false");
	CHECK(runString(L, "return tostring(released == other)") == "false");
	CHECK(runString(L, "return tostring(rawequal(released, released))") == "true");
	runString(L, "released = nil; other = nil; collectgarbage('collect')");
}

TEST_CASE(released_teleport_handle_compares_without_dereferencing_null)
{
	LuaFixture f;
	lua_State* L = f.L();

	auto teleport = std::make_shared<Teleport>(0);
	pushItemHandle(L, teleport);
	lua_setglobal(L, "released");
	pushItemHandle(L, teleport);
	lua_setglobal(L, "other");

	CHECK(runString(L, "return tostring(released:remove())") == "false");
	CHECK(runString(L, "return tostring(released == other)") == "false");
	runString(L, "released = nil; other = nil; collectgarbage('collect')");
}

TEST_CASE(get_thing_on_released_handles_returns_null)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto container = std::make_shared<Container>(0, 1);
	auto teleport = std::make_shared<Teleport>(0);
	for (const std::shared_ptr<Item>& item : {std::static_pointer_cast<Item>(container),
	                                          std::static_pointer_cast<Item>(teleport)}) {
		pushItemHandle(L, item);
		const int handle = lua_gettop(L);
		CHECK(Lua::getThing(L, handle) == item.get());
		Lua::getSharedPtr<Item>(L, handle).reset();
		CHECK(Lua::getThing(L, handle) == nullptr);
	}
	lua_settop(L, top);
}

// The holder is marked for finalization before the item handle, so in the
// collection the handle is finalized first and the holder's __gc reads it
// afterwards. Lua is the item's only owner: the handle's __gc frees it.
TEST_CASE(item_handle_reached_from_a_later_finalizer_is_released_not_dangling)
{
	LuaFixture f;
	lua_State* L = f.L();

	runString(L,
	          "auditSeen = 'unset'; "
	          "auditHolder = setmetatable({}, {__gc = function(self) auditSeen = tostring(self.h:getId()) end})");

	std::weak_ptr<Item> weakItem;
	{
		auto item = std::make_shared<Item>(0);
		weakItem = item;
		pushItemHandle(L, item);
	}
	lua_setglobal(L, "incoming");
	CHECK(!weakItem.expired());
	runString(L, "auditHolder.h = incoming; incoming = nil; auditHolder = nil");

	lua_gc(L, LUA_GCCOLLECT);
	lua_gc(L, LUA_GCCOLLECT);

	CHECK(weakItem.expired());
	// Before the fix the holder read the destroyed shared_ptr and called
	// getId() on the freed Item (use-after-free; garbage or a crash).
	CHECK(runString(L, "return auditSeen") == "nil");
}

TEST_CASE(repeated_item_finalizer_releases_the_reference_once)
{
	LuaFixture f;
	lua_State* L = f.L();
	const int top = lua_gettop(L);

	auto item = std::make_shared<Item>(0);
	pushItemHandle(L, item);
	const int handle = lua_gettop(L);
	CHECK(item.use_count() == 2);

	luaL_getmetatable(L, "Item");
	lua_getfield(L, -1, "__gc");
	CHECK(lua_isfunction(L, -1));
	for (int i = 0; i < 3; ++i) {
		lua_pushvalue(L, -1);
		lua_pushvalue(L, handle);
		CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
	}
	// Exactly one reference released, however many times __gc ran.
	CHECK(item.use_count() == 1);
	CHECK(Lua::getSharedPtr<Item>(L, handle) == nullptr);
	lua_settop(L, top);
	lua_gc(L, LUA_GCCOLLECT);
	CHECK(item.use_count() == 1);
}

TFS_TEST_MAIN()

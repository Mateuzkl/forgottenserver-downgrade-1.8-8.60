#include "../otpch.h"

#include "../events.h"
#include "../game.h"
#include "../luascript.h"
#include "../monster.h"
#include "../player.h"
#include "../tile.h"
#include "protocolgame_audit_support.h"
#include "protocolgame_owned_fixture.h"
#include "test_support.h"

extern LuaEnvironment g_luaEnvironment;
extern Events* g_events;

namespace {
const Position first{41201, 41201, 7};
const Position second{41203, 41201, 7};
const Position viewpoint{41202, 41202, 7};
constexpr uint32_t testInstance = 42;

void attach(Creature& creature, const Position& pos)
{
	g_game.map.getTile(pos)->internalAddThing(&creature);
	g_game.map.getQTNode(pos.x, pos.y)->addCreature(&creature);
}

void detach(Creature& creature)
{
	const auto pos = creature.getPosition();
	g_game.map.getQTNode(pos.x, pos.y)->removeCreature(&creature);
	creature.getTile()->removeThing(&creature, 0);
	creature.setParent(nullptr);
}

struct Viewer
{
	ProtocolGameOwnedFixture connection;
	std::shared_ptr<Player> player = std::make_shared<Player>(connection.owner);

	explicit Viewer(uint32_t instance)
	{
		player->setGroup(std::make_shared<Group>());
		player->setID();
		player->setInstanceID(instance);
		attach(*player, viewpoint);
		ProtocolGameAuditTestAccess::bind(*connection.owner, player);
	}

	~Viewer()
	{
		ProtocolGameAuditTestAccess::bind(*connection.owner, nullptr);
		detach(*player);
	}

	void clear() { connection.owner->getCurrentBuffer()->reset(); }

	size_t countEffect(const Position& pos, MagicEffectClasses effect) const
	{
		NetworkMessage packet;
		packet.addByte(0x83);
		packet.addPosition(pos);
		packet.add<uint16_t>(effect);
		const auto* expected = packet.getBuffer() + NetworkMessage::INITIAL_BUFFER_POSITION;
		const auto& output = connection.owner->getCurrentBuffer();
		const auto* begin = output->getBuffer() + NetworkMessage::INITIAL_BUFFER_POSITION;
		const auto* end = begin + output->getLength();
		size_t count = 0;
		while (begin != end) {
			begin = std::search(begin, end, expected, expected + packet.getLength());
			if (begin == end) {
				break;
			}
			++count;
			begin += packet.getLength();
		}
		return count;
	}
};

void runLua(lua_State* L, const std::string& code)
{
	if (luaL_dostring(L, code.c_str()) != LUA_OK) {
		throw std::runtime_error(code + ": " + lua_tostring(L, -1));
	}
}

void exerciseTeleports()
{
	CHECK(g_luaEnvironment.initState());
	struct LuaCleanup {
		~LuaCleanup() { g_luaEnvironment.closeState(); }
	} luaCleanup;
	LuaScriptInterface script("Teleport visual test");
	CHECK(script.initState());
	CHECK(script.loadFile("data/lib/compat/compat.lua") == 0);
	lua_State* L = script.getLuaState();

	// The legacy Monster metatable resolves methods through getId(), which
	// consults the event dispatcher and the current script environment.
	Events events;
	struct EventCleanup {
		Events* previous = g_events;
		~EventCleanup() { g_events = previous; }
	} eventCleanup;
	g_events = &events;
	CHECK(script.reserveScriptEnv());
	struct ScriptCleanup {
		~ScriptCleanup() { LuaScriptInterface::resetScriptEnv(); }
	} scriptCleanup;
	script.getScriptEnv()->setScriptId(EVENT_ID_USER, &script);

	for (const Position& pos : {first, second, viewpoint}) {
		auto tile = std::make_unique<StaticTile>(pos.x, pos.y, pos.z);
		tile->setGround(std::make_shared<Item>(0));
		g_game.map.setTile(pos.x, pos.y, pos.z, std::move(tile));
	}
	struct TileCleanup {
		~TileCleanup()
		{
			for (const Position& pos : {first, second, viewpoint}) {
				g_game.map.removeTile(pos);
			}
		}
	} tileCleanup;

	Viewer nearby(testInstance);
	Viewer otherInstance(0);
	auto type = std::make_shared<MonsterType>();
	type->name = "Test monster";
	type->nameDescription = "a test monster";
	auto subject = std::make_shared<Monster>(type);
	subject->setInstanceID(testInstance);
	CHECK(g_game.internalPlaceCreature(subject.get(), first, false, true));
	struct MonsterCleanup {
		Monster& subject;
		~MonsterCleanup() { g_game.removeCreature(&subject); }
	} monsterCleanup{*subject};
	Lua::pushUserdata<Monster>(L, subject.get());
	Lua::setMetatable(L, -1, "Monster");
	lua_setglobal(L, "subject");

	struct Scenario {
		const char* expression;
		MagicEffectClasses automatic = CONST_ME_NONE;
		bool manual = false;
		bool push = false;
	};
	const Scenario scenarios[] = {
	    {"subject:teleportTo(dest)"},
	    {"subject:teleportTo(dest, false)"},
	    {"subject:teleportTo(dest, true)", CONST_ME_NONE, false, true},
	    {"subject:teleportTo(dest, nil)"},
	    {"subject:teleportTo(dest, false, nil)"},
	    {"subject:teleportTo(dest, false, CONST_ME_NONE)"},
	    {"subject:teleportTo(dest, false, CONST_ME_TELEPORT)", CONST_ME_TELEPORT},
	    {"subject:teleportTo(dest, false, CONST_ME_SMOKE)", CONST_ME_SMOKE},
	    {"subject:teleportTo(dest, CONST_ME_SMOKE)", CONST_ME_SMOKE},
	    {"subject:teleportTo(dest, CONST_ME_NONE)"},
	    {"doTeleportThing(subject:getId(), dest)"},
	    {"doTeleportThing(subject:getId(), dest, false)"},
	    {"doTeleportThing(subject:getId(), dest, true)", CONST_ME_NONE, false, true},
	    {"doTeleportThing(subject, dest, nil, nil)"},
	    {"doTeleportThing(subject:getId(), dest, CONST_ME_SMOKE)", CONST_ME_SMOKE},
	    {"doTeleportThing(subject, dest, false, CONST_ME_SMOKE)", CONST_ME_SMOKE},
	    {"subject:teleportTo(dest)", CONST_ME_NONE, true},
	};
	for (const auto& scenario : scenarios) {
		nearby.clear();
		otherInstance.clear();
		const Position origin = subject->getPosition();
		const Position dest = origin == first ? second : first;
		Lua::pushPosition(L, dest);
		lua_setglobal(L, "dest");
		std::string code = std::string("assert(") + scenario.expression + ")";
		if (scenario.manual) {
			code += "\nassert(dest:sendMagicEffect(CONST_ME_SMOKE, subject:getInstanceId()))";
		}
		runLua(L, code);
		CHECK(subject->getPosition() == dest);
		if (scenario.push) {
			CHECK(subject->getDirection() == (origin.x < dest.x ? DIRECTION_EAST : DIRECTION_WEST));
		}
		for (const auto effect : {CONST_ME_TELEPORT, CONST_ME_SMOKE}) {
			const size_t automatic = scenario.automatic == effect ? 1 : 0;
			CHECK(nearby.countEffect(origin, effect) == automatic);
			CHECK(nearby.countEffect(dest, effect) == automatic + (scenario.manual && effect == CONST_ME_SMOKE));
			CHECK(otherInstance.countEffect(origin, effect) == 0);
			CHECK(otherInstance.countEffect(dest, effect) == 0);
		}
	}

	nearby.clear();
	otherInstance.clear();
	const Position finalPosition = subject->getPosition();
	runLua(L, "assert(subject:teleportTo(dest, false, CONST_ME_TELEPORT))");
	runLua(L, "assert(subject:teleportTo(Position(41205, 41201, 7), false, CONST_ME_SMOKE) == false)");
	CHECK(subject->getPosition() == finalPosition);
	CHECK(nearby.countEffect(finalPosition, CONST_ME_TELEPORT) == 0);
	CHECK(nearby.countEffect(finalPosition, CONST_ME_SMOKE) == 0);
	CHECK(otherInstance.countEffect(finalPosition, CONST_ME_TELEPORT) == 0);
	CHECK(otherInstance.countEffect(finalPosition, CONST_ME_SMOKE) == 0);

	// Native callers that still rely on the internal default keep both effects.
	const Position nativeDestination = finalPosition == first ? second : first;
	CHECK(g_game.internalTeleport(subject.get(), nativeDestination) == RETURNVALUE_NOERROR);
	CHECK(subject->getPosition() == nativeDestination);
	CHECK(nearby.countEffect(finalPosition, CONST_ME_TELEPORT) == 1);
	CHECK(nearby.countEffect(nativeDestination, CONST_ME_TELEPORT) == 1);
	CHECK(otherInstance.countEffect(finalPosition, CONST_ME_TELEPORT) == 0);
	CHECK(otherInstance.countEffect(nativeDestination, CONST_ME_TELEPORT) == 0);
}
} // namespace

TEST_CASE(lua_teleport_magic_effects_are_opt_in_and_instance_scoped)
{
	g_dispatcher.start();
	std::exception_ptr failure;
	bool ran = false;
	g_dispatcher.addTask([&] {
		try {
			exerciseTeleports();
		} catch (...) {
			failure = std::current_exception();
		}
		ran = true;
		g_dispatcher.shutdown();
	});
	g_reactor.runLoop();
	CHECK(ran);
	if (failure) {
		std::rethrow_exception(failure);
	}
}

TFS_TEST_MAIN()

// Cost of handing creatures to Lua callbacks (the C++ -> Lua hot path used by
// onThink, combat, movement and event callbacks).
//
// Each benchmark iteration is one simulated server tick over a population of
// creatures: every creature gets an onThink-style callback, a share of them a
// movement callback, and a share of pairs a combat callback (two creatures).
// Every callback pushes its creature arguments the way production code does
// (pushUserdata<Player> + setMetatable("Player")) and calls a Lua function that
// uses them. Builds unchanged against main, the lifetime fix and the cache.
//
// Counters (per callback unless noted):
//   allocs/cb     Lua allocations (counting lua_Alloc wrapper)
//   luaKB         Lua heap after the run (collectgarbage("count"))
//   tick_p50_us / tick_p99_us   per-tick wall time percentiles
//   rssMB         process max RSS (POSIX only; not reported on Windows)
//   hit% / miss   creature userdata cache (only when the build has one)

#include "../otpch.h"

#include "../game.h"
#include "../luascript.h"
#include "../player.h"
#include "../scriptmanager.h"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

extern LuaEnvironment g_luaEnvironment;

namespace {

struct AllocCounter
{
	lua_Alloc original = nullptr;
	void* originalUd = nullptr;
	uint64_t allocations = 0;
};

AllocCounter allocCounter;

void* countingAlloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
	auto* counter = static_cast<AllocCounter*>(ud);
	if (nsize != 0 && (ptr == nullptr || nsize > osize)) {
		++counter->allocations;
	}
	return counter->original(counter->originalUd, ptr, osize, nsize);
}

constexpr const char* tickScript = R"lua(
function benchOnThink(creature, interval)
	return creature:getId() ~= 0
end
function benchOnMove(creature, fromX, toX)
	local name = creature:getName()
	return #name > 0
end
function benchOnCombat(attacker, target, damage)
	if attacker == target then return 0 end
	return damage + attacker:getId() % 2 - target:getId() % 2
end
)lua";

struct World
{
	std::vector<std::shared_ptr<Player>> creatures;
	lua_State* L = nullptr;
	int onThink = LUA_NOREF, onMove = LUA_NOREF, onCombat = LUA_NOREF;

	explicit World(size_t population)
	{
		if (!g_luaEnvironment.initState()) {
			throw std::runtime_error("initState failed");
		}
		L = g_luaEnvironment.getLuaState();
		allocCounter.original = lua_getallocf(L, &allocCounter.originalUd);
		lua_setallocf(L, countingAlloc, &allocCounter);
		if (luaL_dostring(L, tickScript) != LUA_OK) {
			throw std::runtime_error(lua_tostring(L, -1));
		}
		for (const char* name : {"benchOnThink", "benchOnMove", "benchOnCombat"}) {
			lua_getglobal(L, name);
			const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
			if (std::string_view(name) == "benchOnThink") onThink = ref;
			else if (std::string_view(name) == "benchOnMove") onMove = ref;
			else onCombat = ref;
		}
		creatures.reserve(population);
		for (size_t i = 0; i < population; ++i) {
			auto player = std::make_shared<Player>(nullptr);
			player->setName(i % 10 == 0 ? "Player" : "Monster");
			player->setID();
			creatures.push_back(std::move(player));
		}
	}

	~World()
	{
		creatures.clear();
		lua_setallocf(L, allocCounter.original, allocCounter.originalUd);
		g_luaEnvironment.closeState();
	}

	void push(Player* player)
	{
		Lua::pushUserdata<Player>(L, player);
		Lua::setMetatable(L, -1, "Player");
	}

	void call(int ref, int args)
	{
		if (lua_pcall(L, args, 1, 0) != LUA_OK) {
			throw std::runtime_error(lua_tostring(L, -1));
		}
		lua_pop(L, 1);
		(void)ref;
	}

	// One server tick. Returns the number of callbacks made.
	uint64_t tick(uint64_t tickIndex)
	{
		uint64_t callbacks = 0;
		const size_t n = creatures.size();
		for (size_t i = 0; i < n; ++i) {
			Player* self = creatures[i].get();
			lua_rawgeti(L, LUA_REGISTRYINDEX, onThink);
			push(self);
			lua_pushinteger(L, 1000);
			call(onThink, 2);
			++callbacks;

			if ((i + tickIndex) % 5 == 0) { // ~20% move this tick
				lua_rawgeti(L, LUA_REGISTRYINDEX, onMove);
				push(self);
				lua_pushinteger(L, static_cast<lua_Integer>(i));
				lua_pushinteger(L, static_cast<lua_Integer>(i + 1));
				call(onMove, 3);
				++callbacks;
			}
			if ((i + tickIndex) % 10 == 0) { // ~10% in combat this tick
				Player* target = creatures[(i * 7 + 3) % n].get();
				lua_rawgeti(L, LUA_REGISTRYINDEX, onCombat);
				push(self);
				push(target);
				lua_pushinteger(L, 100);
				call(onCombat, 3);
				++callbacks;
			}
		}
		return callbacks;
	}
};

void BM_LuaCreatureCallbacksPerTick(benchmark::State& state)
{
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	Lua::setCreatureUserdataCacheEnabled(state.range(1) != 0);
	Lua::setCreatureUserdataCacheStatsEnabled(true);
#endif
	World world(static_cast<size_t>(state.range(0)));
	std::vector<double> tickMicros;
	tickMicros.reserve(4096);
	uint64_t callbacks = 0;
	uint64_t tickIndex = 0;

	// Warm up: let the GC reach its steady state.
	for (int i = 0; i < 20; ++i) world.tick(tickIndex++);
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	Lua::resetCreatureUserdataCacheStats();
#endif
	allocCounter.allocations = 0;

	for (auto _ : state) {
		const auto start = std::chrono::steady_clock::now();
		callbacks += world.tick(tickIndex++);
		tickMicros.push_back(
		    std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
	}

	std::sort(tickMicros.begin(), tickMicros.end());
	auto percentile = [&](double p) {
		return tickMicros.empty() ? 0.0 : tickMicros[std::min(tickMicros.size() - 1,
		                                                    static_cast<size_t>(p * tickMicros.size()))];
	};

	state.SetItemsProcessed(static_cast<int64_t>(callbacks));
	state.counters["allocs/cb"] =
	    benchmark::Counter(callbacks ? static_cast<double>(allocCounter.allocations) / callbacks : 0.0);
	state.counters["luaKB"] = benchmark::Counter(static_cast<double>(lua_gc(world.L, LUA_GCCOUNT)));
	state.counters["tick_p50_us"] = benchmark::Counter(percentile(0.50));
	state.counters["tick_p99_us"] = benchmark::Counter(percentile(0.99));
#if !defined(_WIN32)
	rusage usage{};
	getrusage(RUSAGE_SELF, &usage);
	state.counters["rssMB"] = benchmark::Counter(static_cast<double>(usage.ru_maxrss) / 1024.0);
#endif
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	const auto stats = Lua::getCreatureUserdataCacheStats();
	const double lookups = static_cast<double>(stats.hits + stats.misses);
	state.counters["hit%"] = benchmark::Counter(lookups > 0 ? 100.0 * stats.hits / lookups : 0.0);
	state.counters["miss"] = benchmark::Counter(static_cast<double>(stats.misses));
#endif
}

// Small server, medium server, crowded server.
// Args: population, cache (1 = on, 0 = off; ignored by builds without a cache).
BENCHMARK(BM_LuaCreatureCallbacksPerTick)
    ->ArgNames({"creatures", "cache"})
    ->Args({250, 1})->Args({250, 0})
    ->Args({2000, 1})->Args({2000, 0})
    ->Args({10000, 1})->Args({10000, 0})
    ->Unit(benchmark::kMicrosecond)
    ->MinTime(2.0)
    ->Repetitions(5)
    ->ReportAggregatesOnly(true);

// Isolated push cost: one creature pushed and dropped, no Lua call.
void BM_LuaCreaturePushOnly(benchmark::State& state)
{
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	Lua::setCreatureUserdataCacheEnabled(state.range(0) != 0);
#endif
	World world(1);
	Player* player = world.creatures.front().get();
	const int top = lua_gettop(world.L);
	for (auto _ : state) {
		world.push(player);
		lua_settop(world.L, top);
	}
}
BENCHMARK(BM_LuaCreaturePushOnly)->ArgName("cache")->Arg(1)->Arg(0)->Repetitions(5)->ReportAggregatesOnly(true);

// Worst case for the cache: every push is the first push of its creature, so
// with the cache on each one is a miss plus an insert. cache=0 is the same
// pushes without the cache, so the difference is the enabled-cache miss cost.
// stats=0 is the default configuration (counters off); stats=1 adds the
// counter increments and reports hits/misses to confirm every push missed.
constexpr int64_t missPopulation = 20000;
void BM_LuaCreaturePushAllMisses(benchmark::State& state)
{
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	Lua::setCreatureUserdataCacheEnabled(state.range(0) != 0);
	Lua::setCreatureUserdataCacheStatsEnabled(state.range(1) != 0);
	Lua::resetCreatureUserdataCacheStats();
#endif
	World world(static_cast<size_t>(missPopulation));
	const int top = lua_gettop(world.L);
	size_t next = 0;
	for (auto _ : state) {
		world.push(world.creatures[next++].get());
		lua_settop(world.L, top);
	}
#ifdef TFS_HAS_CREATURE_USERDATA_CACHE
	const auto stats = Lua::getCreatureUserdataCacheStats();
	state.counters["hits"] = benchmark::Counter(static_cast<double>(stats.hits));
	state.counters["misses"] = benchmark::Counter(static_cast<double>(stats.misses));
#endif
}
BENCHMARK(BM_LuaCreaturePushAllMisses)
    ->ArgNames({"cache", "stats"})
    ->Args({1, 0})
    ->Args({1, 1})
    ->Args({0, 0})
    ->Iterations(missPopulation)
    ->Repetitions(10)
    ->ReportAggregatesOnly(true);

} // namespace

BENCHMARK_MAIN();

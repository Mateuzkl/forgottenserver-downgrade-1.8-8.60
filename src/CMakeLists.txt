set(tfs_SRC
	${CMAKE_CURRENT_LIST_DIR}/otpch.cpp
	${CMAKE_CURRENT_LIST_DIR}/account_coins.cpp
	${CMAKE_CURRENT_LIST_DIR}/actions.cpp
	${CMAKE_CURRENT_LIST_DIR}/admin.cpp
	${CMAKE_CURRENT_LIST_DIR}/ban.cpp
	${CMAKE_CURRENT_LIST_DIR}/baseevents.cpp
	${CMAKE_CURRENT_LIST_DIR}/bestiary_charm.cpp
	${CMAKE_CURRENT_LIST_DIR}/bed.cpp
	${CMAKE_CURRENT_LIST_DIR}/chat.cpp
	${CMAKE_CURRENT_LIST_DIR}/character_bazaar.cpp
	${CMAKE_CURRENT_LIST_DIR}/combat.cpp
	${CMAKE_CURRENT_LIST_DIR}/condition.cpp
	${CMAKE_CURRENT_LIST_DIR}/configmanager.cpp
	${CMAKE_CURRENT_LIST_DIR}/connection.cpp
	${CMAKE_CURRENT_LIST_DIR}/connection_rate_limiter.cpp
	${CMAKE_CURRENT_LIST_DIR}/container.cpp
	${CMAKE_CURRENT_LIST_DIR}/creature.cpp
	${CMAKE_CURRENT_LIST_DIR}/creatureevent.cpp
	${CMAKE_CURRENT_LIST_DIR}/cylinder.cpp
	${CMAKE_CURRENT_LIST_DIR}/database.cpp
	${CMAKE_CURRENT_LIST_DIR}/databasemanager.cpp
	${CMAKE_CURRENT_LIST_DIR}/databasetasks.cpp
	${CMAKE_CURRENT_LIST_DIR}/decay.cpp
	${CMAKE_CURRENT_LIST_DIR}/depotchest.cpp
	${CMAKE_CURRENT_LIST_DIR}/depotlocker.cpp
	${CMAKE_CURRENT_LIST_DIR}/echo_raid.cpp
	${CMAKE_CURRENT_LIST_DIR}/echo_raid.h
	${CMAKE_CURRENT_LIST_DIR}/events.cpp
	${CMAKE_CURRENT_LIST_DIR}/fileloader.cpp
	${CMAKE_CURRENT_LIST_DIR}/game.cpp
	${CMAKE_CURRENT_LIST_DIR}/globalevent.cpp
	${CMAKE_CURRENT_LIST_DIR}/groups.cpp
	${CMAKE_CURRENT_LIST_DIR}/guild.cpp
	${CMAKE_CURRENT_LIST_DIR}/house.cpp
	${CMAKE_CURRENT_LIST_DIR}/housetile.cpp
	${CMAKE_CURRENT_LIST_DIR}/inbox.cpp
	${CMAKE_CURRENT_LIST_DIR}/iologindata.cpp
	${CMAKE_CURRENT_LIST_DIR}/imbuement.cpp
	${CMAKE_CURRENT_LIST_DIR}/kv/kv.cpp
	${CMAKE_CURRENT_LIST_DIR}/kv/value_wrapper.cpp
	${CMAKE_CURRENT_LIST_DIR}/iomap.cpp
	${CMAKE_CURRENT_LIST_DIR}/iomapserialize.cpp
	${CMAKE_CURRENT_LIST_DIR}/item.cpp
	${CMAKE_CURRENT_LIST_DIR}/items.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaactions.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luachatchannel.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luacombat.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luacondition.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luacontainer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luacreature.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luacreatureevent.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luagame.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaglobalevent.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luagroup.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaguild.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luahouse.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaitem.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaimbuements.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaitemtype.cpp
    ${CMAKE_CURRENT_LIST_DIR}/lualoot.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luamodalwindow.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luamonster.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luamonsterspell.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luamonstertype.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luamoveevent.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luanetworkmessage.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luanpc.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaoutfit.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaparty.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaplayer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaposition.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luazone.cpp
	${CMAKE_CURRENT_LIST_DIR}/logger.cpp
	${CMAKE_CURRENT_LIST_DIR}/loyalty.cpp
	${CMAKE_CURRENT_LIST_DIR}/lootcollection.cpp
	${CMAKE_CURRENT_LIST_DIR}/luascript.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaspells.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luatalkaction.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luateleport.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luatile.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luatown.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luavariant.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luavocation.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaweapons.cpp
    ${CMAKE_CURRENT_LIST_DIR}/luaxml.cpp
	${CMAKE_CURRENT_LIST_DIR}/familiar.cpp
	${CMAKE_CURRENT_LIST_DIR}/mailbox.cpp
	${CMAKE_CURRENT_LIST_DIR}/map.cpp
	${CMAKE_CURRENT_LIST_DIR}/mapcache.cpp
	${CMAKE_CURRENT_LIST_DIR}/market.cpp
	${CMAKE_CURRENT_LIST_DIR}/stash.cpp
	${CMAKE_CURRENT_LIST_DIR}/matrixarea.cpp
	${CMAKE_CURRENT_LIST_DIR}/monster.cpp
	${CMAKE_CURRENT_LIST_DIR}/monsters.cpp
	${CMAKE_CURRENT_LIST_DIR}/mounts.cpp
	${CMAKE_CURRENT_LIST_DIR}/movement.cpp
	${CMAKE_CURRENT_LIST_DIR}/networkmessage.cpp
	${CMAKE_CURRENT_LIST_DIR}/npc.cpp
	${CMAKE_CURRENT_LIST_DIR}/otserv.cpp
	${CMAKE_CURRENT_LIST_DIR}/outfit.cpp
	${CMAKE_CURRENT_LIST_DIR}/outputmessage.cpp
	${CMAKE_CURRENT_LIST_DIR}/party.cpp
	${CMAKE_CURRENT_LIST_DIR}/performance_metrics.cpp
	${CMAKE_CURRENT_LIST_DIR}/player.cpp
	${CMAKE_CURRENT_LIST_DIR}/position.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocol.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocolgame.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocollogin.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocoladmin.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocolspectator.cpp
	${CMAKE_CURRENT_LIST_DIR}/protocolstatus.cpp
	${CMAKE_CURRENT_LIST_DIR}/reactor.cpp
	${CMAKE_CURRENT_LIST_DIR}/raids.cpp
	${CMAKE_CURRENT_LIST_DIR}/rewardchest.cpp
	${CMAKE_CURRENT_LIST_DIR}/rsa.cpp
	${CMAKE_CURRENT_LIST_DIR}/save_manager.cpp
	${CMAKE_CURRENT_LIST_DIR}/scheduler.cpp
	${CMAKE_CURRENT_LIST_DIR}/script.cpp
	${CMAKE_CURRENT_LIST_DIR}/scriptmanager.cpp
	${CMAKE_CURRENT_LIST_DIR}/server.cpp
	${CMAKE_CURRENT_LIST_DIR}/signals.cpp
	${CMAKE_CURRENT_LIST_DIR}/spawn.cpp
	${CMAKE_CURRENT_LIST_DIR}/spectators.cpp
	${CMAKE_CURRENT_LIST_DIR}/spells.cpp
	${CMAKE_CURRENT_LIST_DIR}/storeinbox.cpp
	${CMAKE_CURRENT_LIST_DIR}/store/store_catalog.cpp
	${CMAKE_CURRENT_LIST_DIR}/store/store_daily_offers.cpp
	${CMAKE_CURRENT_LIST_DIR}/store/store_name_validator.cpp
	${CMAKE_CURRENT_LIST_DIR}/store/store_repository.cpp
	${CMAKE_CURRENT_LIST_DIR}/store/store_service.cpp
	${CMAKE_CURRENT_LIST_DIR}/spy.cpp
	${CMAKE_CURRENT_LIST_DIR}/stats.cpp
	${CMAKE_CURRENT_LIST_DIR}/startup_progress.cpp
	${CMAKE_CURRENT_LIST_DIR}/stress_test.cpp
	${CMAKE_CURRENT_LIST_DIR}/talkaction.cpp
	${CMAKE_CURRENT_LIST_DIR}/tasks.cpp
	${CMAKE_CURRENT_LIST_DIR}/thread_pool.cpp
	${CMAKE_CURRENT_LIST_DIR}/teleport.cpp
	${CMAKE_CURRENT_LIST_DIR}/thing.cpp
	${CMAKE_CURRENT_LIST_DIR}/tile.cpp
	${CMAKE_CURRENT_LIST_DIR}/tools.cpp
	${CMAKE_CURRENT_LIST_DIR}/trashholder.cpp
	${CMAKE_CURRENT_LIST_DIR}/unjustifiedkills.cpp
	${CMAKE_CURRENT_LIST_DIR}/vocation.cpp
	${CMAKE_CURRENT_LIST_DIR}/weapon_proficiency.cpp
	${CMAKE_CURRENT_LIST_DIR}/weapons.cpp
	${CMAKE_CURRENT_LIST_DIR}/wildcardtree.cpp
	${CMAKE_CURRENT_LIST_DIR}/world.cpp
	${CMAKE_CURRENT_LIST_DIR}/voice_chat.cpp
	${CMAKE_CURRENT_LIST_DIR}/voice_rooms.cpp
	${CMAKE_CURRENT_LIST_DIR}/xtea.cpp
	${CMAKE_CURRENT_LIST_DIR}/zoneweather.cpp
	${CMAKE_CURRENT_LIST_DIR}/zones.cpp
)

set(tfs_HDR
	${CMAKE_CURRENT_LIST_DIR}/otpch.h
	${CMAKE_CURRENT_LIST_DIR}/account.h
	${CMAKE_CURRENT_LIST_DIR}/account_coins.h
	${CMAKE_CURRENT_LIST_DIR}/actions.h
	${CMAKE_CURRENT_LIST_DIR}/admin.h
	${CMAKE_CURRENT_LIST_DIR}/astraclient.h
	${CMAKE_CURRENT_LIST_DIR}/ban.h
	${CMAKE_CURRENT_LIST_DIR}/baseevents.h
	${CMAKE_CURRENT_LIST_DIR}/bestiary_charm.h
	${CMAKE_CURRENT_LIST_DIR}/bed.h
	${CMAKE_CURRENT_LIST_DIR}/chat.h
	${CMAKE_CURRENT_LIST_DIR}/character_bazaar.h
	${CMAKE_CURRENT_LIST_DIR}/combat.h
	${CMAKE_CURRENT_LIST_DIR}/condition.h
	${CMAKE_CURRENT_LIST_DIR}/configmanager.h
	${CMAKE_CURRENT_LIST_DIR}/connection.h
	${CMAKE_CURRENT_LIST_DIR}/connection_rate_limiter.h
	${CMAKE_CURRENT_LIST_DIR}/const.h
	${CMAKE_CURRENT_LIST_DIR}/container.h
	${CMAKE_CURRENT_LIST_DIR}/creatureevent.h
	${CMAKE_CURRENT_LIST_DIR}/creature.h
	${CMAKE_CURRENT_LIST_DIR}/cylinder.h
	${CMAKE_CURRENT_LIST_DIR}/database.h
	${CMAKE_CURRENT_LIST_DIR}/databasemanager.h
	${CMAKE_CURRENT_LIST_DIR}/databasetasks.h
	${CMAKE_CURRENT_LIST_DIR}/decay.h
	${CMAKE_CURRENT_LIST_DIR}/definitions.h
	${CMAKE_CURRENT_LIST_DIR}/depotchest.h
	${CMAKE_CURRENT_LIST_DIR}/depotlocker.h
	${CMAKE_CURRENT_LIST_DIR}/enums.h
	${CMAKE_CURRENT_LIST_DIR}/events.h
	${CMAKE_CURRENT_LIST_DIR}/fileloader.h
	${CMAKE_CURRENT_LIST_DIR}/bloodclient.h
	${CMAKE_CURRENT_LIST_DIR}/fonticakclient.h
	${CMAKE_CURRENT_LIST_DIR}/game.h
	${CMAKE_CURRENT_LIST_DIR}/globalevent.h
	${CMAKE_CURRENT_LIST_DIR}/groups.h
	${CMAKE_CURRENT_LIST_DIR}/guild.h
	${CMAKE_CURRENT_LIST_DIR}/house.h
	${CMAKE_CURRENT_LIST_DIR}/housetile.h
	${CMAKE_CURRENT_LIST_DIR}/inbox.h
	${CMAKE_CURRENT_LIST_DIR}/iologindata.h
	${CMAKE_CURRENT_LIST_DIR}/imbuement.h
	${CMAKE_CURRENT_LIST_DIR}/kv/kv.h
	${CMAKE_CURRENT_LIST_DIR}/kv/value_wrapper.h
	${CMAKE_CURRENT_LIST_DIR}/instance_utils.h
	${CMAKE_CURRENT_LIST_DIR}/iomap.h
	${CMAKE_CURRENT_LIST_DIR}/iomapserialize.h
	${CMAKE_CURRENT_LIST_DIR}/item.h
	${CMAKE_CURRENT_LIST_DIR}/itemid.h
	${CMAKE_CURRENT_LIST_DIR}/itemloader.h
	${CMAKE_CURRENT_LIST_DIR}/items.h
	${CMAKE_CURRENT_LIST_DIR}/lockfree.h
	${CMAKE_CURRENT_LIST_DIR}/logger.h
	${CMAKE_CURRENT_LIST_DIR}/loyalty.h
	${CMAKE_CURRENT_LIST_DIR}/lootcollection.h
	${CMAKE_CURRENT_LIST_DIR}/observer_ptr.h
	${CMAKE_CURRENT_LIST_DIR}/luascript.h
	${CMAKE_CURRENT_LIST_DIR}/familiar.h
	${CMAKE_CURRENT_LIST_DIR}/luavariant.h
	${CMAKE_CURRENT_LIST_DIR}/mailbox.h
	${CMAKE_CURRENT_LIST_DIR}/map.h
	${CMAKE_CURRENT_LIST_DIR}/mapcache.h
	${CMAKE_CURRENT_LIST_DIR}/market.h
	${CMAKE_CURRENT_LIST_DIR}/stash.h
	${CMAKE_CURRENT_LIST_DIR}/matrixarea.h
	${CMAKE_CURRENT_LIST_DIR}/monster.h
	${CMAKE_CURRENT_LIST_DIR}/monsters.h
	${CMAKE_CURRENT_LIST_DIR}/mounts.h
	${CMAKE_CURRENT_LIST_DIR}/movement.h
	${CMAKE_CURRENT_LIST_DIR}/networkmessage.h
	${CMAKE_CURRENT_LIST_DIR}/npc.h
	${CMAKE_CURRENT_LIST_DIR}/otserv.h
	${CMAKE_CURRENT_LIST_DIR}/outfit.h
	${CMAKE_CURRENT_LIST_DIR}/outputmessage.h
	${CMAKE_CURRENT_LIST_DIR}/smallnetworkmessage.h
	${CMAKE_CURRENT_LIST_DIR}/packet_backlog.h
	${CMAKE_CURRENT_LIST_DIR}/party.h
	${CMAKE_CURRENT_LIST_DIR}/performance_metrics.h
	${CMAKE_CURRENT_LIST_DIR}/player.h
	${CMAKE_CURRENT_LIST_DIR}/position.h
	${CMAKE_CURRENT_LIST_DIR}/protocolgame.h
	${CMAKE_CURRENT_LIST_DIR}/protocol.h
	${CMAKE_CURRENT_LIST_DIR}/protocoladmin.h
	${CMAKE_CURRENT_LIST_DIR}/protocollogin.h
	${CMAKE_CURRENT_LIST_DIR}/protocolspectator.h
	${CMAKE_CURRENT_LIST_DIR}/protocolstatus.h
	${CMAKE_CURRENT_LIST_DIR}/pugicast.h
	${CMAKE_CURRENT_LIST_DIR}/reactor.h
	${CMAKE_CURRENT_LIST_DIR}/raids.h
	${CMAKE_CURRENT_LIST_DIR}/rewardchest.h
	${CMAKE_CURRENT_LIST_DIR}/rsa.h
	${CMAKE_CURRENT_LIST_DIR}/save_manager.h
	${CMAKE_CURRENT_LIST_DIR}/scheduler.h
	${CMAKE_CURRENT_LIST_DIR}/script.h
	${CMAKE_CURRENT_LIST_DIR}/scriptmanager.h
	${CMAKE_CURRENT_LIST_DIR}/server.h
	${CMAKE_CURRENT_LIST_DIR}/signals.h
	${CMAKE_CURRENT_LIST_DIR}/stress_test.h
	${CMAKE_CURRENT_LIST_DIR}/spawn.h
	${CMAKE_CURRENT_LIST_DIR}/spectators.h
	${CMAKE_CURRENT_LIST_DIR}/spells.h
	${CMAKE_CURRENT_LIST_DIR}/storeinbox.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_catalog.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_daily_offers.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_name_validator.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_protocol.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_repository.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_service.h
	${CMAKE_CURRENT_LIST_DIR}/store/store_types.h
	${CMAKE_CURRENT_LIST_DIR}/spy.h
	${CMAKE_CURRENT_LIST_DIR}/stats.h
	${CMAKE_CURRENT_LIST_DIR}/startup_progress.h
	${CMAKE_CURRENT_LIST_DIR}/talkaction.h
	${CMAKE_CURRENT_LIST_DIR}/tasks.h
	${CMAKE_CURRENT_LIST_DIR}/teleport.h
	${CMAKE_CURRENT_LIST_DIR}/thing.h
	${CMAKE_CURRENT_LIST_DIR}/thread_holder_base.h
	${CMAKE_CURRENT_LIST_DIR}/thread_pool.h
	${CMAKE_CURRENT_LIST_DIR}/tile.h
	${CMAKE_CURRENT_LIST_DIR}/tools.h
	${CMAKE_CURRENT_LIST_DIR}/town.h
	${CMAKE_CURRENT_LIST_DIR}/trashholder.h
	${CMAKE_CURRENT_LIST_DIR}/unjustifiedkills.h
	${CMAKE_CURRENT_LIST_DIR}/vocation.h
	${CMAKE_CURRENT_LIST_DIR}/weapon_proficiency.h
	${CMAKE_CURRENT_LIST_DIR}/weapons.h
	${CMAKE_CURRENT_LIST_DIR}/wildcardtree.h
	${CMAKE_CURRENT_LIST_DIR}/world.h
	${CMAKE_CURRENT_LIST_DIR}/voice_chat.h
	${CMAKE_CURRENT_LIST_DIR}/voice_rooms.h
	${CMAKE_CURRENT_LIST_DIR}/xtea.h
	${CMAKE_CURRENT_LIST_DIR}/zoneweather.h
	${CMAKE_CURRENT_LIST_DIR}/zones.h
)

set(tfs_MAIN ${CMAKE_CURRENT_LIST_DIR}/main.cpp PARENT_SCOPE)

function(add_tfs_library target)
	add_library(${target} STATIC ${tfs_SRC})
	target_include_directories(${target} PRIVATE ${LUA_INCLUDE_DIR})
	target_link_libraries(${target} PUBLIC
		asio::asio
		fmt::fmt
		mio::mio
		spdlog::spdlog
		pugixml::pugixml
		absl::flat_hash_map
		simdutf::simdutf
		${CMAKE_THREAD_LIBS_INIT}
		${Crypto++_LIBRARIES}
		${LUA_LIBRARIES}
		${MYSQL_CLIENT_LIBS}
		)
	target_compile_definitions(${target} PUBLIC ASIO_STANDALONE)
	set_target_properties(${target} PROPERTIES UNITY_BUILD ${ENABLE_UNITY_BUILD})
	if (ENABLE_UNITY_BUILD AND UNITY_BUILD_BATCH_SIZE MATCHES "^[1-9][0-9]*$")
		set_target_properties(${target} PROPERTIES UNITY_BUILD_BATCH_SIZE ${UNITY_BUILD_BATCH_SIZE})
	endif()
	if (ENABLE_PCH AND NOT ENABLE_UNITY_BUILD)
		target_precompile_headers(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src/otpch.h")
	endif()
endfunction()

if (NOT ENABLE_UNITY_BUILD AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	# GCC 12/13 -O3 emits a known false-positive -Wfree-nonheap-object inside
	# libstdc++ std::variant<std::string, ...> destruction in ValueWrapper::deserialize
	# when compiled as a standalone translation unit (GCC PR 104336 / 105562).
	set_source_files_properties(${CMAKE_CURRENT_LIST_DIR}/kv/value_wrapper.cpp PROPERTIES
		COMPILE_OPTIONS "-Wno-error=free-nonheap-object"
	)
endif()

add_tfs_library(tfslib)

add_custom_target(format COMMAND /usr/bin/clang-format -style=file -i ${tfs_HDR} ${tfs_SRC} ${tfs_MAIN})

set(tfs_NON_LTO_NEEDED OFF)
if (TFS_IPO_ACTIVE AND (CMAKE_CONFIGURATION_TYPES OR CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo)$"))
	if ((BUILD_TESTING AND NOT ENABLE_TEST_LTO) OR (BUILD_BENCHMARKING AND NOT ENABLE_BENCHMARK_LTO))
		set(tfs_NON_LTO_NEEDED ON)
	endif()
endif()

if (tfs_NON_LTO_NEEDED)
	# Avoid repeating whole-program optimization for every test/benchmark executable.
	# The production library and tfs retain their original IPO settings.
	add_tfs_library(tfs_testlib)
	set_target_properties(tfs_testlib PROPERTIES
		INTERPROCEDURAL_OPTIMIZATION FALSE
		INTERPROCEDURAL_OPTIMIZATION_RELEASE FALSE
		INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO FALSE)
endif()

if (BUILD_TESTING)
	set(tfs_TEST_LIBRARY tfslib)
	if (NOT ENABLE_TEST_LTO AND TARGET tfs_testlib)
		set(tfs_TEST_LIBRARY tfs_testlib)
	endif()
	add_subdirectory(tests)
endif()

if (BUILD_BENCHMARKING)
	set(tfs_BENCH_LIBRARY tfslib)
	if (NOT ENABLE_BENCHMARK_LTO AND TARGET tfs_testlib)
		set(tfs_BENCH_LIBRARY tfs_testlib)
	endif()
	add_subdirectory(benchs)
endif()

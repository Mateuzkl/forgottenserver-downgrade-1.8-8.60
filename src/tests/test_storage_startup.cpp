#include "../otpch.h"

#include "../luascript.h"
#include "../scriptmanager.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>

extern LuaEnvironment g_luaEnvironment;

TEST_CASE(core_library_error_stops_script_initialization)
{
	const auto previous = std::filesystem::current_path();
	const auto directory = std::filesystem::temp_directory_path() /
	    ("tfs-storage-startup-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	CHECK(std::filesystem::create_directory(directory));
	struct Cleanup
	{
		std::filesystem::path previous, directory;
		~Cleanup()
		{
			std::filesystem::current_path(previous);
			std::error_code ignored;
			std::filesystem::remove_all(directory, ignored);
		}
	} cleanup{previous, directory};

	std::filesystem::create_directories(directory / "data/lib");
	{
		std::ofstream coreLibrary(directory / "data/lib/lib.lua");
		CHECK(coreLibrary);
		coreLibrary << "error('Duplicate storage IDs in core storage declarations')\n";
		CHECK(coreLibrary);
	}
	std::filesystem::current_path(directory);

	CHECK(ScriptingManager::getInstance().loadPreItems());
	CHECK(!ScriptingManager::getInstance().loadScriptSystems());
	CHECK(g_luaEnvironment.getLastLuaError().find("Duplicate storage IDs in core storage declarations") != std::string_view::npos);
	CHECK(!g_scripts);
	CHECK(!g_actions);
	CHECK(g_globalEvents == nullptr);
}

TFS_TEST_MAIN()

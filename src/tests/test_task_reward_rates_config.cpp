#include "../otpch.h"

#include "../configmanager.h"
#include "test_support.h"

#include <filesystem>
#include <fstream>

namespace {

constexpr std::array rates{
    ConfigManager::RATE_HUNTING_TASK_POINTS,
    ConfigManager::RATE_BOUNTY_TASK_EXPERIENCE,
    ConfigManager::RATE_BOUNTY_TASK_POINTS,
    ConfigManager::RATE_WEEKLY_KILL_TASK_EXPERIENCE,
    ConfigManager::RATE_WEEKLY_DELIVERY_TASK_EXPERIENCE,
    ConfigManager::RATE_WEEKLY_TASK_POINTS,
    ConfigManager::RATE_WEEKLY_TASK_SOULSEALS,
};

bool loadConfig(const std::string& text)
{
	const auto path = std::filesystem::temp_directory_path() / "tfs_task_reward_rates.lua";
	std::ofstream(path) << text;
	ConfigManager::setString(ConfigManager::CONFIG_FILE, path.string());
	const bool ok = ConfigManager::load();
	std::filesystem::remove(path);
	return ok;
}

} // namespace

TEST_CASE(a_config_without_the_rates_keeps_the_normal_rewards)
{
	CHECK(loadConfig("rateExp = 5\n"));
	for (const auto rate : rates) {
		CHECK(ConfigManager::getFloat(rate) == 1.0f);
	}
}

TEST_CASE(each_rate_is_read_alone_and_an_invalid_one_becomes_normal)
{
	CHECK(loadConfig("rateHuntingTaskPoints = 1.5\n"
	                 "rateBountyTaskExperience = 5\n"
	                 "rateBountyTaskPoints = 0\n"
	                 "rateWeeklyKillTaskExperience = -1\n"
	                 "rateWeeklyDeliveryTaskExperience = 0/0\n"
	                 "rateWeeklyTaskPoints = 1/0\n"
	                 "rateWeeklyTaskSoulseals = {}\n"));
	constexpr std::array expected{1.5f, 5.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f};
	for (size_t i = 0; i < rates.size(); ++i) {
		CHECK(ConfigManager::getFloat(rates[i]) == expected[i]);
	}
}

TFS_TEST_MAIN()

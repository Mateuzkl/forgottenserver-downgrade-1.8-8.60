// Copyright 2026 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License in the LICENSE file.
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <pugixml.hpp>
#include <simdutf.h>

namespace EventSchedule {

// Local civil seconds are also the wire format used by the login calendar.
using Time = std::chrono::sys_seconds;

inline std::optional<std::tm> localTime(std::time_t timestamp)
{
	std::tm result{};
#ifdef _WIN32
	if (localtime_s(&result, &timestamp) != 0) {
#else
	if (!localtime_r(&timestamp, &result)) {
#endif
		return std::nullopt;
	}
	return result;
}

// NetworkMessage::addString expects UTF-8 and encodes it as Latin-1. Check
// representability before publishing, keeping the original UTF-8 for sending.
inline bool fitsLoginText(std::string_view text)
{
	if (text.empty()) {
		return true;
	}
	std::array<char, 320> buffer;
	return text.size() <= buffer.size() &&
	       simdutf::convert_utf8_to_latin1(text.data(), text.size(), buffer.data()) != 0;
}

inline Time civilTime(const std::tm& local)
{
	using namespace std::chrono;
	const auto date = year{local.tm_year + 1900} / (local.tm_mon + 1) / local.tm_mday;
	return sys_days{date} + hours{local.tm_hour} + minutes{local.tm_min} + seconds{local.tm_sec};
}

inline int digits(std::string_view value)
{
	int number = 0;
	for (char c : value) {
		if (c < '0' || c > '9') {
			return -1;
		}
		number = number * 10 + c - '0';
	}
	return number;
}

inline std::optional<Time> parseDate(std::string_view date, std::string_view clock)
{
	using namespace std::chrono;
	if (date.size() != 10 || date[4] != '-' || date[7] != '-' || clock.size() != 5 || clock[2] != ':') {
		return {};
	}
	const auto y = digits(date.substr(0, 4));
	const auto day = year{y} / digits(date.substr(5, 2)) / digits(date.substr(8, 2));
	const auto h = digits(clock.substr(0, 2)), m = digits(clock.substr(3, 2));
	if (y < 1971 || y > 2099 || !day.ok() || h < 0 || h > 23 || m < 0 || m > 59) {
		return {};
	}
	return sys_days{day} + hours{h} + minutes{m};
}

struct Rates {
	int xp = 1, loot = 1, skill = 1;
	int respawn = 1, bestiary = 1, bosstiary = 1, proficiency = 1, taskPoints = 1;
	bool operator==(const Rates&) const = default;
};

struct Benefit {
	std::string_view type, name;
	int Rates::*field;
	int defaultMultiplier = 2;
};

inline constexpr Benefit benefits[] = {
    {"double_xp", "Double XP", &Rates::xp},
    {"double_loot", "Double Loot", &Rates::loot},
    {"double_skill", "Double Skill", &Rates::skill},
    {"rapid_respawn", "Rapid Respawn", &Rates::respawn, 3},
    {"double_bestiary", "Double Bestiary", &Rates::bestiary},
    {"double_bosstiary", "Double Bosstiary", &Rates::bosstiary},
    {"double_weapon_proficiency", "Double Weapon Proficiency", &Rates::proficiency},
    {"double_task_points", "Double Task Points", &Rates::taskPoints},
};

inline bool addBenefit(Rates& rates, const pugi::xml_node& node, bool parent)
{
	const std::string_view type = node.attribute("type").value();
	const std::string_view name = node.attribute("name").value();
	const auto multiplier = node.attribute("multiplier");
	for (const auto& benefit : benefits) {
		if (type != benefit.type && !(parent && type.empty() && name == benefit.name)) {
			continue;
		}
		const std::string_view text = multiplier.value();
		if (text.size() > 2) return false;
		const int value = multiplier ? digits(text) : benefit.defaultMultiplier;
		if (value < 1 || value > 10) return false;
		auto& current = rates.*benefit.field;
		current = std::max(current, value);
		return true;
	}
	return parent && !multiplier && (type.empty() || type == "announcement");
}

struct Entry {
	std::string start, end, name, description, color;
	Rates bonuses;
	unsigned priority;
	Time begin, finish;
};

struct Schedule {
	bool showBoosted = true;
	std::vector<Entry> entries;

	Rates ratesAt(Time now) const
	{
		Rates rates;
		for (const auto& entry : entries) {
			if (now < entry.begin || now >= entry.finish) {
				continue;
			}
			for (const auto& benefit : benefits) {
				auto& value = rates.*benefit.field;
				value = std::max(value, entry.bonuses.*benefit.field);
			}
		}
		return rates;
	}

	bool load(const pugi::xml_node& root)
	{
		if (!root) return false;
		const auto save = root.attribute("saveTime").as_string("10:00");
		std::vector<Entry> next;
		for (auto row : root.children("event")) {
			Entry e;
			e.start = row.attribute("start").value();
			e.end = row.attribute("end").value();
			e.name = row.attribute("name").value();
			e.description = row.attribute("description").value();
			e.color = row.attribute("color").as_string("green");
			e.priority = row.attribute("priority").as_uint(100);
			if (!addBenefit(e.bonuses, row, true)) return false;
			for (auto bonus : row.children("bonus")) {
				if (!addBenefit(e.bonuses, bonus, false)) return false;
			}
			const auto begin = parseDate(e.start, row.attribute("startTime").as_string(save));
			const auto end = parseDate(e.end, row.attribute("endTime").as_string(save));
			if (!begin || !end || *end < *begin || e.name.empty() || e.name.size() > 80 ||
			    e.color.size() > 12 || next.size() >= 96 || !fitsLoginText(e.name) ||
			    !fitsLoginText(e.description) || !fitsLoginText(e.color)) {
				return false;
			}
			e.begin = *begin;
			e.finish = *end == *begin ? *end + std::chrono::days{1} : *end;
			next.push_back(std::move(e));
		}
		showBoosted = root.attribute("showBoosted").as_bool(true);
		entries = std::move(next);
		return true;
	}
};

// Owned by the game dispatcher, like the login and reward callbacks.
inline Schedule calendar;
inline Rates active;

} // namespace EventSchedule

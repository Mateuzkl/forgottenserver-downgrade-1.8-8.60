#include "../event_schedule.h"
#include "test_support.h"

using namespace EventSchedule;

TEST_CASE(server_save_boundaries_and_overlapping_rates)
{
	pugi::xml_document doc;
	CHECK(doc.load_string(R"(<schedule>
	    <event name="Double XP" start="2026-12-31" end="2027-01-02"/>
	    <event name="Holiday" type="double_xp" start="2027-01-01" end="2027-01-02"/>
	    <event name="Double Loot" start="2027-01-01" end="2027-01-03"/>
	    <event name="Double Skill" start="2027-01-01" end="2027-01-01"/>
	    <event name="Double Skill" type="announcement" start="2026-12-31" end="2027-01-04"/>
	</schedule>)"));
	Schedule schedule;
	CHECK(schedule.load(doc.child("schedule")));
	const auto start = toInstant(parseDate("2026-12-31", "10:00").value()).value();
	using namespace std::chrono_literals;
	CHECK(schedule.ratesAt(start - 1s) == Rates{});
	CHECK((schedule.ratesAt(start) == Rates{2, 1, 1}));
	CHECK((schedule.ratesAt(start + 24h) == Rates{2, 2, 2}));
	CHECK((schedule.ratesAt(start + 48h) == Rates{1, 2, 1}));
	CHECK(schedule.ratesAt(start + 72h) == Rates{});
}

TEST_CASE(short_events_and_reloading)
{
	Schedule schedule;
	pugi::xml_document doc;
	CHECK(doc.load_string(R"(<schedule saveTime="11:15">
	    <event name="Training" type="double_skill" start="2028-02-29" end="2028-02-29" endTime="11:20"/>
	</schedule>)"));
	CHECK(schedule.load(doc.child("schedule")));
	const auto now = toInstant(parseDate("2028-02-29", "11:15").value()).value();
	CHECK((schedule.ratesAt(now) == Rates{1, 1, 2}));
	CHECK(schedule.ratesAt(now + std::chrono::minutes{5}) == Rates{});
	CHECK(!parseDate("2027-02-29", "10:00"));
	CHECK(!parseDate("2028-02-29", "24:00"));
	CHECK(doc.load_string(R"(<schedule><event name="Double XP" start="2027-02-29" end="2027-03-02"/></schedule>)"));
	CHECK(!schedule.load(doc.child("schedule")));
	CHECK(schedule.ratesAt(now).skill == 2);
	CHECK(doc.load_string("<schedule/>"));
	CHECK(schedule.load(doc.child("schedule")));
	CHECK(schedule.ratesAt(now) == Rates{});
}

TEST_CASE(login_text_must_be_representable_without_losing_the_previous_schedule)
{
	Schedule schedule;
	pugi::xml_document doc;
	CHECK(doc.load_string(R"(<schedule showBoosted="false">
	    <event name="Caza de oto&#xF1;o" start="2026-12-01" end="2026-12-05" description="D&#xED;a"/>
	</schedule>)"));
	CHECK(schedule.load(doc.child("schedule")));
	CHECK(schedule.entries.at(0).name == "Caza de oto\xC3\xB1o");
	CHECK(schedule.entries.at(0).description == "D\xC3\xAD" "a");
	CHECK(fitsLoginText(""));
	CHECK(fitsLoginText(std::string(320, 'x')));
	CHECK(!fitsLoginText(std::string(321, 'x')));
	CHECK(!fitsLoginText("\xC3"));
	for (auto field : {"name", "description", "color"}) {
		CHECK(doc.load_string(R"(<schedule><event name="Raid" description="" color="green"
		    start="2026-12-01" end="2026-12-05"/></schedule>)"));
		doc.child("schedule").child("event").attribute(field).set_value("Raid \xE2\x82\xAC");
		CHECK(!schedule.load(doc.child("schedule")));
		CHECK(!schedule.showBoosted);
		CHECK(schedule.entries.at(0).name == "Caza de oto\xC3\xB1o");
	}
}

TEST_CASE(local_time_has_independent_storage)
{
	const auto first = EventSchedule::localTime(1700000000);
	CHECK(first.has_value());
	const auto before = civilTime(*first);
	const auto second = EventSchedule::localTime(1700000060);
	CHECK(second.has_value());
	CHECK(civilTime(*second) == before + std::chrono::seconds{60});
	CHECK(civilTime(*first) == before);
}

TEST_CASE(combined_bonuses_have_independent_boundaries_and_do_not_stack)
{
	Schedule calendar;
	pugi::xml_document doc;
	CHECK(doc.load_string(R"(<schedule>
	    <event name="Festival" start="2026-12-31" end="2027-01-02">
	        <bonus type="double_xp" multiplier="3"/>
	        <bonus type="double_loot" multiplier="4"/>
	        <bonus type="double_skill" multiplier="5"/>
	        <bonus type="rapid_respawn"/>
	        <bonus type="double_bestiary" multiplier="6"/>
	        <bonus type="double_bosstiary" multiplier="7"/>
	        <bonus type="double_weapon_proficiency" multiplier="8"/>
	        <bonus type="double_task_points" multiplier="9"/>
	    </event>
	    <event name="Rapid Respawn" start="2027-01-01" end="2027-01-03" multiplier="10"/>
	    <event name="Double XP" start="2027-01-01" end="2027-01-03"/>
	</schedule>)"));
	CHECK(calendar.load(doc.child("schedule")));
	CHECK(calendar.entries.size() == 3);
	const auto start = toInstant(parseDate("2026-12-31", "10:00").value()).value();
	using namespace std::chrono_literals;
	CHECK((calendar.ratesAt(start) == Rates{3, 4, 5, 3, 6, 7, 8, 9}));
	CHECK((calendar.ratesAt(start + 24h) == Rates{3, 4, 5, 10, 6, 7, 8, 9}));
	CHECK((calendar.ratesAt(start + 48h) == Rates{2, 1, 1, 10}));
	CHECK(calendar.ratesAt(start + 72h) == Rates{});
	auto bonus = doc.child("schedule").child("event").child("bonus");
	for (auto bad : {"", "-1", "0", "1.5", "11", "abc", "9999999999"}) {
		bonus.attribute("multiplier").set_value(bad);
		CHECK(!calendar.load(doc.child("schedule")));
		CHECK(calendar.ratesAt(start).xp == 3);
	}
	bonus.attribute("multiplier").set_value("2");
	bonus.attribute("type").set_value("unknown");
	CHECK(!calendar.load(doc.child("schedule")));
}

TEST_CASE(guaranteed_loot_keeps_its_base_roll)
{
	Rates rates;
	rates.loot = 4;
	CHECK(rates.lootRolls(true) == 1);
	CHECK(rates.lootRolls(false) == 4);
}

TEST_CASE(repeated_local_hour_does_not_reactivate_events)
{
	using namespace std::chrono_literals;
	// Simulate the US Eastern transitions independently of the host time zone.
	const auto eastern = [](Time instant) -> std::optional<Time> {
		const auto spring = parseDate("2026-03-08", "07:00").value();
		const auto fall = parseDate("2026-11-01", "06:00").value();
		return instant - (instant >= spring && instant < fall ? 4h : 5h);
	};
	Schedule calendar;
	pugi::xml_document doc;
	CHECK(doc.load_string(R"(<schedule>
	    <event name="Double XP" start="2026-11-01" end="2026-11-01" startTime="01:15" endTime="01:30"/>
	    <event name="Double Skill" start="2026-11-01" end="2026-11-01" startTime="01:20" endTime="02:15"/>
	</schedule>)"));
	const auto first = parseDate("2026-11-01", "05:15").value(); // UTC
	CHECK(calendar.load(doc.child("schedule"), eastern));
	CHECK(calendar.ratesAt(first - 1s).xp == 1);
	CHECK(calendar.ratesAt(first).xp == 2);
	CHECK(calendar.ratesAt(first + 15min).xp == 1);
	CHECK(calendar.load(doc.child("schedule"), eastern));
	CHECK(calendar.ratesAt(first + 1h).xp == 1);
	CHECK(calendar.ratesAt(first + 1h).skill == 2);
	CHECK(calendar.ratesAt(first + 2h).skill == 1);
	CHECK(toInstant(parseDate("2026-03-08", "02:30").value(), eastern) == parseDate("2026-03-08", "07:00"));

	// Both distinct boundaries collapse to 03:00. Keep the previous snapshot.
	CHECK(doc.load_string(R"(<schedule showBoosted="false">
	    <event name="Double Loot" start="2026-03-08" end="2026-03-08" startTime="02:10" endTime="02:40"/>
	</schedule>)"));
	CHECK(!calendar.load(doc.child("schedule"), eastern));
	CHECK(calendar.showBoosted);
	CHECK(calendar.entries.size() == 2);
	CHECK(calendar.ratesAt(first).xp == 2);

	// An event extending past the gap still has a usable interval.
	doc.child("schedule").child("event").attribute("endTime").set_value("03:10");
	CHECK(calendar.load(doc.child("schedule"), eastern));
	const auto spring = parseDate("2026-03-08", "07:00").value();
	CHECK(calendar.ratesAt(spring).loot == 2);
	CHECK(calendar.ratesAt(spring + 10min).loot == 1);
}

TFS_TEST_MAIN()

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
	const auto start = parseDate("2026-12-31", "10:00").value();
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
	const auto now = parseDate("2028-02-29", "11:15").value();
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

TFS_TEST_MAIN()

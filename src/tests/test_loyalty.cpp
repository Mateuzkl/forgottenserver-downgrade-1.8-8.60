// Tiers, bonus formula, player levels and packets of the account loyalty. No database.

#include "../otpch.h"

#include "../configmanager.h"
#include "../events.h"
#include "../game.h"
#include "../logger.h"
#include "../loyalty.h"
#include "../player.h"
#include "../scriptmanager.h"
#include "../vocation.h"
#include "protocolgame_audit_support.h"
#include "protocolgame_owned_fixture.h"
#include "test_support.h"

#include <filesystem>
#include <random>

extern Vocations g_vocations;
extern LuaEnvironment g_luaEnvironment;

namespace {

constexpr uint16_t KNIGHT = 4;
constexpr uint16_t SORCERER = 1;

const std::vector<Loyalty::Title> TITLES{{50, "Scout"},     {100, "Sentinel"}, {200, "Steward"}, {400, "Warden"},
                                         {1000, "Squire"},  {2000, "Warrior"}, {3000, "Keeper"}, {4000, "Guardian"},
                                         {5000, "Sage"},    {6000, "Savant"},  {7000, "Enlightened"}};

std::vector<Loyalty::Bonus> bonuses()
{
	std::vector<Loyalty::Bonus> result;
	for (uint8_t i = 1; i <= 10; ++i) {
		result.push_back({i * 360u, static_cast<uint8_t>(i * 5)});
	}
	return result;
}

void configure(bool enabled, bool skillBonus = true, int64_t maxPercent = 50)
{
	ConfigManager::setBoolean(ConfigManager::LOYALTY_SYSTEM_ENABLED, enabled);
	ConfigManager::setBoolean(ConfigManager::LOYALTY_SKILL_BONUS_ENABLED, skillBonus);
	ConfigManager::setInteger(ConfigManager::LOYALTY_MAX_BONUS_PERCENT, maxPercent);
	CHECK(Loyalty::setTiers(TITLES, bonuses()).empty());
}

struct Fixture
{
	Fixture()
	{
		CHECK(g_luaEnvironment.initState());
		events = std::make_unique<Events>();
		g_events = events.get();
		creatureEvents = std::make_unique<CreatureEvents>();
		g_creatureEvents = creatureEvents.get();
		std::filesystem::current_path(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path());
		CHECK(initLogger());
		if (g_vocations.getVocations().empty()) {
			CHECK(g_vocations.loadFromXml());
		}
		ConfigManager::setString(ConfigManager::SERVER_NAME, "Forgotten");
		configure(true);
	}
	~Fixture()
	{
		g_events = oldEvents;
		g_creatureEvents = oldCreatureEvents;
		events.reset();
		creatureEvents.reset();
		g_luaEnvironment.closeState();
	}

	Events* oldEvents = g_events;
	CreatureEvents* oldCreatureEvents = g_creatureEvents;
	std::unique_ptr<Events> events;
	std::unique_ptr<CreatureEvents> creatureEvents;
};

std::shared_ptr<Player> makePlayer(uint16_t vocation)
{
	auto player = std::make_shared<Player>(nullptr);
	player->setGroup(std::make_shared<Group>());
	CHECK(player->setVocation(vocation));
	return player;
}

// The rule of the specification, written the slow way.
uint32_t reference(const Vocation& vocation, skills_t skill, uint32_t level, uint64_t progress, uint32_t percent)
{
	const auto cost = [&](uint32_t next) {
		return skill == SKILL_MAGLEVEL ? vocation.getReqMana(next) : vocation.getReqSkillTries(skill, next);
	};
	uint64_t total = progress;
	for (uint32_t i = skill == SKILL_MAGLEVEL ? 1 : MINIMUM_SKILL_LEVEL + 1; i <= level; ++i) {
		total += cost(i);
	}
	uint64_t available = progress + total * percent / 100;
	uint32_t reached = level;
	while (cost(reached + 1) > cost(reached) && available >= cost(reached + 1)) {
		available -= cost(++reached);
	}
	return reached - level;
}

} // namespace

TEST_CASE(loyalty_tiers)
{
	Fixture fixture;
	const std::vector<std::tuple<uint32_t, std::string, uint8_t>> expected{
	    {0, "", 0},          {49, "", 0},          {50, "Scout", 0},        {99, "Scout", 0},       {100, "Sentinel", 0},
	    {359, "Steward", 0}, {360, "Steward", 5},  {719, "Warden", 5},      {720, "Warden", 10},    {1800, "Squire", 25},
	    {3599, "Keeper", 45}, {3600, "Keeper", 50}, {7000, "Enlightened", 50}, {4294967295, "Enlightened", 50}};
	for (const auto& [points, title, percent] : expected) {
		CHECK(Loyalty::getTitle(points) == title);
		CHECK(Loyalty::getBonusPercent(points) == percent);
	}
	// Every limit of both tables, one point below and on it.
	for (size_t i = 0; i < TITLES.size(); ++i) {
		CHECK(Loyalty::getTitle(TITLES[i].points - 1) == (i == 0 ? "" : TITLES[i - 1].name));
		CHECK(Loyalty::getTitle(TITLES[i].points) == TITLES[i].name);
		CHECK(Loyalty::getStatus(TITLES[i].points - 1).nextTitle.name == TITLES[i].name);
	}
	for (const auto& bonus : bonuses()) {
		CHECK(Loyalty::getBonusPercent(bonus.points - 1) == bonus.percent - 5);
		CHECK(Loyalty::getBonusPercent(bonus.points) == bonus.percent);
	}

	CHECK(Loyalty::getTitleOfRealm(0).empty());
	CHECK(Loyalty::getTitleOfRealm(50) == "a Scout of Forgotten");
	CHECK(Loyalty::getTitleOfRealm(7000) == "an Enlightened of Forgotten");

	const auto first = Loyalty::getStatus(0);
	CHECK(first.nextTitle.points == 50 && first.nextBonus.points == 360 && first.nextBonus.percent == 5);
	const auto last = Loyalty::getStatus(7000);
	CHECK(last.nextTitle.points == 0 && last.nextBonus.points == 0);

	configure(true, true, 12);
	CHECK(Loyalty::getBonusPercent(720) == 10 && Loyalty::getBonusPercent(7000) == 12);
	CHECK(Loyalty::getStatus(720).nextBonus.percent == 12 && Loyalty::getStatus(1080).nextBonus.points == 0);
	configure(true, false);
	CHECK(Loyalty::getBonusPercent(7000) == 0 && Loyalty::getTitle(7000) == "Enlightened");
	CHECK(Loyalty::getStatus(0).nextBonus.points == 0);
	configure(false);
	CHECK(Loyalty::getBonusPercent(7000) == 0 && Loyalty::getTitle(7000).empty());
	CHECK(Loyalty::getStatus(0).nextTitle.points == 0);

	// Bad tables are refused and the working ones stay.
	configure(true);
	CHECK(!Loyalty::setTiers({}, bonuses()).empty());
	CHECK(!Loyalty::setTiers({{100, "A"}, {50, "B"}}, bonuses()).empty());
	CHECK(!Loyalty::setTiers({{0, "A"}}, bonuses()).empty());
	CHECK(!Loyalty::setTiers({{1, ""}}, bonuses()).empty());
	CHECK(!Loyalty::setTiers({{1, "Bad\"name"}}, bonuses()).empty());
	CHECK(!Loyalty::setTiers(TITLES, {{360, 60}}).empty());
	CHECK(!Loyalty::setTiers(TITLES, {{360, 10}, {720, 5}}).empty());
	CHECK(Loyalty::getTitle(50) == "Scout");
}

TEST_CASE(loyalty_formula)
{
	Fixture fixture;
	// Levels 1 and 2 cost 100 and 200, the next ones 300 and 400; 5% of 575 is 28.
	Loyalty::Curve curve(0, [](uint32_t level) { return uint64_t{level} * 100; });
	Loyalty::Progress bars;
	CHECK(curve.getExtraLevels(2, 150, 5, &bars) == 0);
	CHECK(bars.trained == 5000 && bars.effective == 5733);
	CHECK(curve.getExtraLevels(2, 272, 5, &bars) == 1);
	CHECK(bars.trained == 9066 && bars.effective == 0);
	CHECK(curve.getExtraLevels(2, 275, 5, &bars) == 1);
	CHECK(bars.trained == 9166 && bars.effective == 75);
	CHECK(curve.getExtraLevels(4, 499, 50, &bars) == 2);
	CHECK(bars.trained == 9980 && bars.effective == 2114);
	CHECK(curve.getExtraLevels(2, 150, 0, &bars) == 0);
	CHECK(bars.trained == 0 && bars.effective == 0);
	CHECK(curve.getExtraLevels(2, 275, 5) == 1); // 303 of 300
	CHECK(curve.getExtraLevels(2, 270, 5) == 0); // 298 of 300
	CHECK(curve.getExtraLevels(2, 271, 5) == 0); // 299
	CHECK(curve.getExtraLevels(2, 272, 5) == 1); // exactly 300
	CHECK(curve.getExtraLevels(2, 275, 0) == 0);
	CHECK(curve.getExtraLevels(4, 499, 50) == 2); // 1499 -> 749, 1248: 500 and 600

	// No valid next cost: zero, not growing, saturated. All must end.
	Loyalty::Curve flat(0, [](uint32_t level) { return level == 0 ? uint64_t{0} : uint64_t{100}; });
	CHECK(flat.getExtraLevels(1, 99, 50) == 0);
	Loyalty::Curve zero(0, [](uint32_t) { return uint64_t{0}; });
	CHECK(zero.getExtraLevels(0, 1000, 50) == 0 && zero.getExtraLevels(500, 1000, 50) == 0);
	Loyalty::Curve huge(0, [](uint32_t level) { return level == 0 ? 0 : std::numeric_limits<uint64_t>::max() - 10 + level; });
	CHECK(huge.getExtraLevels(1, std::numeric_limits<uint64_t>::max(), 50) == 0);
	Loyalty::Curve cheap(0, [](uint32_t level) { return uint64_t{level}; });
	CHECK(cheap.getExtraLevels(65535, std::numeric_limits<uint64_t>::max() / 2, 50) == 0);
	CHECK(cheap.getExtraLevels(65530, std::numeric_limits<uint64_t>::max() / 2, 50) == 5);

	std::mt19937 random(20261227);
	for (const bool powerLaw : {false, true}) {
		ConfigManager::setBoolean(ConfigManager::POWERLAW, powerLaw);
		ConfigManager::setInteger(ConfigManager::POWER_LAW_SKILL_THRESHOLD, 60);
		ConfigManager::setInteger(ConfigManager::POWER_LAW_MAGIC_THRESHOLD, 30);
		Loyalty::onConfigReload(); // forgets the other curve
		for (const auto& [id, vocation] : g_vocations.getVocations()) {
			for (const skills_t skill : {SKILL_FIST, SKILL_SWORD, SKILL_DISTANCE, SKILL_SHIELD, SKILL_FISHING, SKILL_MAGLEVEL}) {
				for (int i = 0; i < 40; ++i) {
					const uint32_t level = skill == SKILL_MAGLEVEL ? random() % 25 : 10 + random() % 70;
					const uint64_t next = skill == SKILL_MAGLEVEL ? vocation->getReqMana(level + 1)
					                                              : vocation->getReqSkillTries(skill, level + 1);
					const uint64_t before = skill == SKILL_MAGLEVEL ? vocation->getReqMana(level)
					                                                : vocation->getReqSkillTries(skill, level);
					if (next <= before || next > 1'000'000'000'000) {
						continue; // the vocation cannot train this level
					}
					const uint64_t progress = random() % next;
					const uint8_t percent = random() % 11 * 5;
					CHECK(Loyalty::getExtraLevels(*vocation, skill, level, progress, percent) ==
					      reference(*vocation, skill, level, progress, percent));
				}
			}
		}
	}
	ConfigManager::setBoolean(ConfigManager::POWERLAW, false);
	Loyalty::onConfigReload();
}

TEST_CASE(loyalty_changes_the_level_used_and_never_the_trained_one)
{
	Fixture fixture;
	auto player = makePlayer(KNIGHT);
	const auto train = [&](uint16_t level) {
		while (player->getBaseSkill(SKILL_SWORD) < level) {
			player->addSkillAdvance(SKILL_SWORD, player->getVocation()->getReqSkillTries(
			                                         SKILL_SWORD, player->getBaseSkill(SKILL_SWORD) + 1));
		}
	};
	train(80);
	player->addManaSpent(5'000'000);
	const uint32_t magic = player->getBaseMagicLevel();
	CHECK(magic > 0 && player->getSkillLevel(SKILL_SWORD) == 80 && player->getMagicLevel() == magic);

	player->setLoyaltyPoints(3600);
	const uint16_t bonus = player->getLoyaltySkillBonus(SKILL_SWORD);
	CHECK(bonus > 0);
	CHECK(player->getSkillLevel(SKILL_SWORD) == 80 + bonus);
	CHECK(player->getMagicLevel() == magic + player->getLoyaltyMagicBonus());
	CHECK(player->getBaseSkill(SKILL_SWORD) == 80 && player->getSkillTries(SKILL_SWORD) == 0);
	CHECK(player->getBaseMagicLevel() == magic);

	// Other modifiers are added once on top.
	player->setVarSkill(SKILL_SWORD, 3);
	CHECK(player->getSkillLevel(SKILL_SWORD) == 80 + bonus + 3);
	player->setVarSkill(SKILL_SWORD, -8);
	CHECK(player->getSkillLevel(SKILL_SWORD) == 80 + bonus - 5);
	player->setVarSkill(SKILL_SWORD, 5);

	const auto matches = [&] {
		const auto& vocation = *player->getVocation();
		return player->getLoyaltySkillBonus(SKILL_SWORD) == reference(vocation, SKILL_SWORD, player->getBaseSkill(SKILL_SWORD),
		                                                             player->getSkillTries(SKILL_SWORD), 50) &&
		       player->getLoyaltyMagicBonus() ==
		           reference(vocation, SKILL_MAGLEVEL, player->getBaseMagicLevel(), player->getSpentMana(), 50);
	};
	CHECK(matches());
	// The bonus follows every way of gaining and losing progress.
	const uint64_t next = player->getVocation()->getReqSkillTries(SKILL_SWORD, 81);
	bool grewWithoutLevel = false;
	for (int i = 0; i < 19; ++i) {
		player->addSkillAdvance(SKILL_SWORD, next / 20);
		grewWithoutLevel |= player->getBaseSkill(SKILL_SWORD) == 80 && player->getLoyaltySkillBonus(SKILL_SWORD) != bonus;
		CHECK(matches());
	}
	CHECK(grewWithoutLevel);
	player->addOfflineTrainingTries(SKILL_SWORD, next);
	CHECK(player->getBaseSkill(SKILL_SWORD) == 81 && matches());
	player->addOfflineTrainingTries(SKILL_MAGLEVEL, 2'000'000);
	CHECK(matches());
	player->removeSkillTries(SKILL_SWORD, next * 3);
	CHECK(player->getBaseSkill(SKILL_SWORD) < 81 && matches());
	player->removeManaSpent(4'000'000);
	CHECK(matches());
	CHECK(player->setVocation(SORCERER));
	CHECK(matches());
	CHECK(player->setVocation(KNIGHT));

	// Switching off removes the effect and keeps the points.
	configure(false);
	player->refreshLoyalty();
	CHECK(player->getSkillLevel(SKILL_SWORD) == player->getBaseSkill(SKILL_SWORD));
	CHECK(player->getMagicLevel() == player->getBaseMagicLevel());
	CHECK(player->getLoyaltyPoints() == 3600);
	CHECK(player->getDescription(1).find("Forgotten") == std::string::npos);
	configure(true);
	player->refreshLoyalty();
	CHECK(matches());
}

TEST_CASE(loyalty_packets)
{
	Fixture fixture;
	ProtocolGameOwnedFixture owned;
	ProtocolGame& protocol = *owned.owner;
	auto player = makePlayer(KNIGHT);
	ProtocolGameAuditTestAccess::bind(protocol, player);

	const auto packet = [&](auto&& send) {
		protocol.getCurrentBuffer() = std::make_shared<OutputMessage>();
		send();
		const auto& buffer = *protocol.getCurrentBuffer();
		return std::vector<uint8_t>(buffer.getOutputBuffer(), buffer.getOutputBuffer() + buffer.getLength());
	};
	const auto skills = [&] { return packet([&] { ProtocolGameAuditTestAccess::skills(protocol); }); };
	const auto details = [&] { return packet([&] { ProtocolGameAuditTestAccess::loyalty(protocol); }); };
	const auto offer = [&] { return packet([&] { ProtocolGameAuditTestAccess::loyaltyOffer(protocol); }); };
	const auto text = [](const std::vector<uint8_t>& bytes) { return std::string(bytes.begin(), bytes.end()); };

	// Classic client: a level byte and a percent byte for each skill, limited instead of wrapped.
	const size_t classicSize = 1 + 2 * (SKILL_LAST + 1);
	CHECK(skills().size() == classicSize);
	for (const auto& [level, sent] : {std::pair{255, 255}, std::pair{256, 255}, std::pair{300, 255}, std::pair{40, 40}}) {
		const int change = level - player->getSkillLevel(SKILL_FIST);
		player->setVarSkill(SKILL_FIST, change);
		const auto bytes = skills();
		CHECK(bytes.size() == classicSize && bytes[0] == 0xA1 && bytes[1] == sent);
		player->setVarSkill(SKILL_FIST, -change);
	}
	CHECK(offer().empty() && details().empty());

	// Astra: same skill packet as before, U16 level with loyalty and U16 trained level.
	ProtocolGameAuditTestAccess::otc(protocol, true);
	const size_t otcSize = skills().size();
	player->addSkillAdvance(SKILL_FIST, 3'000'000);
	// Distinct progress for every slot, including Shielding at level 11 (110 tries to advance).
	player->addSkillAdvance(SKILL_CLUB, 2);
	player->addSkillAdvance(SKILL_SWORD, 4);
	player->addSkillAdvance(SKILL_AXE, 6);
	player->addSkillAdvance(SKILL_DISTANCE, 8);
	player->addSkillAdvance(SKILL_SHIELD, 100);
	player->addSkillAdvance(SKILL_FISHING, 10);
	player->addManaSpent(16);
	player->setLoyaltyPoints(3600);
	const auto bytes = skills();
	CHECK(bytes.size() == otcSize);
	CHECK(bytes[1] + bytes[2] * 256 == player->getBaseSkill(SKILL_FIST) + player->getLoyaltySkillBonus(SKILL_FIST));
	CHECK(bytes[3] + bytes[4] * 256 == player->getBaseSkill(SKILL_FIST) && player->getLoyaltySkillBonus(SKILL_FIST) > 0);

	// Fonticak receives the same offer. Neither client receives details until it answers.
	ProtocolGameAuditTestAccess::effectSource(protocol, true, false, false);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	CHECK(details().empty()); // loading the character asks for the details before the login ends
	const std::string offered = text(offer());
	CHECK(offered == std::string("\x32\x9A\x14\x00", 4) + R"({"v":1,"offer":true})");
	CHECK(details().empty());

	const auto answer = [&](const std::string& value) {
		return packet([&] {
			NetworkMessage msg;
			msg.addByte(0x32);
			msg.addByte(154);
			msg.addString(value);
			CHECK(msg.setBufferPosition(0));
			ProtocolGameAuditTestAccess::parseExtended(protocol, msg);
		});
	};
	CHECK(answer("2").empty() && answer("").empty() && details().empty());
	const std::string answered = text(answer("1"));
	CHECK(answered.find(R"("on":true,"points":3600,"percent":50,"title":"Keeper","nextTitle":"Guardian","nextTitlePoints":4000,)"
	                    R"("nextPercent":0,"nextPercentPoints":0)") != std::string::npos);
	CHECK(answered.find(fmt::format(R"("skills":[{:d},)", player->getLoyaltySkillBonus(SKILL_FIST))) != std::string::npos);
	CHECK(static_cast<uint8_t>(answered[2]) + static_cast<uint8_t>(answered[3]) * 256 + 4u == answered.size());
	const auto fist = player->getLoyaltyProgress(SKILL_FIST);
	const auto checkBars = [&](const std::string& message, std::string_view sword, std::string_view shield,
	                           std::string_view magic) {
		const auto expected = fmt::format(
		    R"("progress":[[{},{}],[400,600],{},[1200,1800],[2666,4000],{},[5000,7500],{}])",
		    fist.trained, fist.effective, sword, shield, magic);
		CHECK(message.find(expected) != std::string::npos);
	};
	checkBars(answered, "[800,1200]", "[0,4545]", "[100,150]");
	// Exercise the player's outgoing protocol, without explicitly asking for another snapshot.
	const auto train = [&](auto action, uint8_t trailingOpcode) {
		const auto data = packet(action);
		CHECK(data.size() >= 4 && data[0] == 0x32 && data[1] == 154);
		const size_t length = data[2] + data[3] * 256u;
		CHECK(data.size() >= length + 4);
		if (trailingOpcode != 0) {
			CHECK(data.size() > length + 4 && data[length + 4] == trailingOpcode);
		} else {
			CHECK(data.size() == length + 4); // No redundant skills or stats packet.
		}
		return std::string(data.begin() + 4, data.begin() + 4 + length);
	};
	constexpr uint8_t skillsOpcode = 0xA1, statsOpcode = 0xA0;
	checkBars(train([&] { player->addSkillAdvance(SKILL_SWORD, 2); }, skillsOpcode), "[1200,1800]", "[0,4545]", "[100,150]");
	checkBars(train([&] { player->addManaSpent(16); }, statsOpcode), "[1200,1800]", "[0,4545]", "[200,300]");
	// Both values stay within their current whole percent.
	checkBars(train([&] { player->addSkillAdvance(SKILL_SHIELD, 1); }, 0), "[1200,1800]", "[90,4636]", "[200,300]");
	checkBars(train([&] { player->addManaSpent(1); }, 0), "[1200,1800]", "[90,4636]", "[206,306]");

	// Offline training can be invoked on a connected player, even without a bonus level change.
	checkBars(train([&] { player->addOfflineTrainingTries(SKILL_SWORD, 2); }, skillsOpcode),
	          "[1600,2400]", "[90,4636]", "[206,306]");
	CHECK(player->getSkillPercent(SKILL_SWORD) == 16);
	checkBars(train([&] { player->addOfflineTrainingTries(SKILL_MAGLEVEL, 16); }, statsOpcode),
	          "[1600,2400]", "[90,4636]", "[306,456]");
	CHECK(player->getMagicLevelPercent() == 3);
	checkBars(train([&] { player->removeSkillTries(SKILL_SWORD, 2, true); }, skillsOpcode),
	          "[1200,1800]", "[90,4636]", "[306,456]");
	CHECK(player->getSkillPercent(SKILL_SWORD) == 12);
	checkBars(train([&] { player->removeManaSpent(16, true); }, statsOpcode),
	          "[1200,1800]", "[90,4636]", "[206,306]");
	CHECK(player->getMagicLevelPercent() == 2);
	CHECK(player->getLoyaltySkillBonus(SKILL_SWORD) == 0 && player->getLoyaltySkillBonus(SKILL_SHIELD) == 0);
	CHECK(player->getLoyaltyMagicBonus() == 0);

	ProtocolGameAuditTestAccess::effectSource(protocol, false, true, false);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	const auto astra = text(details());
	CHECK(astra.find(R"("on":true,"points":3600)") != std::string::npos);
	CHECK(astra.find(R"("skills":[)") != std::string::npos);
	CHECK(astra.find(R"("progress":)") == std::string::npos);
	CHECK(answer("1").empty()); // answered once per connection

	configure(false);
	player->refreshLoyalty();
	CHECK(offer().empty() && skills().size() == otcSize);
	CHECK(text(details()).find(R"("on":false,"points":0,"percent":0,"title":"")") != std::string::npos);
	configure(true);
}

// Printed, not asserted: the numbers of docs/loyalty.pt-BR.md.
TEST_CASE(loyalty_cost)
{
	Fixture fixture;
	auto player = makePlayer(KNIGHT);
	player->addSkillAdvance(SKILL_SWORD, 3'000'000);
	const auto measure = [](const char* name, int rounds, auto&& body) {
		const auto start = std::chrono::steady_clock::now();
		uint64_t sum = 0;
		for (int i = 0; i < rounds; ++i) {
			sum += body(i);
		}
		const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / rounds;
		std::cout << "[cost] " << name << ": " << ns << " ns (" << (sum & 1) << ")\n";
	};
	for (const uint32_t points : {0u, 3600u}) {
		player->setLoyaltyPoints(points);
		const std::string suffix = points == 0 ? " without bonus" : " with bonus";
		measure(("getSkillLevel" + suffix).c_str(), 20'000'000, [&](int i) { return player->getSkillLevel(i % 7); });
		measure(("getMagicLevel" + suffix).c_str(), 20'000'000, [&](int) { return player->getMagicLevel(); });
		measure(("one try" + suffix).c_str(), 1'000'000, [&](int) {
			player->addSkillAdvance(SKILL_AXE, 1);
			return player->getSkillTries(SKILL_AXE);
		});
	}
}

TFS_TEST_MAIN()

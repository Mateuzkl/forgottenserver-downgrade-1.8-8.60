#include "../otpch.h"

#include "../smallnetworkmessage.h"

#include "test_support.h"

#include <cstring>
#include <random>
#include <string>

// Bounds stress for the production small outgoing writer. Runs in every build
// (CHECK is not compiled out by NDEBUG) and is most valuable under ASan/UBSan.
TEST_CASE(small_network_message_random_strings_stay_in_bounds_and_fail_closed)
{
	std::mt19937 random{20261026};
	for (size_t iteration = 0; iteration < 50000; ++iteration) {
		std::string input(random() % 301, '\0');
		for (char& byte : input) {
			byte = static_cast<char>(random() % 256);
		}

		std::string latin1;
		if (iteration % 2 != 0) {
			latin1 = input;
			input.resize(latin1.size() * 2);
			input.resize(simdutf::convert_latin1_to_utf8(latin1.data(), latin1.size(), input.data()));
		}

		SmallNetworkMessage<265> message;
		message.addByte(0x84);
		message.addPosition(Position{1234, 5678, 7});
		message.addByte(180);
		message.addString(input);
		const auto bytes = message.bytes();
		CHECK(bytes.size() >= 9 && bytes.size() <= 265);
		const size_t stringLength = bytes[7] | (static_cast<size_t>(bytes[8]) << 8);
		CHECK(bytes.size() == 9 + stringLength);
		if (iteration % 2 != 0 && input.size() <= 256) {
			CHECK(stringLength == latin1.size());
			CHECK(std::memcmp(bytes.data() + 9, latin1.data(), latin1.size()) == 0);
		}

		SmallNetworkMessage<2> tiny;
		tiny.addString(input);
		CHECK(tiny.bytes().size() == 2);
		tiny.addByte(1);
		CHECK(tiny.bytes().empty());

		SmallNetworkMessage<1> tooSmall;
		tooSmall.addString(input);
		CHECK(tooSmall.bytes().empty());
	}
}

TFS_TEST_MAIN()

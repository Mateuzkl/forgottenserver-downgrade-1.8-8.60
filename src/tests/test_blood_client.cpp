// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "../otpch.h"

#include "../bloodclient.h"
#include "../player.h"

#include "protocolgame_audit_support.h"
#include "protocolgame_owned_fixture.h"
#include "test_support.h"

TEST_CASE(blood_client_needs_the_astra_signature)
{
	CHECK(BloodClient::identify(true, 100) == 100);
	CHECK(BloodClient::identify(false, 100) == 0);
	CHECK(BloodClient::identify(true, 0) == 0);
}

TEST_CASE(blood_client_is_known_by_the_player)
{
	ProtocolGameOwnedFixture fixture;
	auto& protocol = *fixture.owner;
	auto player = std::make_shared<Player>(nullptr);
	ProtocolGameAuditTestAccess::bind(protocol, player);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	CHECK(!player->isBloodClient());
	CHECK(player->getBloodClientVersion() == 0);

	ProtocolGameAuditTestAccess::blood(protocol, 7);
	ProtocolGameAuditTestAccess::bindPlayerClient(protocol);
	CHECK(player->isBloodClient());
	CHECK(player->getBloodClientVersion() == 7);
}

TFS_TEST_MAIN()

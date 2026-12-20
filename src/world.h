// Copyright 2026 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_WORLD_H
#define FS_WORLD_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum WorldType_t : uint8_t
{
	WORLD_TYPE_NO_PVP = 1,
	WORLD_TYPE_PVP = 2,
	WORLD_TYPE_PVP_ENFORCED = 3,
};

struct WorldInfo
{
	uint16_t id = 1;
	std::string name;
	WorldType_t type = WORLD_TYPE_PVP;
	std::string motd;
	std::string locationName;
	std::string ip;
	uint16_t gamePort = 7172;
	uint16_t statusPort = 7171;
	uint32_t creation = 0;
};

class GameWorlds
{
public:
	bool load();
	bool ensureDefaultWorld();

	const WorldInfo* getWorld(uint16_t id) const;
	const WorldInfo* getCurrentWorld() const;
	const std::vector<WorldInfo>& getWorlds() const { return worlds; }

	void setCurrentWorld(uint16_t id) { currentWorldId = id; }
	uint16_t getCurrentWorldId() const { return currentWorldId; }

	// One process per world: the running process keeps a heartbeat row
	// (`world_lock_<id>` in server_config). claimCurrentWorld refuses to start while
	// another process holds it, unless that process is proven gone (same host, and its
	// pid no longer exists or the host rebooted since). A lock of another host is never
	// taken over automatically.
	bool claimCurrentWorld(std::string& error);
	// Held: still ours (refreshed, or re-created if the row vanished). Lost: another
	// process holds it now. Unknown: the database did not answer; try again later.
	enum class ClaimState : uint8_t { Held, Lost, Unknown };
	ClaimState refreshCurrentWorldClaim();
	void releaseCurrentWorldClaim();
	static constexpr uint32_t WORLD_CLAIM_REFRESH_MS = 30 * 1000;

	// Every world has its own Account Manager row (account 1). A world other than 1
	// copies world 1's row into its own world on startup.
	bool ensureAccountManager(uint16_t worldId) const;

	static WorldType_t parseWorldType(std::string_view type);
	static const char* getWorldTypeName(WorldType_t type);

private:
	std::vector<WorldInfo> worlds;
	uint16_t currentWorldId = 1;
	// This process's claim of its world (see claimCurrentWorld); claimNonce is empty
	// while it holds none.
	std::string claimValue(int64_t heartbeat) const;
	bool isOwnClaim(std::string_view value) const;
	std::string claimHost;
	int64_t claimPid = 0;
	std::string claimMachineId;
	std::string claimPidNamespace;
	std::string claimNonce;
};

#endif // FS_WORLD_H

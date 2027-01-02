// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_VOICE_CHAT_H
#define FS_VOICE_CHAT_H

#include "voice_rooms.h"

// The voice rooms of this server. Dispatcher thread only.
class VoiceChat
{
public:
	VoiceChat();

	void receive(uint32_t playerId, std::string_view data);
	void leave(uint32_t playerId) { rooms.leave(playerId); }

private:
	void schedule();

	tfs::voice::Rooms rooms;
	bool scheduled = false;
};

extern VoiceChat g_voiceChat;

#endif // FS_VOICE_CHAT_H

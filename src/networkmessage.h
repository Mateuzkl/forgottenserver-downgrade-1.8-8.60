// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_NETWORKMESSAGE_H
#define FS_NETWORKMESSAGE_H

#include "const.h"
#include "itemid.h"

#include <limits>
#include <memory>

class Item;
class Creature;
class Player;
struct Position;
class RSA;

class NetworkMessage;
using NetworkMessage_ptr = std::shared_ptr<NetworkMessage>;

class NetworkMessage
{
public:
	using MsgSize_t = uint16_t;
	// Headers:
	// 2 bytes for unencrypted message size
	// 4 bytes for checksum
	// 2 bytes for encrypted message size
	static constexpr MsgSize_t INITIAL_BUFFER_POSITION = 8;
	enum
	{
		HEADER_LENGTH = 2
	};
	enum
	{
		CHECKSUM_LENGTH = 4
	};
	enum
	{
		XTEA_MULTIPLE = 8
	};
	enum
	{
		MAX_BODY_LENGTH = NETWORKMESSAGE_MAXSIZE - HEADER_LENGTH - CHECKSUM_LENGTH - XTEA_MULTIPLE
	};
	enum
	{
		MAX_PROTOCOL_BODY_LENGTH = MAX_BODY_LENGTH - 10
	};
	// Maximum XTEA-aligned encrypted region (2-byte inner length + payload + padding)
	// that fits in buffer[HEADER_LENGTH + CHECKSUM_LENGTH .. NETWORKMESSAGE_MAXSIZE).
	static constexpr MsgSize_t MAX_ENCRYPTED_LENGTH = static_cast<MsgSize_t>(
	    ((static_cast<size_t>(NETWORKMESSAGE_MAXSIZE) - static_cast<size_t>(HEADER_LENGTH) -
	      static_cast<size_t>(CHECKSUM_LENGTH)) /
	     static_cast<size_t>(XTEA_MULTIPLE)) *
	    static_cast<size_t>(XTEA_MULTIPLE));
	static constexpr MsgSize_t MAX_ENCRYPTED_PAYLOAD_LENGTH =
	    static_cast<MsgSize_t>(MAX_ENCRYPTED_LENGTH - static_cast<MsgSize_t>(HEADER_LENGTH));
	// Classic CipSoft 8.60 clients use a 16 KiB receive buffer (16384 bytes wire
	// total: 2-byte outer length + 4-byte checksum + 8-byte-aligned XTEA region).
	static constexpr MsgSize_t CIPSOFT_MAX_WIRE_LENGTH = 16384;
	static constexpr MsgSize_t CIPSOFT_MAX_ENCRYPTED_LENGTH = static_cast<MsgSize_t>(
	    ((static_cast<size_t>(CIPSOFT_MAX_WIRE_LENGTH) - static_cast<size_t>(HEADER_LENGTH) -
	      static_cast<size_t>(CHECKSUM_LENGTH)) /
	     static_cast<size_t>(XTEA_MULTIPLE)) *
	    static_cast<size_t>(XTEA_MULTIPLE));
	static constexpr MsgSize_t CIPSOFT_MAX_PAYLOAD_LENGTH =
	    static_cast<MsgSize_t>(CIPSOFT_MAX_ENCRYPTED_LENGTH - static_cast<MsgSize_t>(HEADER_LENGTH));
	static constexpr MsgSize_t CIPSOFT_MAX_COALESCED_BODY_LENGTH = 16352;
	static constexpr size_t MAX_STRING_LENGTH = 8192;

	static_assert(static_cast<size_t>(INITIAL_BUFFER_POSITION) ==
	              static_cast<size_t>(HEADER_LENGTH) + static_cast<size_t>(CHECKSUM_LENGTH) +
	                  static_cast<size_t>(HEADER_LENGTH));
	static_assert((static_cast<size_t>(MAX_ENCRYPTED_LENGTH) % static_cast<size_t>(XTEA_MULTIPLE)) == 0);
	static_assert(static_cast<size_t>(HEADER_LENGTH) + static_cast<size_t>(CHECKSUM_LENGTH) +
	                  static_cast<size_t>(MAX_ENCRYPTED_LENGTH) <=
	              static_cast<size_t>(NETWORKMESSAGE_MAXSIZE));
	static_assert(static_cast<size_t>(CHECKSUM_LENGTH) + static_cast<size_t>(MAX_ENCRYPTED_LENGTH) <=
	              std::numeric_limits<MsgSize_t>::max());
	static_assert(static_cast<size_t>(MAX_PROTOCOL_BODY_LENGTH) <= static_cast<size_t>(MAX_ENCRYPTED_PAYLOAD_LENGTH));
	static_assert((static_cast<size_t>(CIPSOFT_MAX_ENCRYPTED_LENGTH) % static_cast<size_t>(XTEA_MULTIPLE)) == 0);
	static_assert(static_cast<size_t>(HEADER_LENGTH) + static_cast<size_t>(CHECKSUM_LENGTH) +
	                  static_cast<size_t>(CIPSOFT_MAX_ENCRYPTED_LENGTH) <=
	              static_cast<size_t>(CIPSOFT_MAX_WIRE_LENGTH));
	static_assert(static_cast<size_t>(CIPSOFT_MAX_COALESCED_BODY_LENGTH) <=
	              static_cast<size_t>(CIPSOFT_MAX_PAYLOAD_LENGTH));
	static_assert(static_cast<size_t>(CIPSOFT_MAX_PAYLOAD_LENGTH) <=
	              static_cast<size_t>(MAX_ENCRYPTED_PAYLOAD_LENGTH));
	static_assert(static_cast<size_t>(INITIAL_BUFFER_POSITION) + static_cast<size_t>(MAX_PROTOCOL_BODY_LENGTH) +
	                  (static_cast<size_t>(XTEA_MULTIPLE) - 1) <=
	              static_cast<size_t>(NETWORKMESSAGE_MAXSIZE));

	struct ActiveBytesCopyTag
	{};

	NetworkMessage() : buffer{} {}
	NetworkMessage(const NetworkMessage&) = default;
	NetworkMessage& operator=(const NetworkMessage&) = default;
	NetworkMessage(NetworkMessage&&) noexcept = default;
	NetworkMessage& operator=(NetworkMessage&&) noexcept = default;
	NetworkMessage(const NetworkMessage& other, ActiveBytesCopyTag) noexcept;

	void reset()
	{
		info.length = 0;
		info.position = INITIAL_BUFFER_POSITION;
		info.basePosition = INITIAL_BUFFER_POSITION;
		info.overrun = false;
	}

	// simply read functions for incoming message
	uint8_t getByte()
	{
		if (!canRead(1)) {
			return 0;
		}

		return buffer[info.position++];
	}

	// position is unsigned, so decrementing at 0 wraps to 65535 and indexes past
	// the end of a NETWORKMESSAGE_MAXSIZE (65500) buffer. Every current caller is
	// guarded — parseAutoWalk validates that the direction bytes exactly consume
	// the message — but the primitive itself should not depend on that.
	uint8_t getPreviousByte()
	{
		if (info.position == 0) {
			info.overrun = true;
			return 0;
		}
		return buffer[--info.position];
	}

	template <typename T>
	std::enable_if_t<std::is_trivially_copyable_v<T>, T> get() noexcept
	{
		static_assert(std::is_trivially_constructible_v<T>, "Destination type must be trivially constructible");

		if (!canRead(sizeof(T))) {
			return 0;
		}

		T value;
		std::memcpy(&value, buffer.data() + info.position, sizeof(T));
		info.position += sizeof(T);
		return value;
	}

	ItemId getItemId() noexcept
	{
		const uint16_t id = get<uint16_t>();
		return id == WIDE_ITEM_ID ? get<uint32_t>() : id;
	}

	std::string getString(uint16_t stringLen = 0);
	Position getPosition();

	// skips count unknown/unused bytes in an incoming message
	void skipBytes(int16_t count)
	{
		const int32_t next = static_cast<int32_t>(info.position) + static_cast<int32_t>(count);
		if (next < 0 || next > static_cast<int32_t>(NETWORKMESSAGE_MAXSIZE)) {
			info.overrun = true;
			return;
		}
		info.position = static_cast<MsgSize_t>(next);
	}

	// simply write functions for outgoing message
	void addByte(uint8_t value)
	{
		if (!canAdd(1)) {
			return;
		}

		buffer[info.position++] = value;
		info.length++;
	}

	template <typename T>
	void add(T value)
	{
		if (!canAdd(sizeof(T))) {
			return;
		}

		std::memcpy(buffer.data() + info.position, &value, sizeof(T));
		info.position += sizeof(T);
		info.length += sizeof(T);
	}

	void addBytes(const char* bytes, size_t size);
	[[nodiscard]] bool addPaddingBytes(size_t n);

	void addString(std::string_view value);

	void addDouble(double value, uint8_t precision = 2);

	// write functions for complex types
	void addPosition(const Position& pos);
	// Writes the id as it is, in the format of itemid.h.
	void addRawItemId(ItemId id)
	{
		if (getItemIdSize(id) == sizeof(uint16_t)) {
			add<uint16_t>(static_cast<uint16_t>(id));
		} else {
			add<uint16_t>(WIDE_ITEM_ID);
			add<uint32_t>(id);
		}
	}
	void addItemId(ItemId itemId);
	void addItem(ItemId id, uint8_t count, bool sendTier = false, bool alwaysSendTier = false,
	             bool sendQuickLootFlags = false, bool sendAstraItemState = false,
	             bool sendAstraQuiverCountU16 = false, bool sendAstraItemMetadata = false,
	             bool sendContainerTypes = false, const Player* viewer = nullptr);
	void addItem(const Item* item, bool sendTier = false, bool alwaysSendTier = false, bool sendQuiverCount = false,
	             bool sendQuickLootFlags = false, bool sendAstraItemState = false,
	             bool sendAstraQuiverCountU16 = false, bool sendAstraItemMetadata = false,
	             bool sendContainerTypes = false, const Player* viewer = nullptr);

	MsgSize_t getLength() const { return info.length; }

	void setLength(MsgSize_t newLength) { info.length = newLength; }

	void setPayloadLength(MsgSize_t payloadLength) noexcept
	{
		info.basePosition = info.position;
		info.length = payloadLength;
	}

	MsgSize_t getBufferPosition() const { return info.position; }

	MsgSize_t getRemainingBufferLength() const
	{
		return info.position <= info.length ? static_cast<MsgSize_t>(info.length - info.position) : 0;
	}

	[[nodiscard]] MsgSize_t getReadableBytes() const noexcept
	{
		const size_t end = std::min<size_t>(
		    buffer.size(), static_cast<size_t>(info.basePosition) + static_cast<size_t>(info.length));
		return static_cast<size_t>(info.position) <= end
		           ? static_cast<MsgSize_t>(end - static_cast<size_t>(info.position))
		           : 0;
	}

	bool setBufferPosition(MsgSize_t pos)
	{
		if (pos < NETWORKMESSAGE_MAXSIZE - INITIAL_BUFFER_POSITION) {
			info.position = pos + INITIAL_BUFFER_POSITION;
			return true;
		}
		return false;
	}

	uint16_t getLengthHeader() const { return static_cast<uint16_t>(buffer[0] | buffer[1] << 8); }

	bool isOverrun() const { return info.overrun; }

	uint8_t* getBuffer() { return &buffer[0]; }
	const uint8_t* getBuffer() const { return &buffer[0]; }

	uint8_t* getBodyBuffer()
	{
		info.position = HEADER_LENGTH;
		info.basePosition = 0;
		info.overrun = false;
		return &buffer[HEADER_LENGTH];
	}

	uint8_t* getRemainingBuffer() { return &buffer[0] + info.position; }

protected:
	// OutputMessage only: it writes every byte it sends before sending it (payload,
	// length/checksum headers, XTEA padding filled with 0x33), so its 64 KB buffer is
	// not zero-filled on each allocation from the pool. Leaves the buffer indeterminate.
	struct UninitializedBufferTag
	{};
	explicit NetworkMessage(UninitializedBufferTag) noexcept {}

	struct NetworkMessageInfo
	{
		MsgSize_t length = 0;
		MsgSize_t position = INITIAL_BUFFER_POSITION;
		MsgSize_t basePosition = INITIAL_BUFFER_POSITION;
		bool overrun = false;
	};

	NetworkMessageInfo info = {};
	std::array<uint8_t, NETWORKMESSAGE_MAXSIZE> buffer;

private:
	bool canAdd(size_t size) const { return (size + info.position) < MAX_BODY_LENGTH; }

	bool canRead(int32_t size)
	{
		if (size < 0) {
			info.overrun = true;
			return false;
		}
		const size_t end = std::min<size_t>(
		    buffer.size(), static_cast<size_t>(info.basePosition) + static_cast<size_t>(info.length));
		if (static_cast<size_t>(info.position) > end ||
		    static_cast<size_t>(size) > end - static_cast<size_t>(info.position)) {
			info.overrun = true;
			return false;
		}
		return true;
	}
};

namespace tfs::net {

std::shared_ptr<NetworkMessage> make_network_message();
std::shared_ptr<NetworkMessage> make_network_message(const NetworkMessage& other);
std::shared_ptr<NetworkMessage> clone_incoming_packet(const NetworkMessage& other);

} // namespace tfs::net

#endif // FS_NETWORKMESSAGE_H

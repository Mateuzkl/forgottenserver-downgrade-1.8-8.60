// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_PROTOCOL_H
#define FS_PROTOCOL_H

#include "connection.h"
#include "xtea.h"

class Protocol : public std::enable_shared_from_this<Protocol>
{
public:
	explicit Protocol(Connection_ptr connection) : connection(connection) {}
	virtual ~Protocol() = default;

	// non-copyable
	Protocol(const Protocol&) = delete;
	Protocol& operator=(const Protocol&) = delete;

	virtual void parsePacket(NetworkMessage&) {}

	virtual void onSendMessage(const OutputMessage_ptr& msg) const;
	[[nodiscard]] bool validateOutgoingFrame(const OutputMessage& msg) const noexcept;
	[[nodiscard]] bool isChecksumEnabled() const noexcept { return checksumEnabled; }
	// Only meaningful when the checksum is disabled: accept an incoming Adler-32
	// prefix when it happens to be present and valid (legacy admin tools).
	[[nodiscard]] bool isChecksumOptional() const noexcept { return checksumOptional; }
	[[nodiscard]] virtual uint32_t getMaxCoalescedBodyLength() const noexcept
	{
		return NetworkMessage::MAX_PROTOCOL_BODY_LENGTH;
	}
	[[nodiscard]] virtual uint32_t getMaxOutgoingPayloadLength() const noexcept
	{
		return NetworkMessage::MAX_ENCRYPTED_PAYLOAD_LENGTH;
	}
	[[nodiscard]] virtual size_t getMaxOutgoingWireLength() const noexcept { return NETWORKMESSAGE_MAXSIZE; }
	void onRecvMessage(NetworkMessage& msg);
	virtual void onRecvFirstMessage(NetworkMessage& msg) = 0;
	virtual void onConnect() {}

	bool isConnectionExpired() const { return connection.expired(); }

	Connection_ptr getConnection() const { return connection.lock(); }

	uint32_t getIP() const;
	uint32_t getIP(std::string_view s) const;

	// Use this function for autosend messages only
	OutputMessage_ptr getOutputBuffer(int32_t size);

	OutputMessage_ptr& getCurrentBuffer() { return outputBuffer; }

	void send(OutputMessage_ptr msg) const
	{
		if (auto connection = getConnection()) {
			connection->send(msg);
		}
	}

protected:
	void disconnect() const
	{
		if (auto connection = getConnection()) {
			connection->close();
		}
	}
	void enableXTEAEncryption() { encryptionEnabled = true; }
	void setXTEAKey(const xtea::key& key) { this->key = xtea::expand_key(key); }
	void disableChecksum() { checksumEnabled = false; }
	void setChecksumOptional(bool value) { checksumOptional = value; }

	static bool RSA_decrypt(NetworkMessage& msg);

	void setRawMessages(bool value) { rawMessages = value; }

	virtual void release() {}

	static constexpr size_t RSA_BUFFER_LENGTH = 128;

private:
	friend class Connection;
	friend class ConnectionManager;
	friend class OutputMessagePool;

	OutputMessage_ptr outputBuffer;

	const ConnectionWeak_ptr connection;
	xtea::round_keys key{};
	bool inAutosend = false;
	bool encryptionEnabled = false;
	bool checksumEnabled = true;
	bool checksumOptional = false;
	bool rawMessages = false;
};

#endif

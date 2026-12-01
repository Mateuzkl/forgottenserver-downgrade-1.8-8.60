// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

// Regression tests for the ownership contract between Connection::messageQueue and
// an in-flight asio::async_write().
//
// The bug these cover: the producer-side overflow path in Connection::send() called
// messageQueue.clear() while an async write was still reading the front message's
// inline buffer. The queue held the only strong reference to that OutputMessage, so
// clearing it freed the buffer under Asio (use-after-free), and the completion then
// ran messageQueue.pop_front() on an already-empty deque.

#include "../otpch.h"

#include "../configmanager.h"
#include "../connection.h"
#include "../outputmessage.h"
#include "../performance_metrics.h"
#include "../protocol.h"
#include "../reactor.h"
#include "../server.h"
#include "../tasks.h"
#include "../tools.h"
#include "test_support.h"

#include <cstring>
#include <future>
#include <thread>

// Grants the tests access to Connection internals. Declared as a friend in
// connection.h; see the note there.
struct ConnectionTestAccess
{
	static asio::ip::tcp::socket& socket(Connection& connection) { return connection.socket; }
	static std::recursive_mutex& lock(Connection& connection) { return connection.connectionLock; }
	static size_t queueSize(Connection& connection) { return connection.messageQueue.size(); }
	static bool isClosed(Connection& connection) { return connection.isClosed(); }
	static bool isSocketOpen(Connection& connection) { return connection.socket.is_open(); }
	static void setProtocol(Connection& connection, Protocol_ptr protocol)
	{
		connection.protocol = std::move(protocol);
	}
	static void onWriteOperation(Connection& connection, const asio::error_code& error)
	{
		connection.onWriteOperation(error);
	}
	static void postFollowUpRead(const Connection_ptr& connection)
	{
		asio::post(connection->strand, [connection] {
			connection->receivedFirst = true;
			connection->msg.setLength(NetworkMessage::HEADER_LENGTH + 1);
			*connection->msg.getBodyBuffer() = 0x1E;
			connection->parsePacket({});
		});
	}
};

struct ServiceManagerTestAccess
{
	static asio::io_context& context(ServiceManager& manager) { return manager.io_context; }
	static void die(ServiceManager& manager) { manager.die(); }
};

namespace {

// Protocol is abstract and its real onSendMessage() rewrites the buffer (length
// header, XTEA, checksum). The tests only care about buffer lifetime, so this keeps
// the payload byte-for-byte and does nothing else.
class NullProtocol final : public Protocol
{
public:
	explicit NullProtocol(Connection_ptr connection) : Protocol(std::move(connection)) {}

	void onRecvFirstMessage(NetworkMessage&) override {}
	void onSendMessage(const OutputMessage_ptr&) const override {}
};

void resetConnectionManager()
{
	ConnectionManager::getInstance().closeAll();
	ConfigManager::setInteger(ConfigManager::MAX_CONNECTIONS, 2000);
	ConfigManager::setInteger(ConfigManager::MAX_CONNECTIONS_PER_IP, 10);
}

OutputMessage_ptr makeMessage(size_t payloadBytes)
{
	auto msg = std::make_shared<OutputMessage>();
	for (size_t i = 0; i < payloadBytes; ++i) {
		msg->addByte(static_cast<uint8_t>(i));
	}
	return msg;
}

// Builds a real, connected TCP pair on the loopback and hands the server end to a
// Connection.
struct ConnectedPair
{
	asio::io_context ioContext;
	asio::ip::tcp::acceptor acceptor{ioContext};
	asio::ip::tcp::socket peer{ioContext};
	Connection_ptr connection;

	ConnectedPair()
	{
		const asio::ip::tcp::endpoint localhost{asio::ip::make_address("127.0.0.1"), 0};
		acceptor.open(localhost.protocol());
		acceptor.bind(localhost);
		acceptor.listen();

		connection = ConnectionManager::getInstance().createConnection(ioContext, {});
		ConnectionTestAccess::setProtocol(*connection, std::make_shared<NullProtocol>(connection));

		peer.open(localhost.protocol());
		peer.set_option(asio::socket_base::receive_buffer_size{2048});
		peer.connect(acceptor.local_endpoint());
		// A single poll does not guarantee async_accept completion on Windows.
		// Establish the fixture synchronously before configuring the accepted socket.
		acceptor.accept(ConnectionTestAccess::socket(*connection));

		// Keep the kernel buffers small so saturating them below is cheap.
		ConnectionTestAccess::socket(*connection).set_option(asio::socket_base::send_buffer_size{2048});
	}

	// Fill the currently available send space without reading from the peer.
	// TCP acknowledgements can still free space after would_block, so the caller
	// must observe whether the subsequent asynchronous write actually stays pending.
	void saturateSendBuffer()
	{
		auto& socket = ConnectionTestAccess::socket(*connection);
		socket.non_blocking(true);

		const std::vector<uint8_t> filler(16 * 1024, 0xAB);
		asio::error_code error;
		for (int attempt = 0; attempt < 4096; ++attempt) {
			const size_t written = socket.write_some(asio::buffer(filler), error);
			if (error || written == 0) {
				break;
			}
		}
		CHECK(error == asio::error::would_block);
	}

	std::weak_ptr<OutputMessage> startPendingWrite()
	{
		// would_block can be transient while TCP acknowledgements free send space.
		// Observe a pending write instead of assuming the next send cannot finish.
		for (int attempt = 0; attempt < 100; ++attempt) {
			saturateSendBuffer();
			std::weak_ptr<OutputMessage> inFlight;
			{
				auto msg = makeMessage(4'096);
				inFlight = msg;
				connection->send(msg);
			}
			ioContext.poll();
			ioContext.restart();
			if (!inFlight.expired() && ConnectionTestAccess::queueSize(*connection) == 1) {
				return inFlight;
			}
			CHECK(ConnectionTestAccess::queueSize(*connection) == 0);
			CHECK(!ConnectionTestAccess::isClosed(*connection));
		}
		throw std::runtime_error("Loopback fixture could not establish a pending write");
	}

	void drain()
	{
		// IOCP cancellation/completion need not be ready during a single poll.
		ioContext.run_for(std::chrono::seconds{1});
		ioContext.restart();
	}

	~ConnectedPair()
	{
		// Assertions can throw before a case reaches resetConnectionManager().
		// Release the manager's ownership before destroying this io_context.
		if (connection) connection->close(Connection::FORCE_CLOSE);
		asio::error_code ignored;
		peer.close(ignored);
		acceptor.close(ignored);
		drain();
	}
};

} // namespace

// The core regression: overflow-triggered forced close must not free the buffer that
// a pending async_write() is still reading from.
TEST_CASE(test_queue_overflow_does_not_free_in_flight_write_buffer)
{
	resetConnectionManager();
	ConnectedPair pair;
	auto& connection = *pair.connection;

	// Start a write that cannot drain, then drop the test's own reference. From here
	// the only owners are Connection's queue and — after the fix — the completion
	// handler that Asio holds while the write is in flight.
	const auto inFlight = pair.startPendingWrite();

	CHECK(!inFlight.expired());
	CHECK(ConnectionTestAccess::queueSize(connection) == 1);

	// Fill the queue to exactly the limit. These never start a write of their own:
	// the first message still holds the write slot.
	while (ConnectionTestAccess::queueSize(connection) < MAX_PENDING_WRITE_MESSAGES) {
		connection.send(makeMessage(16));
	}
	CHECK(ConnectionTestAccess::queueSize(connection) == MAX_PENDING_WRITE_MESSAGES);
	CHECK(!ConnectionTestAccess::isClosed(connection));

	// One more send trips the backpressure limit and force-closes.
	connection.send(makeMessage(16));
	CHECK(ConnectionTestAccess::isClosed(connection));

	// The assertion that fails before the fix: the overflow path used to clear the
	// queue here, dropping the last reference to a buffer Asio was still reading.
	CHECK(!inFlight.expired());

	// Let the cancelled write's completion run. It must pop safely, drain the queue
	// from the completion side, and terminate the connection without UB.
	pair.drain();

	CHECK(ConnectionTestAccess::queueSize(connection) == 0);
	CHECK(ConnectionTestAccess::isClosed(connection));
	CHECK(inFlight.expired()); // released only after the write completed

	resetConnectionManager();
}

// The completion handler owns its message independently of the queue, so it must
// tolerate arriving at an empty deque instead of calling pop_front() on it.
TEST_CASE(test_write_completion_on_empty_queue_is_safe)
{
	resetConnectionManager();
	ConnectedPair pair;
	auto& connection = *pair.connection;

	connection.close(Connection::FORCE_CLOSE);
	CHECK(ConnectionTestAccess::queueSize(connection) == 0);

	// Before the fix this was an unconditional pop_front() on an empty deque.
	ConnectionTestAccess::onWriteOperation(connection, asio::error::operation_aborted);
	CHECK(ConnectionTestAccess::queueSize(connection) == 0);

	ConnectionTestAccess::onWriteOperation(connection, {});
	CHECK(ConnectionTestAccess::queueSize(connection) == 0);
	CHECK(ConnectionTestAccess::isClosed(connection));

	resetConnectionManager();
}

// A forced close while a write is pending must terminate cleanly: the connection is
// released from the manager and no queued message survives the completion.
TEST_CASE(test_forced_close_with_pending_write_terminates_cleanly)
{
	resetConnectionManager();
	auto& manager = ConnectionManager::getInstance();
	ConnectedPair pair;
	auto& connection = *pair.connection;
	CHECK(manager.getConnectionCount() == 1);
	const auto inFlight = pair.startPendingWrite();
	CHECK(!inFlight.expired());

	connection.send(makeMessage(32));
	CHECK(ConnectionTestAccess::queueSize(connection) == 2);

	connection.close(Connection::FORCE_CLOSE);
	CHECK(manager.getConnectionCount() == 0);
	CHECK(!inFlight.expired()); // still owned by the pending write

	pair.drain();

	CHECK(ConnectionTestAccess::queueSize(connection) == 0);
	CHECK(inFlight.expired());

	resetConnectionManager();
}

// Sends below the limit must keep working normally: backpressure is a ceiling, not a
// behaviour change for ordinary traffic.
TEST_CASE(test_normal_send_below_limit_is_unaffected)
{
	resetConnectionManager();
	ConnectedPair pair;
	auto& connection = *pair.connection;

	connection.send(makeMessage(8));
	pair.drain();

	// Small write against an empty socket buffer completes immediately and drains.
	CHECK(ConnectionTestAccess::queueSize(connection) == 0);
	CHECK(!ConnectionTestAccess::isClosed(connection));

	connection.close(Connection::FORCE_CLOSE);
	resetConnectionManager();
}

// Regression for Point 1: onWriteOperation() must release the recursive connectionLock
// before calling internalSend(), so queued back-to-back writes do not hold connectionLock
// across XTEA/Adler-32 encryption and stall dispatcher-thread Connection::send().
TEST_CASE(test_on_write_operation_releases_connection_lock_during_internal_send)
{
	class LockProbingProtocol final : public Protocol
	{
	public:
		explicit LockProbingProtocol(Connection_ptr connection) : Protocol(std::move(connection)) {}
		void onRecvFirstMessage(NetworkMessage&) override {}
		void onSendMessage(const OutputMessage_ptr&) const override
		{
			auto conn = getConnection();
			CHECK(conn != nullptr);
			bool acquiredFromOtherThread = false;
			std::thread probe([&] {
				std::unique_lock<std::recursive_mutex> guard(ConnectionTestAccess::lock(*conn), std::try_to_lock);
				acquiredFromOtherThread = guard.owns_lock();
			});
			probe.join();
			++sendCount;
			allUnlocked = allUnlocked && acquiredFromOtherThread;
		}
		mutable size_t sendCount = 0;
		mutable bool allUnlocked = true;
	};

	resetConnectionManager();
	ConnectedPair pair;
	auto& connection = *pair.connection;
	auto proto = std::make_shared<LockProbingProtocol>(pair.connection);
	ConnectionTestAccess::setProtocol(connection, proto);

	const auto firstInFlight = pair.startPendingWrite();
	CHECK(!firstInFlight.expired());
	const auto sendsBeforeDrain = proto->sendCount;
	CHECK(sendsBeforeDrain >= 1);
	CHECK(proto->allUnlocked);

	// Queue a second message so it is dispatched from onWriteOperation() -> internalSend().
	connection.send(makeMessage(64));
	CHECK(ConnectionTestAccess::queueSize(connection) == 2);
	CHECK(proto->sendCount == sendsBeforeDrain);

	// Drain peer socket so the first write completes and chains into the second write.
	pair.peer.non_blocking(true);
	std::vector<uint8_t> sink(64 * 1024);
	// Deadline-based: fixed attempt counts flake under sanitizers and loaded CI.
	const auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (proto->sendCount < sendsBeforeDrain + 1 && std::chrono::steady_clock::now() < drainDeadline) {
		asio::error_code readErr;
		while (pair.peer.read_some(asio::buffer(sink), readErr) > 0 && !readErr) {}
		pair.ioContext.poll();
		pair.ioContext.restart();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}

	CHECK(proto->sendCount == sendsBeforeDrain + 1);
	CHECK(proto->allUnlocked);

	connection.close(Connection::FORCE_CLOSE);
	pair.drain();
	resetConnectionManager();
}

// Regression for Point 4: escalating a graceful close (closed=true, socket still draining)
// to FORCE_CLOSE (e.g. write timeout or error) must actually close the socket without
// freeing the in-flight write buffer prematurely.
TEST_CASE(test_graceful_close_transitions_to_force_close_with_pending_write)
{
	resetConnectionManager();
	ConnectedPair pair;
	auto& connection = *pair.connection;

	const auto inFlight = pair.startPendingWrite();
	connection.send(makeMessage(32));
	CHECK(ConnectionTestAccess::queueSize(connection) == 2);

	// Graceful close leaves the socket open while the queued messages drain.
	connection.close(false);
	CHECK(ConnectionTestAccess::isClosed(connection));
	CHECK(ConnectionTestAccess::isSocketOpen(connection));
	CHECK(!inFlight.expired());

	// Escalation to FORCE_CLOSE must close the socket immediately while keeping the
	// in-flight OutputMessage alive until the aborted write completion runs.
	connection.close(Connection::FORCE_CLOSE);
	CHECK(!ConnectionTestAccess::isSocketOpen(connection));
	CHECK(!inFlight.expired());

	pair.drain();
	CHECK(ConnectionTestAccess::queueSize(connection) == 0);
	CHECK(inFlight.expired());

	resetConnectionManager();
}

// Regression for Point 2: checksummed protocols must reject missing/corrupted checksums
// (including 4-byte zero payloads) both on single-socket handshake and after handshake,
// while checksum-disabled protocols remain unaffected.
TEST_CASE(test_connection_enforces_mandatory_checksum_after_handshake)
{
	class RecvCountingProtocol final : public Protocol
	{
	public:
		RecvCountingProtocol(Connection_ptr connection, bool useChecksum) : Protocol(std::move(connection))
		{
			if (!useChecksum) {
				disableChecksum();
			}
		}
		void onRecvFirstMessage(NetworkMessage&) override { ++firstCount; }
		void parsePacket(NetworkMessage& msg) override
		{
			++followUpCount;
			lastFollowUpReadable = msg.getReadableBytes();
		}
		size_t firstCount = 0;
		size_t followUpCount = 0;
		size_t lastFollowUpReadable = 0;
		void allowOptionalChecksum() { setChecksumOptional(true); }
	};

	auto buildFrame = [](std::span<const uint8_t> body, bool addChecksum, bool corruptChecksum = false) {
		std::vector<uint8_t> wire;
		const uint16_t outerLen =
		    static_cast<uint16_t>(body.size() + (addChecksum ? NetworkMessage::CHECKSUM_LENGTH : 0));
		wire.resize(NetworkMessage::HEADER_LENGTH + outerLen);
		std::memcpy(wire.data(), &outerLen, sizeof(outerLen));
		size_t offset = NetworkMessage::HEADER_LENGTH;
		if (addChecksum) {
			uint32_t csum = adlerChecksum(body.data(), body.size());
			if (corruptChecksum) {
				csum ^= 0x00FF00FFu;
			}
			std::memcpy(wire.data() + offset, &csum, sizeof(csum));
			offset += NetworkMessage::CHECKSUM_LENGTH;
		}
		std::memcpy(wire.data() + offset, body.data(), body.size());
		return wire;
	};

	auto pumpUntil = [](ConnectedPair& pair, auto&& predicate) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!predicate() && std::chrono::steady_clock::now() < deadline) {
			pair.ioContext.poll();
			pair.ioContext.restart();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	};

	resetConnectionManager();

	// Case 1: Checksummed protocol accepts valid handshake + valid follow-up, then rejects bad checksum.
	{
		ConnectedPair pair;
		auto proto = std::make_shared<RecvCountingProtocol>(pair.connection, true);
		pair.connection->accept(proto);

		const std::array<uint8_t, 5> firstBody{0x0A, 1, 2, 3, 4};
		asio::write(pair.peer, asio::buffer(buildFrame(firstBody, true)));
		pumpUntil(pair, [&] { return proto->firstCount == 1; });
		CHECK(proto->firstCount == 1);
		CHECK(!ConnectionTestAccess::isClosed(*pair.connection));

		const std::array<uint8_t, 4> validBody{0x1E, 0xAA, 0xBB, 0xCC};
		asio::write(pair.peer, asio::buffer(buildFrame(validBody, true)));
		pumpUntil(pair, [&] { return proto->followUpCount == 1; });
		CHECK(proto->followUpCount == 1);
		CHECK(!ConnectionTestAccess::isClosed(*pair.connection));

		// Corrupted checksum after handshake must force-close without calling parsePacket.
		asio::write(pair.peer, asio::buffer(buildFrame(validBody, true, true)));
		pumpUntil(pair, [&] { return ConnectionTestAccess::isClosed(*pair.connection); });
		CHECK(ConnectionTestAccess::isClosed(*pair.connection));
		CHECK(!ConnectionTestAccess::isSocketOpen(*pair.connection));
		CHECK(proto->followUpCount == 1);
	}

	// Case 2: 4-byte all-zero follow-up packet must not pass as checksum==0.
	{
		ConnectedPair pair;
		auto proto = std::make_shared<RecvCountingProtocol>(pair.connection, true);
		pair.connection->accept(proto);

		const std::array<uint8_t, 5> firstBody{0x0A, 1, 2, 3, 4};
		asio::write(pair.peer, asio::buffer(buildFrame(firstBody, true)));
		pumpUntil(pair, [&] { return proto->firstCount == 1; });
		CHECK(proto->firstCount == 1);

		const std::array<uint8_t, 6> zeroChecksumOnly{0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
		asio::write(pair.peer, asio::buffer(zeroChecksumOnly));
		pumpUntil(pair, [&] { return ConnectionTestAccess::isClosed(*pair.connection); });
		CHECK(ConnectionTestAccess::isClosed(*pair.connection));
		CHECK(proto->followUpCount == 0);
	}

	// Case 3: Unchecksummed protocol (e.g. ProtocolAdmin) accepts packets without checksum.
	{
		ConnectedPair pair;
		auto proto = std::make_shared<RecvCountingProtocol>(pair.connection, false);
		pair.connection->accept(proto);

		const std::array<uint8_t, 5> firstBody{0xFE, 1, 2, 3, 4};
		asio::write(pair.peer, asio::buffer(buildFrame(firstBody, false)));
		pumpUntil(pair, [&] { return proto->firstCount == 1; });
		CHECK(proto->firstCount == 1);

		const std::array<uint8_t, 4> followBody{0x05, 0x11, 0x22, 0x33};
		asio::write(pair.peer, asio::buffer(buildFrame(followBody, false)));
		pumpUntil(pair, [&] { return proto->followUpCount == 1; });
		CHECK(proto->followUpCount == 1);
		CHECK(!ConnectionTestAccess::isClosed(*pair.connection));
	}

	// Case 4: A checksum-optional protocol (ProtocolAdmin) accepts both framings, so
	// legacy tools that do prefix an Adler-32 keep working.
	{
		ConnectedPair pair;
		auto proto = std::make_shared<RecvCountingProtocol>(pair.connection, false);
		proto->allowOptionalChecksum();
		pair.connection->accept(proto);

		const std::array<uint8_t, 5> firstBody{0xFE, 1, 2, 3, 4};
		asio::write(pair.peer, asio::buffer(buildFrame(firstBody, true)));
		pumpUntil(pair, [&] { return proto->firstCount == 1; });
		CHECK(proto->firstCount == 1);

		const std::array<uint8_t, 4> followBody{0x05, 0x11, 0x22, 0x33};
		asio::write(pair.peer, asio::buffer(buildFrame(followBody, true)));
		pumpUntil(pair, [&] { return proto->followUpCount == 1; });
		CHECK(proto->followUpCount == 1);
		CHECK(proto->lastFollowUpReadable == followBody.size());

		asio::write(pair.peer, asio::buffer(buildFrame(followBody, false)));
		pumpUntil(pair, [&] { return proto->followUpCount == 2; });
		CHECK(proto->followUpCount == 2);
		CHECK(proto->lastFollowUpReadable == followBody.size());
		CHECK(!ConnectionTestAccess::isClosed(*pair.connection));
	}

	resetConnectionManager();
}

// The token bucket itself is unit tested elsewhere; this covers its integration in
// Connection::parseHeader(): exceeding MAX_PACKETS_PER_SECOND must force-close the
// connection, stop delivering packets and record the rejection metric.
TEST_CASE(test_connection_force_closes_when_packet_rate_limit_is_exceeded)
{
	class CountingProtocol final : public Protocol
	{
	public:
		explicit CountingProtocol(Connection_ptr connection) : Protocol(std::move(connection)) { disableChecksum(); }
		void onRecvFirstMessage(NetworkMessage&) override { ++received; }
		void parsePacket(NetworkMessage&) override { ++received; }
		size_t received = 0;
	};

	struct Restore
	{
		int64_t limit = ConfigManager::getInteger(ConfigManager::MAX_PACKETS_PER_SECOND);
		bool metrics = g_performanceMetrics.isEnabled();
		~Restore()
		{
			ConfigManager::setInteger(ConfigManager::MAX_PACKETS_PER_SECOND, limit);
			g_performanceMetrics.setEnabled(metrics);
		}
	} restore;

	resetConnectionManager();
	constexpr size_t limit = 3;
	constexpr size_t sent = 40;
	ConfigManager::setInteger(ConfigManager::MAX_PACKETS_PER_SECOND, limit);
	g_performanceMetrics.setEnabled(true);
	(void)g_performanceMetrics.takeNetworkTrafficSnapshot();

	{
		ConnectedPair pair;
		auto proto = std::make_shared<CountingProtocol>(pair.connection);
		pair.connection->accept(proto);

		// One burst far above the bucket capacity, written in a single syscall.
		std::vector<uint8_t> burst;
		for (size_t i = 0; i < sent; ++i) {
			const std::array<uint8_t, 6> frame{0x04, 0x00, 0x1E, 0x01, 0x02, 0x03};
			burst.insert(burst.end(), frame.begin(), frame.end());
		}
		asio::write(pair.peer, asio::buffer(burst));

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!ConnectionTestAccess::isClosed(*pair.connection) && std::chrono::steady_clock::now() < deadline) {
			pair.ioContext.poll();
			pair.ioContext.restart();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		CHECK(ConnectionTestAccess::isClosed(*pair.connection));
		CHECK(!ConnectionTestAccess::isSocketOpen(*pair.connection));
		CHECK(proto->received >= limit);
		CHECK(proto->received < sent);
		CHECK(g_performanceMetrics.takeNetworkTrafficSnapshot().packetRateRejections >= 1);
	}

	resetConnectionManager();
}

TEST_CASE(test_shutdown_joins_inflight_receive_and_send_before_releasing_protocols)
{
	using namespace std::chrono_literals;
	struct BlockedCallback
	{
		explicit BlockedCallback(std::shared_future<void> resume) : resume(std::move(resume)) {}
		std::promise<void> entered;
		std::shared_future<void> resume;
		std::atomic_bool finished{false};

		void run()
		{
			entered.set_value();
			finished.store(resume.wait_for(10s) == std::future_status::ready);
		}
	};

	class BlockingProtocol final : public Protocol
	{
	public:
		BlockingProtocol(const Connection_ptr& connection, BlockedCallback& callback) :
		    Protocol(connection), callback(callback)
		{
			disableChecksum();
		}

		void onRecvFirstMessage(NetworkMessage&) override {}
		void parsePacket(NetworkMessage&) override { callback.run(); }
		void onSendMessage(const OutputMessage_ptr&) const override { callback.run(); }
		void release() override
		{
			releasedEarly.store(!callback.finished.load());
			++releaseCount;
		}

		std::atomic_bool releasedEarly{false};
		std::atomic<size_t> releaseCount{0};

	private:
		BlockedCallback& callback;
	};

	std::promise<void> resume;
	const auto resumeFuture = resume.get_future().share();
	BlockedCallback receive(resumeFuture);
	BlockedCallback send(resumeFuture);
	auto receiveEntered = receive.entered.get_future();
	auto sendEntered = send.entered.get_future();

	resetConnectionManager();
	struct RestoreNetworkThreads
	{
		int64_t previous = getInteger(ConfigManager::NETWORK_THREADS);
		~RestoreNetworkThreads() { ConfigManager::setInteger(ConfigManager::NETWORK_THREADS, previous); }
	} restore;
	ConfigManager::setInteger(ConfigManager::NETWORK_THREADS, 3);
	ServiceManager services;
	auto& io = ServiceManagerTestAccess::context(services);
	auto& manager = ConnectionManager::getInstance();
	auto reader = manager.createConnection(io, {});
	auto writer = manager.createConnection(io, {});
	CHECK(reader && writer);
	auto readProtocol = std::make_shared<BlockingProtocol>(reader, receive);
	auto writeProtocol = std::make_shared<BlockingProtocol>(writer, send);
	ConnectionTestAccess::setProtocol(*reader, readProtocol);
	ConnectionTestAccess::setProtocol(*writer, writeProtocol);

	asio::ip::tcp::acceptor acceptor(io, {asio::ip::address_v4::loopback(), 0});
	asio::ip::tcp::socket peer(io);
	peer.connect(acceptor.local_endpoint());
	acceptor.accept(ConnectionTestAccess::socket(*writer));

	std::promise<bool> stopped;
	auto stopCompleted = stopped.get_future();
	ConnectionTestAccess::postFollowUpRead(reader);
	writer->send(makeMessage(64));
	asio::post(io, [&] {
		const auto deadline = std::chrono::steady_clock::now() + 5s;
		const bool bothEntered = receiveEntered.wait_until(deadline) == std::future_status::ready &&
		                         sendEntered.wait_until(deadline) == std::future_status::ready;
		// The reader leaves the active registry while its callback is still running.
		reader->close(Connection::FORCE_CLOSE);
		ServiceManagerTestAccess::die(services);
		stopped.set_value(bothEntered);
	});
	std::jthread network([&] { services.run(); });

	const bool stoppedBeforeResume = stopCompleted.wait_for(6s) == std::future_status::ready &&
	                                 stopCompleted.get();
	const bool releasedBeforeResume = readProtocol->releaseCount.load() != 0 ||
	                                  writeProtocol->releaseCount.load() != 0;
	resume.set_value();
	network.join();
	manager.closeAll();

	CHECK(stoppedBeforeResume);
	CHECK(!releasedBeforeResume);
	CHECK(receive.finished && send.finished);
	CHECK(!readProtocol->releasedEarly && !writeProtocol->releasedEarly);
	CHECK(readProtocol->releaseCount == 1);
	CHECK(writeProtocol->releaseCount == 1);
	CHECK(reader->isClosed() && writer->isClosed());
	CHECK(!ConnectionTestAccess::isSocketOpen(*writer));
	CHECK(manager.getConnectionCount() == 0);
}

TEST_CASE(test_shutdown_releases_cleanup_queued_before_dispatcher_stop_exactly_once)
{
	class ReleaseCountingProtocol final : public Protocol
	{
	public:
		using Protocol::Protocol;
		void onRecvFirstMessage(NetworkMessage&) override {}
		void release() override { ++releaseCount; }
		size_t releaseCount = 0;
	};

	resetConnectionManager();
	asio::io_context io;
	auto& manager = ConnectionManager::getInstance();
	auto first = manager.createConnection(io, {});
	auto second = manager.createConnection(io, {});
	CHECK(first && second);
	auto releasedByDispatcher = std::make_shared<ReleaseCountingProtocol>(first);
	auto pendingAtShutdown = std::make_shared<ReleaseCountingProtocol>(second);
	ConnectionTestAccess::setProtocol(*first, releasedByDispatcher);
	ConnectionTestAccess::setProtocol(*second, pendingAtShutdown);

	g_dispatcher.start();
	first->close();
	io.run();
	g_reactor.runOnce();
	CHECK(releasedByDispatcher->releaseCount == 1);

	second->close();
	second->close(Connection::FORCE_CLOSE);
	io.restart();
	io.run();
	CHECK(g_reactor.hasPendingTasks());
	CHECK(pendingAtShutdown->releaseCount == 0);
	g_dispatcher.shutdown();
	manager.closeAll();
	g_reactor.drain();
	manager.closeAll();

	CHECK(releasedByDispatcher->releaseCount == 1);
	CHECK(pendingAtShutdown->releaseCount == 1);
	CHECK(manager.getConnectionCount() == 0);
}

TFS_TEST_MAIN()

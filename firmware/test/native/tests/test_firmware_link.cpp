#include "doctest.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "core_os/clock.hpp"
#include "drivelink/link.hpp"
#include "drivelink/protocol/framing.hpp"
#include "drivelink/protocol/scanner.hpp"
#include "drivelink/protocol/time_codec.hpp"

namespace {

namespace link = drivelink::link;
namespace protocol = drivelink::protocol;
using namespace std::chrono_literals;
constexpr size_t kPayloadLimit = 128;
constexpr uint8_t kCommand = 0x01;
constexpr uint8_t kResponse = 0x40;

std::vector<uint8_t> encode(uint8_t type, std::span<const uint8_t> payload)
{
    std::vector<uint8_t> frame(protocol::frameSize(payload.size()));
    REQUIRE(protocol::encodeFrame(frame.data(), frame.size(), type, payload.data(), payload.size()) == frame.size());
    return frame;
}

struct Write {
    std::vector<uint8_t> bytes;
    uint64_t time_us;
};

class FakeTransport final : public link::ByteTransport {
public:
    explicit FakeTransport(bool* destroyed = nullptr) : m_destroyed(destroyed) {}
    ~FakeTransport() override
    {
        if (m_destroyed != nullptr) {
            *m_destroyed = true;
        }
    }

    void feed(std::span<const uint8_t> bytes, link::ReceiveEvent event = link::ReceiveEvent::Wake)
    {
        std::lock_guard lock(m_mutex);
        m_input.insert(m_input.end(), bytes.begin(), bytes.end());
        m_events.push_back(event);
        m_changed.notify_all();
    }

    link::ReceiveEvent waitForReceive(uint32_t timeout_ms) override
    {
        std::unique_lock lock(m_mutex);
        if (!m_changed.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this] { return !m_events.empty(); })) {
            return link::ReceiveEvent::Wake;
        }
        const auto event = m_events.front();
        m_events.pop_front();
        return event;
    }

    link::Connection connection() const override { return m_connection.load(); }

    void reconnect()
    {
        std::lock_guard lock(m_mutex);
        ++m_connection;
        m_input.clear();
        m_events.push_back(link::ReceiveEvent::Wake);
        m_changed.notify_all();
    }

    bool waitForInputDrain()
    {
        std::unique_lock lock(m_mutex);
        return m_changed.wait_for(lock, 1s, [this] { return m_input.empty(); });
    }

    size_t read(std::span<uint8_t> out) override { return readFor(connection(), out); }

    size_t readFor(link::Connection token, std::span<uint8_t> out) override
    {
        std::lock_guard lock(m_mutex);
        if (token != connection()) {
            return 0;
        }
        const auto count = std::min(out.size(), m_input.size());
        for (size_t i = 0; i < count; ++i) {
            out[i] = m_input.front();
            m_input.pop_front();
        }
        m_changed.notify_all();
        return count;
    }

    bool write(std::span<const uint8_t> bytes) override { return writeFor(connection(), bytes); }

    bool writeFor(link::Connection token, std::span<const uint8_t> bytes) override
    {
        const auto handoff = static_cast<uint64_t>(core_os::nowUs());
        std::unique_lock lock(m_mutex);
        ++m_started;
        m_changed.notify_all();
        if (!m_changed.wait_for(lock, 2s, [this] { return !m_hold_writes; })) {
            return false;
        }
        if (token != connection()) { return false; }
        m_writes.push_back({{bytes.begin(), bytes.end()}, handoff});
        m_changed.notify_all();
        return true;
    }

    link::Result drain(uint32_t) override
    {
        ++drain_calls;
        return drain_result;
    }

    void holdWrites(bool hold)
    {
        std::lock_guard lock(m_mutex);
        m_hold_writes = hold;
        m_changed.notify_all();
    }

    bool waitForWrite()
    {
        std::unique_lock lock(m_mutex);
        return m_changed.wait_for(lock, 1s, [this] { return m_started != 0; });
    }

    std::vector<Write> writes(size_t count)
    {
        std::unique_lock lock(m_mutex);
        (void)m_changed.wait_for(lock, 1s, [this, count] { return m_writes.size() >= count; });
        return m_writes;
    }

    unsigned drain_calls = 0;
    link::Result drain_result = link::Result::Ok;

private:
    bool* m_destroyed;
    std::atomic<link::Connection> m_connection{0};
    std::mutex m_mutex;
    std::condition_variable m_changed;
    std::deque<uint8_t> m_input;
    std::deque<link::ReceiveEvent> m_events;
    std::vector<Write> m_writes;
    size_t m_started = 0;
    bool m_hold_writes = false;
};

constexpr link::Config kConfig{kPayloadLimit, 2, 2, {"test_rx", 4096, 5}, {"test_tx", 4096, 5}};

struct Rig {
    std::unique_ptr<FakeTransport> transport = std::make_unique<FakeTransport>();
    FakeTransport& io = *transport;
    link::Link comm{std::move(transport), kConfig};
};

} // namespace

TEST_CASE("Firmware link recovers a frame behind a stale prefix and retains driver error counts")
{
    Rig rig;
    REQUIRE(rig.comm.isValid());
    const std::array<uint8_t, 64> incomplete{};
    auto input = encode(kCommand, incomplete);
    input.resize(protocol::frameSize(1));
    const std::array<uint8_t, 2> payload{7, 19};
    const auto good = encode(kCommand + 1, payload);
    input.insert(input.end(), good.begin(), good.end());

    rig.io.feed(input, link::ReceiveEvent::Overflow);
    link::FrameBuffer<kPayloadLimit> rx{};
    REQUIRE(rig.comm.receive(rx, 1000) == link::Result::Ok);
    CHECK(rx.header.msg_type == kCommand + 1);
    CHECK(rx.header.len == payload.size());
    CHECK(std::ranges::equal(std::span(rx.payload).first(payload.size()), payload));
    CHECK(rig.comm.getErrorCounters().timeouts == 1);
    CHECK(rig.comm.getErrorCounters().overflows == 1);
    CHECK(rig.comm.receive(rx, 0) == link::Result::Timeout);
}

TEST_CASE("Firmware link fences external callback reset and allows self-removal")
{
    Rig rig;
    REQUIRE(rig.comm.isValid());
    link::CallbackRegistration registration;
    std::promise<void> entered;
    auto callback_entered = entered.get_future();
    std::promise<void> release;
    auto can_return = release.get_future();
    REQUIRE(rig.comm.registerCallback(kCommand, [&](const link::RxFrame&) {
        entered.set_value();
        (void)can_return.wait_for(1s);
    }, registration) == link::Result::Ok);
    const auto incoming = encode(kCommand, {});
    rig.io.feed(incoming);
    REQUIRE(callback_entered.wait_for(1s) == std::future_status::ready);
    std::promise<void> resetting;
    auto reset_started = resetting.get_future();
    auto unset = std::async(std::launch::async, [&] {
        resetting.set_value();
        registration.reset();
    });
    REQUIRE(reset_started.wait_for(1s) == std::future_status::ready);
    CHECK(unset.wait_for(25ms) == std::future_status::timeout);
    release.set_value();
    REQUIRE(unset.wait_for(1s) == std::future_status::ready);

    std::promise<void> removed;
    auto removal = removed.get_future();
    REQUIRE(rig.comm.registerCallback(kCommand, [&](const link::RxFrame&) {
        registration.reset();
        removed.set_value();
    }, registration) == link::Result::Ok);
    rig.io.feed(incoming);
    REQUIRE(removal.wait_for(1s) == std::future_status::ready);
    rig.io.feed(incoming);
    link::FrameBuffer<kPayloadLimit> rx{};
    REQUIRE(rig.comm.receive(rx, 1000) == link::Result::Ok);
    CHECK(rx.header.msg_type == kCommand);
}

TEST_CASE("Firmware link preserves command priority, stamps at the write and waits for in-flight commands")
{
    Rig rig;
    REQUIRE(rig.comm.isValid());
    REQUIRE(rig.comm.openStream(protocol::kStreamMin, 1) == link::Result::Ok);
    rig.io.holdWrites(true);
    REQUIRE(rig.comm.sendCommand(kResponse, nullptr, 0) == link::Result::Ok);
    REQUIRE(rig.io.waitForWrite());

    CHECK(rig.comm.waitTxIdle(10) == link::Result::Timeout);
    CHECK(rig.io.drain_calls == 0);
    std::array<uint8_t, protocol::time_wire::kResponseBytes> reply{};
    REQUIRE(protocol::time_wire::response(reply.data(), reply.size(), {42, 123, 0}) == reply.size());
    REQUIRE(rig.comm.sendCommand(protocol::defs::msg::kTimeResponse, reply.data(), reply.size(), true) == link::Result::Ok);
    CHECK(rig.comm.sendCommand(kResponse, nullptr, 0) == link::Result::NoMemory);
    uint8_t sample = 1;
    REQUIRE(rig.comm.sendData(protocol::kStreamMin, &sample, 1) == link::Result::Ok);
    sample = 2;
    REQUIRE(rig.comm.sendData(protocol::kStreamMin, &sample, 1) == link::Result::Ok);
    const auto unblocked_at = static_cast<uint64_t>(core_os::nowUs());
    rig.io.holdWrites(false);

    const auto written = rig.io.writes(3);
    REQUIRE(written.size() == 3);
    CHECK(written[0].bytes == encode(kResponse, {}));
    CHECK(written[2].bytes == encode(protocol::kStreamMin, {&sample, 1}));
    protocol::Scanner scanner(kPayloadLimit);
    const auto& stamp = written[1];
    size_t bytes_available = 0;
    auto* receive_buffer = scanner.writable(bytes_available);
    REQUIRE(bytes_available >= stamp.bytes.size());
    std::copy(stamp.bytes.begin(), stamp.bytes.end(), receive_buffer);
    scanner.commit(stamp.bytes.size());
    protocol::Scanner::Frame decoded;
    REQUIRE(scanner.next(decoded));
    CHECK(decoded.msg_type == protocol::defs::msg::kTimeResponse);
    protocol::time_wire::Response time;
    REQUIRE(protocol::time_wire::decodeResponse(decoded.payload, decoded.len, time));
    CHECK(time.id == 42);
    CHECK(time.rx_us == 123);
    CHECK(time.tx_us >= unblocked_at);
    CHECK(time.tx_us <= stamp.time_us);

    rig.io.drain_result = link::Result::Timeout;
    CHECK(rig.comm.waitTxIdle(1000) == link::Result::Timeout);
    CHECK(rig.io.drain_calls == 1);
}

TEST_CASE("Firmware link releases its transport if TX worker startup fails")
{
    bool destroyed = false;
    auto config = kConfig;
    config.tx.stack_bytes = 0;
    link::Link comm(std::make_unique<FakeTransport>(&destroyed), config);
    CHECK_FALSE(comm.isValid());
    CHECK(destroyed);
}

TEST_CASE("Firmware link rejects old partial frames, replies and streams after reconnect")
{
    Rig rig;
    REQUIRE(rig.comm.isValid());
    const std::array<uint8_t, 1> old_payload{9};
    const auto incoming = encode(kCommand, old_payload);
    const auto stream = protocol::kStreamMin;
    REQUIRE(rig.comm.openStream(stream, 1) == link::Result::Ok);
    rig.io.holdWrites(true);
    REQUIRE(rig.comm.sendCommand(kResponse, old_payload.data(), 1) == link::Result::Ok);
    REQUIRE(rig.io.waitForWrite());
    REQUIRE(rig.comm.sendCommand(kResponse, old_payload.data(), 1) == link::Result::Ok);
    REQUIRE(rig.comm.sendData(stream, old_payload.data(), 1) == link::Result::Ok);

    const auto old_connection = rig.io.connection();
    // A complete frame confirms RX has consumed data from this connection.
    rig.io.feed(incoming);
    link::FrameBuffer<kPayloadLimit> rx{};
    REQUIRE(rig.comm.receive(rx, 1000) == link::Result::Ok);
    rig.io.feed(std::span(incoming).first(incoming.size() - 1));
    REQUIRE(rig.io.waitForInputDrain());
    rig.io.reconnect();
    rig.io.feed(std::span(incoming).last(1));
    const std::array<uint8_t, 1> new_payload{12};
    rig.io.feed(encode(kCommand, new_payload));
    REQUIRE(rig.comm.receive(rx, 1000) == link::Result::Ok);
    CHECK(rx.header.connection != old_connection);
    CHECK(rx.payload[0] == new_payload[0]);
    CHECK(rig.comm.sendCommand(kResponse, old_payload.data(), 1, false, old_connection) == link::Result::Io);

    rig.io.holdWrites(false);
    REQUIRE(rig.comm.waitTxIdle(1000) == link::Result::Ok);
    REQUIRE(rig.comm.sendCommand(kResponse, new_payload.data(), 1) == link::Result::Ok);
    const auto writes = rig.io.writes(1);
    REQUIRE(writes.size() == 1);
    CHECK(writes[0].bytes == encode(kResponse, new_payload));
}

TEST_CASE("Firmware time responder keeps the production codec and malformed-request behavior")
{
    Rig rig;
    link::CallbackRegistration registration;
    REQUIRE(link::registerTimeResponder(rig.comm, registration, nullptr) == link::Result::Ok);
    const std::array<uint8_t, 2> malformed{1, 0};
    const std::array<uint8_t, 3> request{1, 0x32, 0x71};
    rig.io.feed(encode(protocol::defs::msg::kTimeRequest, malformed));
    rig.io.feed(encode(protocol::defs::msg::kTimeRequest, request));
    const auto writes = rig.io.writes(1);
    REQUIRE(writes.size() == 1);
    protocol::Scanner scanner(kPayloadLimit);
    size_t space = 0;
    auto* dest = scanner.writable(space);
    REQUIRE(space >= writes[0].bytes.size());
    std::copy(writes[0].bytes.begin(), writes[0].bytes.end(), dest);
    scanner.commit(writes[0].bytes.size());
    protocol::Scanner::Frame frame;
    REQUIRE(scanner.next(frame));
    CHECK(frame.msg_type == protocol::defs::msg::kTimeResponse);
    protocol::time_wire::Response reply;
    REQUIRE(protocol::time_wire::decodeResponse(frame.payload, frame.len, reply));
    CHECK(reply.id == 0x7132);
    CHECK(reply.rx_us <= reply.tx_us);
}

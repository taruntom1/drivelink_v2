#include "doctest.h"

#include "core/core.hpp"
#include "core/group_service.hpp"
#include "core/persistence.hpp"
#include "core_os/clock.hpp"
#include "core_os/native_boot.hpp"
#include "core_os/native_diag.hpp"
#include "core_os/native_task.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "drivelink/protocol/gen/type_receiver_flysky.hpp"
#include "drivelink/protocol/wire_codec.hpp"
#include "mod_flysky_receiver/module.hpp"
#include "mod_flysky_receiver/receiver.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <limits>
#include <numeric>
#include <span>
#include <thread>
#include <utility>

using namespace mod_flysky_receiver;

namespace {

using Frame = std::array<uint8_t, 32>;

// Reference frame from IBusBM's documented channel packet example.
constexpr Frame kReferenceFrame{
    0x20, 0x40, 0xdb, 0x05, 0xdc, 0x05, 0x54, 0x05, 0xdc, 0x05, 0xe8, 0x03,
    0xd0, 0x07, 0xd2, 0x05, 0xe8, 0x03, 0xdc, 0x05, 0xdc, 0x05, 0xdc, 0x05,
    0xdc, 0x05, 0xdc, 0x05, 0xdc, 0x05, 0xda, 0xf3,
};
constexpr RawChannels kReferenceChannels{1499, 1500, 1364, 1500, 1000, 2000, 1490, 1000, 1500, 1500};
constexpr RawChannels kDistinctChannels{999, 1000, 1250, 1500, 1750, 2000, 2001, 0, 4095, 1501};

Frame makeFrame(const RawChannels &channels, uint8_t length = 0x20, uint8_t command = 0x40)
{
    Frame frame{};
    drivelink::protocol::wire::Writer writer(frame.data(), frame.size());
    writer.appendU8(length);
    writer.appendU8(command);
    for (const auto channel : channels) {
        writer.appendU16Le(channel);
    }
    for (size_t i = 0; i < 4; ++i) {
        writer.appendU16Le(1500);
    }
    const auto sum = std::accumulate(frame.begin(), frame.end() - 2, 0U);
    writer.appendU16Le(static_cast<uint16_t>(0xffff - sum));
    return frame;
}

} // namespace

TEST_CASE("FlySky receiver decodes the reference frame across every split point")
{
    const std::span frame{kReferenceFrame};
    for (size_t split = 0; split < frame.size(); ++split) {
        CAPTURE(split);
        Receiver receiver;
        CHECK_FALSE(receiver.ingest(frame.first(split), 100));
        CHECK_FALSE(receiver.sample().has_value());
        REQUIRE(receiver.ingest(frame.subspan(split), 200));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == kReferenceChannels);
        CHECK(receiver.sample()->received_us == 200);
    }
}

TEST_CASE("FlySky receiver handles noise and back-to-back frames with a header in the payload")
{
    RawChannels slots = kDistinctChannels;
    slots[2] = 0x4020;
    RawChannels expected = kDistinctChannels;
    expected[2] = 0x0020;
    const auto first = makeFrame(slots);
    const auto second = makeFrame(kDistinctChannels);

    Decoder decoder;
    RawChannels decoded{};
    for (const auto noise : {0x40, 0x19, 0x20, 0x21, 0x20}) {
        CHECK_FALSE(decoder.push(static_cast<uint8_t>(noise), decoded));
    }
    for (const auto *frame : {&first, &second}) {
        for (size_t i = 0; i < frame->size() - 1; ++i) {
            CHECK_FALSE(decoder.push((*frame)[i], decoded));
        }
        REQUIRE(decoder.push(frame->back(), decoded));
        CHECK(decoded == (frame == &first ? expected : kDistinctChannels));
    }

    std::array<uint8_t, 64> stream{};
    std::copy(first.begin(), first.end(), stream.begin());
    std::copy(second.begin(), second.end(), stream.begin() + first.size());
    Receiver receiver;
    REQUIRE(receiver.ingest(stream, 100));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->received_us == 100);
}

TEST_CASE("FlySky receiver rejects bad length, command and checksum without touching the sample")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(kReferenceFrame, 500));
    REQUIRE(receiver.sample().has_value());
    const auto original = *receiver.sample();

    const auto bad_length = makeFrame(kDistinctChannels, 0x1f);
    const auto bad_command = makeFrame(kDistinctChannels, 0x20, 0x41);
    auto bad_checksum = makeFrame(kDistinctChannels);
    bad_checksum[24] ^= 0x01; // A slot outside the ten published channels.
    const std::array invalid_frames{bad_length, bad_command, bad_checksum};
    for (const auto &frame : invalid_frames) {
        CHECK_FALSE(receiver.ingest(frame, 600));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == original.raw);
        CHECK(receiver.sample()->normalized == original.normalized);
        CHECK(receiver.sample()->received_us == original.received_us);
    }
    CHECK(receiver.ageUs(700) == 200U);
}

TEST_CASE("FlySky receiver recovers a valid header inside a truncated candidate")
{
    const auto valid = makeFrame(kDistinctChannels);
    for (const size_t prefix_size : {2U, 12U, 31U}) {
        CAPTURE(prefix_size);
        Receiver receiver;
        CHECK_FALSE(receiver.ingest(std::span{kReferenceFrame}.first(prefix_size), 100));
        CHECK_FALSE(receiver.sample().has_value());
        REQUIRE(receiver.ingest(valid, 200));
        REQUIRE(receiver.sample().has_value());
        CHECK(receiver.sample()->raw == kDistinctChannels);
        CHECK(receiver.sample()->received_us == 200);
    }
}

TEST_CASE("FlySky receiver reset discards a partial frame and preserves the retained sample")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(kReferenceFrame, 100));
    const auto next = makeFrame(kDistinctChannels);
    const std::span frame{next};

    CHECK_FALSE(receiver.ingest(frame.first(12), 200));
    receiver.resetDecoder();
    CHECK_FALSE(receiver.ingest(frame.subspan(12), 300));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kReferenceChannels);
    CHECK(receiver.sample()->received_us == 100);
    REQUIRE(receiver.ingest(next, 400));
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->received_us == 400);
}

TEST_CASE("FlySky receiver scales and clamps channels without changing their raw values")
{
    Receiver receiver;
    REQUIRE(receiver.ingest(makeFrame(kDistinctChannels), 100));
    REQUIRE(receiver.sample().has_value());
    CHECK(receiver.sample()->raw == kDistinctChannels);
    const auto &normalized = receiver.sample()->normalized;
    const std::array<float, kChannelCount> expected{-1, -1, -0.5f, 0, 0.5f, 1, 1, -1, 1, 0.002f};
    for (size_t i = 0; i < kChannelCount; ++i) {
        CAPTURE(i);
        CHECK(normalized[i] == doctest::Approx(expected[i]));
    }
}

TEST_CASE("FlySky receiver applies valid asymmetric edits to the next frame on one channel")
{
    Receiver receiver;
    RawChannels channels{};
    channels.fill(1500);
    channels[0] = 1300;
    channels[1] = 1300;
    REQUIRE(receiver.ingest(makeFrame(channels), 100));
    const auto original = *receiver.sample();

    REQUIRE(receiver.setCalibration(0, {1200, 1400, 2000}));
    CHECK_FALSE(receiver.setCalibration(0, {1400, 1400, 2000}));
    CHECK_FALSE(receiver.setCalibration(0, {1200, 1400, 1400}));
    CHECK_FALSE(receiver.setCalibration(0, {1600, 1400, 1200}));
    CHECK_FALSE(receiver.setCalibration(kChannelCount, {1200, 1400, 2000}));
    CHECK(receiver.sample()->normalized == original.normalized);
    CHECK(receiver.sample()->received_us == original.received_us);

    REQUIRE(receiver.ingest(makeFrame(channels), 200));
    CHECK(receiver.sample()->normalized[0] == doctest::Approx(-0.5f));
    CHECK(receiver.sample()->normalized[1] == doctest::Approx(-0.4f));
    channels[0] = 1700;
    REQUIRE(receiver.ingest(makeFrame(channels), 300));
    CHECK(receiver.sample()->normalized[0] == doctest::Approx(0.5f));
    CHECK(receiver.sample()->normalized[1] == doctest::Approx(-0.4f));
}

TEST_CASE("FlySky receiver uses exact timeout, retains stale values and recovers")
{
    Receiver receiver;
    CHECK(receiver.freshness(0) == Freshness::Waiting);
    CHECK_FALSE(receiver.sample().has_value());
    CHECK_FALSE(receiver.ageUs(0).has_value());
    REQUIRE(receiver.ingest(kReferenceFrame, 0));
    const auto original = *receiver.sample();

    CHECK(receiver.ageUs(0) == 0U);
    CHECK(receiver.freshness(99'999) == Freshness::Fresh);
    CHECK(receiver.freshness(100'000) == Freshness::Stale);
    CHECK(receiver.ageUs(100'000) == 100'000U);
    receiver.setTimeoutUs(200'000);
    CHECK(receiver.freshness(100'000) == Freshness::Fresh);
    receiver.setTimeoutUs(50'000);
    CHECK(receiver.freshness(100'001) == Freshness::Stale);
    CHECK(receiver.ageUs(100'001) == 100'001U);
    CHECK(receiver.sample()->raw == original.raw);
    CHECK(receiver.sample()->normalized == original.normalized);
    CHECK(receiver.sample()->received_us == original.received_us);

    REQUIRE(receiver.ingest(makeFrame(kDistinctChannels), 100'002));
    CHECK(receiver.freshness(100'002) == Freshness::Fresh);
    CHECK(receiver.ageUs(100'002) == 0U);
    CHECK(receiver.sample()->received_us == 100'002);
    CHECK(receiver.sample()->raw == kDistinctChannels);
    CHECK(receiver.sample()->normalized[0] == -1.0f);
    CHECK(receiver.sample()->normalized[4] == 0.5f);
}

namespace {
namespace defs = drivelink::protocol::defs;
namespace d = drivelink::protocol::defs::receiver_flysky;
namespace codes = drivelink::protocol::defs::diag::codes::receiver_flysky;

struct FakeUart {
    std::span<const uint8_t> incoming;
    size_t opens = 0;
    size_t closes = 0;
    uint8_t reserved_port = 0;
    uint8_t installed_port = 255;
    uint8_t pin = 255;
    bool fail_after_open = false;
    bool lost = false;
};
FakeUart uart;

class FakeSource final : public ByteSource {
public:
    explicit FakeSource(uint8_t pin) { uart.pin = pin; ++uart.opens; }
    ~FakeSource() override { uart.pin = 255; ++uart.closes; }

    ReadResult read(std::span<uint8_t> bytes) override
    {
        const auto incoming = std::exchange(uart.incoming, {});
        REQUIRE(incoming.size() <= bytes.size());
        std::ranges::copy(incoming, bytes.begin());
        return {incoming.size(), std::exchange(uart.lost, false)};
    }
};

struct ModuleFixture {
    static constexpr uint8_t kSensor = core::kFactorySensorLoop;
    core_os::KvStore store;
    std::unique_ptr<core::Core> device;

    ModuleFixture()
    {
        uart = {};
        core_os::native::resetBootInfo();
        core_os::native::resetRecordedDiag();
        core_os::native::setManualScheduling(true);
    }

    ~ModuleFixture()
    {
        device.reset();
        core_os::native::setManualScheduling(false);
    }

    void start(std::initializer_list<core::persist::StoredInstance> receivers)
    {
        std::vector<core::persist::StoredInstance> layout{
            {defs::kLoopTypeId, 0, core::kNoLoop, "control", {{defs::loop::kRealtime, 1}}},
            {defs::kLoopTypeId, kSensor, core::kNoLoop, "sensor", {}},
        };
        layout.insert(layout.end(), receivers.begin(), receivers.end());
        REQUIRE(core::persist::saveConfig(store, 1, layout, {}).ok());
        reboot();
    }

    void reboot()
    {
        device.reset();
        device = std::make_unique<core::Core>(core::CoreConfig{});
        const std::array types{&kType};
        REQUIRE(device->init(types).ok());
        REQUIRE(device->boot(core::prepareBoot(store)).ok());
        REQUIRE(device->start().ok());
    }

    void tick(std::span<const uint8_t> bytes = {})
    {
        uart.incoming = bytes;
        device->loop(kSensor).runTick(1);
    }

    void tickAt(int64_t now_us) { device->findRecord(d::kTypeId, 0)->object->tick({now_us, 0.01f, 1}); }

    uint32_t signal(uint16_t id)
    {
        const auto &record = *device->findRecord(d::kTypeId, 0);
        const size_t index = record.itemIndex(id);
        REQUIRE(index != core::detail::kNoItem);
        REQUIRE(record.bindings[index].bound);
        return core::loadValue(record.desc->items[index].type, record.bindings[index].ptr);
    }

    uint32_t param(uint16_t id)
    {
        const core::Ref ref{d::kTypeId, 0, id};
        uint32_t value = 0;
        REQUIRE(device->params().get({&ref, 1}, {&value, 1}).ok());
        return value;
    }

    template <typename Fn> core::Status configure(Fn fn)
    {
        core::Status status;
        std::atomic<bool> done{false};
        std::thread config([&] {
            status = fn();
            done.store(true, std::memory_order_release);
        });
        while (!done.load(std::memory_order_acquire)) {
            tick();
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        config.join();
        return status;
    }

    core::Status calibrate(uint8_t channel, int32_t minimum, int32_t center, int32_t maximum)
    {
        const core::ActionArgs in{{channel, static_cast<uint32_t>(minimum), static_cast<uint32_t>(center),
                                   static_cast<uint32_t>(maximum)}};
        core::ActionOut out;
        return configure([&] { return device->runAction({d::kTypeId, 0, d::kCalibrationSet}, in, out); });
    }
};

core::persist::StoredInstance receiver(uint8_t instance, uint8_t pin, uint8_t port = 1,
                                       uint8_t loop = ModuleFixture::kSensor)
{
    core::persist::StoredInstance entry{d::kTypeId, instance, loop, "receiver0",
                                     {{d::kUartRxPin, pin}, {d::kUartPort, port}}};
    entry.label[8] += static_cast<char>(instance);
    return entry;
}
} // namespace

std::unique_ptr<ByteSource> mod_flysky_receiver::openByteSource(uint8_t port, uint8_t pin, core_os::Err &err)
{
    if (port == uart.reserved_port || port == uart.installed_port) {
        err = -2;
        return nullptr;
    }
    auto source = std::make_unique<FakeSource>(pin);
    if (std::exchange(uart.fail_after_open, false)) {
        err = -3;
        return nullptr;
    }
    return source;
}

TEST_CASE("FlySky module enforces placement, GPIO policy and ownership")
{
    ModuleFixture f;
    auto expected = core::InstanceState::Failed;
    uint32_t expected_stage = 0;
    SUBCASE("real-time loop") {
        expected = core::InstanceState::Invalid;
        f.start({receiver(0, 8, 1, 0)});
    }
    SUBCASE("forbidden RX GPIO") {
        expected = core::InstanceState::Invalid;
        f.start({receiver(0, 43)});
    }
    SUBCASE("missing RX GPIO") {
        expected_stage = 1;
        f.start({receiver(0, defs::kNoGpio)});
    }
    SUBCASE("reserved UART") {
        expected_stage = 3;
        f.start({receiver(0, 8, 0)});
    }
    SUBCASE("installed UART") {
        expected_stage = 3;
        uart.installed_port = 2;
        f.start({receiver(0, 8, 2)});
    }
    REQUIRE(f.device->findRecord(d::kTypeId, 0));
    CHECK(f.device->findRecord(d::kTypeId, 0)->state == expected);
    CHECK(uart.opens == 0);
    if (expected_stage != 0) {
        const auto reports = core_os::native::recordedReports();
        REQUIRE_FALSE(reports.empty());
        CHECK(reports.back().code.source == codes::kInitFailed.source);
        CHECK(reports.back().code.code == codes::kInitFailed.code);
        CHECK(reports.back().arg0 == expected_stage);
    }
}

TEST_CASE("FlySky second receiver cannot open another UART or share the RX pin")
{
    ModuleFixture f;
    SUBCASE("different UART and RX pin") {
        f.start({receiver(0, 8), receiver(1, 9, 2)});
        CHECK(f.device->findRecord(d::kTypeId, 1)->state == core::InstanceState::Failed);
        const auto reports = core_os::native::recordedReports();
        REQUIRE_FALSE(reports.empty());
        CHECK(reports.back().code.source == codes::kInitFailed.source);
        CHECK(reports.back().code.code == codes::kInitFailed.code);
        CHECK(reports.back().instance == 1);
        CHECK(reports.back().arg0 == 2);
    }
    SUBCASE("different UART and same RX pin") {
        f.start({receiver(0, 8), receiver(1, 8, 2)});
        CHECK(f.device->findRecord(d::kTypeId, 1)->state == core::InstanceState::Invalid);
    }
    CHECK(f.device->findRecord(d::kTypeId, 0)->state == core::InstanceState::Running);
    CHECK(uart.opens == 1);
}

TEST_CASE("FlySky module releases the claim after partial setup failure and teardown")
{
    ModuleFixture f;
    uart.fail_after_open = true;
    f.start({receiver(0, 8), receiver(1, 9, 2)});
    REQUIRE(f.device->findRecord(d::kTypeId, 0)->state == core::InstanceState::Failed);
    REQUIRE(f.device->findRecord(d::kTypeId, 1)->state == core::InstanceState::Running);
    CHECK(uart.opens == 2);
    CHECK(uart.closes == 1);
    CHECK(uart.pin == 9);
    f.device.reset();
    CHECK(uart.closes == 2);
    CHECK(uart.pin == 255);
    f.reboot();
    CHECK(f.device->findRecord(d::kTypeId, 0)->state == core::InstanceState::Running);
    CHECK(uart.pin == 8);
}

TEST_CASE("FlySky module publishes one coherent group and keeps the sample across RX loss")
{
    ModuleFixture f;
    f.start({receiver(0, 8)});
    REQUIRE(f.device->findRecord(d::kTypeId, 0)->state == core::InstanceState::Running);
    CHECK(f.signal(d::kSamplePresent) == 0);
    CHECK(f.signal(d::kSampleFresh) == 0);
    CHECK(f.signal(d::kSampleAgeUs) == core::kInvalidAgeUs);

    const auto sub = core::GroupKind::Subscription;
    std::vector<core::Ref> refs;
    for (const auto &item : d::kItems) {
        if (item.kind == defs::ItemKind::Signal) { refs.push_back({d::kTypeId, 0, item.id}); }
    }
    REQUIRE(refs.size() == 23);
    REQUIRE(f.device->groups().stageConfig(sub, 0, f.kSensor, 1, refs).ok());
    f.tick();
    REQUIRE(f.device->groups().complete(sub, 0, 0).ok());

    const auto distinct = makeFrame(kDistinctChannels);
    std::array<uint8_t, 64> both{};
    std::ranges::copy(kReferenceFrame, both.begin());
    std::ranges::copy(distinct, both.begin() + kReferenceFrame.size());
    f.tick(both);
    const int64_t after_sample = core_os::nowUs();
    std::array<uint8_t, core::kGroupStreamBytes> stream{};
    const size_t count = f.device->groups().takeStream(0, stream);
    REQUIRE(count == core::kGroupStreamPrefix + 4 * refs.size());
    drivelink::protocol::wire::Reader reading(stream.data(), count);
    reading.skip(core::kGroupStreamPrefix);
    const std::array<float, kChannelCount> norm{-1.0f, -1.0f, -0.5f, 0.0f, 0.5f, 1.0f, 1.0f, -1.0f, 1.0f, 0.002f};
    for (size_t i = 0; i < kChannelCount; ++i) {
        CHECK(reading.readU32Le() == kDistinctChannels[i]);
        CHECK(defs::f32FromBits(reading.readU32Le()) == doctest::Approx(norm[i]));
    }
    CHECK(reading.readU32Le() == 1);
    CHECK(reading.readU32Le() == 1);
    CHECK(reading.readU32Le() == 0);
    CHECK(reading.done());

    const std::span next{kReferenceFrame};
    f.tick(next.first(12));
    uart.lost = true;
    f.tick(next.subspan(12));
    f.tick(next.subspan(12));
    CHECK(core_os::native::counterTotal(codes::kRxLost, 0) == 1);
    CHECK(f.signal(d::kCh1Raw) == kDistinctChannels[0]);
    auto bad_checksum = kReferenceFrame;
    bad_checksum.back() ^= 1;
    f.tick(bad_checksum);
    CHECK(f.signal(d::kCh1Raw) == kDistinctChannels[0]);
    // The synthetic tick supplies the expiry time without a wall-clock wait.
    f.tickAt(after_sample + 100'000);
    CHECK(f.signal(d::kSamplePresent) == 1);
    CHECK(f.signal(d::kSampleFresh) == 0);
    CHECK(f.signal(d::kSampleAgeUs) >= 100'000);
    CHECK(f.signal(d::kCh1Raw) == kDistinctChannels[0]);
    f.tick(kReferenceFrame);
    CHECK(f.signal(d::kSampleFresh) == 1);
    CHECK(f.signal(d::kSampleAgeUs) == 0);
    CHECK(f.signal(d::kCh1Raw) == kReferenceChannels[0]);
}

TEST_CASE("FlySky module validates paused calibration atomically and restores saved settings")
{
    ModuleFixture f;
    f.start({receiver(0, 8)});
    REQUIRE(f.device->findRecord(d::kTypeId, 0)->state == core::InstanceState::Running);
    REQUIRE(f.calibrate(1, 1200, 1400, 2000).ok());
    CHECK_FALSE(f.calibrate(1, 1250, 1250, 2000).ok());
    CHECK_FALSE(f.calibrate(11, 1200, 1400, 2000).ok());
    CHECK_FALSE(f.calibrate(1, std::numeric_limits<int32_t>::min(), 1300, 2000).ok());
    CHECK_FALSE(f.calibrate(1, 1200, 1300, 5500).ok());
    CHECK(f.param(d::kCh1Center) == 1400);
    CHECK(f.param(d::kCh1BelowCenter) == 200);
    CHECK(f.param(d::kCh1AboveCenter) == 600);
    CHECK(f.param(d::kCh2Center) == 1500);

    const core::SetEntry timeout{{d::kTypeId, 0, d::kTimeoutMs}, 50};
    uint32_t applied = 0;
    REQUIRE(f.configure([&] { return f.device->params().set({&timeout, 1}, {&applied, 1}); }).ok());
    REQUIRE(f.device->save().ok());
    f.reboot();
    CHECK(f.param(d::kTimeoutMs) == 50);
    CHECK(f.param(d::kCh1Center) == 1400);
    CHECK(f.param(d::kCh1BelowCenter) == 200);
    CHECK(f.param(d::kCh1AboveCenter) == 600);
    RawChannels channels{};
    channels.fill(1300);
    const auto frame = makeFrame(channels);
    f.tick(frame);
    const auto after_sample = core_os::nowUs();
    CHECK(defs::f32FromBits(f.signal(d::kCh1Normalized)) == doctest::Approx(-0.5f));
    CHECK(defs::f32FromBits(f.signal(d::kCh2Normalized)) == doctest::Approx(-0.4f));
    f.tickAt(after_sample + 50'000);
    CHECK(f.signal(d::kSampleFresh) == 0);
}

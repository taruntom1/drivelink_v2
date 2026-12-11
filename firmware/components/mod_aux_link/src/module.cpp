// The link.aux instance: binds the node's params and signals, runs the engine
// in its loop (poll at tick, exchanges at end of tick) and turns the engine's
// state and events into diag codes.

#include <cmath>
#include <memory>

#include "core/instance.hpp"
#include "core_os/boot_info.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_link_aux.hpp"
#include "mod_aux_link/engine.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_aux_link/reset_line.hpp"
#include "mod_bus/bus.hpp"

namespace mod_aux_link {
namespace {

namespace defs = drivelink::protocol::defs;
namespace d = defs::link_aux;
namespace codes = defs::diag::codes::link_aux;

// link_aux.InitFailed arg0 stages (documented in diag_codes.yaml).
constexpr uint32_t kStageBus = 1;
constexpr uint32_t kStageNodeId = 2;
constexpr uint32_t kStageReset = 3;

/// The AuxReset and ConfigRejectReason records: at most one per code per
/// second from the loop; the rest are counted (RecordsDropped).
constexpr int64_t kRecordIntervalUs = 1'000'000;

uint32_t fwVersionWord(const link::Hello &hello)
{
    const auto clamp = [](uint16_t v) { return v > 255U ? 255U : static_cast<uint32_t>(v); };
    return (clamp(hello.fw_major) << 16U) | (clamp(hello.fw_minor) << 8U) | clamp(hello.fw_patch);
}

class AuxLinkNode final : public core::Instance, public Node {
public:
    AuxLinkNode() = default;
    AuxLinkNode(const AuxLinkNode &) = delete;
    AuxLinkNode &operator=(const AuxLinkNode &) = delete;

    ~AuxLinkNode() override
    {
        // Never touches the bus: the core destroys instances in layout order,
        // so the bus may be gone already.
        m_alive->store(false, std::memory_order_seq_cst);
        clearLatched(m_down, codes::kLinkDown);
        clearLatched(m_lost, codes::kLinkLost);
        clearLatched(m_mismatch, codes::kVersionMismatch);
        clearLatched(m_board_mismatch, codes::kBoardMismatch);
        clearLatched(m_too_short, codes::kTimeoutTooShort);
    }

    bool start(core::InstanceContext &ctx) override
    {
        m_instance = ctx.instanceId();
        const bool bound = ctx.bindParam(d::kBus, &m_bus_ref) && ctx.bindParam(d::kNodeId, &m_node_id) &&
                           ctx.bindParam(d::kNrst, &m_nrst) && ctx.bindParam(d::kTimeoutMs, &m_timeout_ms) &&
                           ctx.bindSignal(d::kState, &m_state) && ctx.bindSignal(d::kGoodCycles, &m_good) &&
                           ctx.bindSignal(d::kLostCycles, &m_lost_cycles) &&
                           ctx.bindSignal(d::kReplyAgeUs, &m_reply_age) &&
                           ctx.bindSignal(d::kEffectiveTimeoutMs, &m_effective) &&
                           ctx.bindSignal(d::kLinkVersion, &m_link_version) &&
                           ctx.bindSignal(d::kFwVersion, &m_fw_version) && ctx.bindSignal(d::kBuildId, &m_build_id) &&
                           ctx.bindSignal(d::kMcu, &m_mcu) && ctx.bindSignal(d::kTransport, &m_transport) &&
                           ctx.bindSignal(d::kProgram, &m_program) &&
                           ctx.bindSignal(d::kResetCount, &m_reset_count) &&
                           ctx.bindSignal(d::kLastRefusal, &m_last_refusal) &&
                           ctx.bindSignal(d::kBoardId, &m_board_id) && ctx.bindSignal(d::kHwcapsHash, &m_hwcaps_hash);
        if (!bound) {
            return false;
        }
        core::Instance *ref = ctx.ref(d::kBus);
        auto *bus = ref != nullptr ? static_cast<mod_bus::Bus *>(ref->queryInterface(mod_bus::kBusInterface)) : nullptr;
        if (bus == nullptr) {
            ctx.fail(kStageBus, -1);
            return false;
        }
        if (!bus->attach(m_node_id)) {
            ctx.fail(kStageNodeId, -1);
            return false;
        }
        if (m_nrst != defs::kNoGpio) {
            core_os::Err err = core_os::kOk;
            m_reset = hw::openResetLine(m_nrst, err);
            if (!m_reset) {
                bus->detach(m_node_id);
                ctx.fail(kStageReset, err != core_os::kOk ? err : -1);
                return false;
            }
        }
        const core_os::FirmwareVersion version = core_os::firmwareVersion();
        m_engine = std::make_unique<AuxLinkEngine>(
            *bus, EngineConfig{m_node_id, version.major, version.minor, version.patch});
        ctx.wantEndTick();
        // A paused loop stops the frames, and every aux on it trips: refused
        // while armed (design §4.3).
        ctx.refusePauseWhileArmed();
        // Down until the link is cyclic.
        setLatched(m_down, true, codes::kLinkDown);
        publish(0);
        return true;
    }

    void tick(const core::TickContext &t) override
    {
        const uint32_t elapsed = t.elapsed != 0U ? t.elapsed : 1U;
        const auto period_us = static_cast<uint32_t>(std::lround(t.dt_s * 1e6F / static_cast<float>(elapsed)));
        m_engine->setTiming(period_us, m_timeout_ms);
        m_engine->poll(t.now_us);
        report(t.now_us);
        publish(t.now_us);
    }

    void endTick(const core::TickContext &t) override { m_engine->startExchange(t.now_us); }

    void onArmTransition(bool armed) override
    {
        m_armed = armed;
        m_engine->setArmed(armed);
        if (!armed) {
            // LinkLost clears once DriveLink has disarmed (design §6.3).
            clearLatched(m_lost, codes::kLinkLost);
        }
    }

    void *queryInterface(uint32_t id) override { return id == kNodeInterface ? static_cast<Node *>(this) : nullptr; }

    AuxLinkEngine &engine() override { return *m_engine; }
    std::shared_ptr<const std::atomic<bool>> lifetime() override { return m_alive; }

private:
    void setLatched(bool &active, bool want, const core_os::DiagCode &code)
    {
        if (want && !active) {
            core_os::raiseDiag(code, m_instance);
        } else if (!want && active) {
            core_os::clearDiag(code, m_instance);
        }
        active = want;
    }

    void clearLatched(bool &active, const core_os::DiagCode &code) { setLatched(active, false, code); }

    /// A record at most once per second per code; the rest only count.
    void record(const core_os::DiagCode &code, int64_t &last_us, uint32_t arg0, uint32_t arg1, int64_t now_us)
    {
        if (last_us != 0 && now_us - last_us < kRecordIntervalUs) {
            core_os::countDiag(codes::kRecordsDropped, 1U, m_instance);
            return;
        }
        last_us = now_us != 0 ? now_us : 1;
        core_os::reportDiag(code, core_os::kOk, arg0, arg1, m_instance);
    }

    void count(const core_os::DiagCode &code, uint32_t now, uint32_t &last)
    {
        if (now != last) {
            core_os::countDiag(code, now - last, m_instance);
            last = now;
        }
    }

    void report(int64_t now_us)
    {
        AuxLinkEngine &e = *m_engine;
        setLatched(m_down, e.state() != LinkState::Cyclic, codes::kLinkDown);
        setLatched(m_mismatch, e.versionMismatch(), codes::kVersionMismatch);
        setLatched(m_board_mismatch, e.boardMismatch(), codes::kBoardMismatch);
        setLatched(m_too_short, e.timeoutTooShort(), codes::kTimeoutTooShort);
        if (e.takeLinkLost() && m_armed) {
            setLatched(m_lost, true, codes::kLinkLost);
        }
        uint16_t old_session = 0;
        uint16_t new_session = 0;
        if (e.takeAuxReset(old_session, new_session)) {
            record(codes::kAuxReset, m_last_reset_record_us, old_session, new_session, now_us);
        }
        Refusal refusal;
        if (e.takeRefusal(refusal)) {
            record(codes::kConfigRejectReason, m_last_refusal_record_us, refusal.owner,
                   (static_cast<uint32_t>(refusal.kind) << 8U) | refusal.reason, now_us);
        }
        const EngineCounters &c = e.counters();
        count(codes::kReplyLate, c.reply_late, m_reported.reply_late);
        count(codes::kReplyCrcError, c.crc_errors, m_reported.crc_errors);
        count(codes::kReplyHeaderError, c.header_errors, m_reported.header_errors);
        count(codes::kReplyNodeIdError, c.node_id_errors, m_reported.node_id_errors);
        count(codes::kReplySeqError, c.seq_errors, m_reported.seq_errors);
        count(codes::kBusError, c.bus_errors, m_reported.bus_errors);
        count(codes::kRequestRetried, c.request_retries, m_reported.request_retries);
    }

    void publish(int64_t now_us)
    {
        const AuxLinkEngine &e = *m_engine;
        m_state = e.state();
        m_good = e.counters().good_cycles;
        m_lost_cycles = e.counters().lost_cycles;
        m_reply_age = e.replyAgeUs(now_us);
        m_effective = e.effectiveTimeoutMs();
        m_link_version = e.linkVersion();
        m_reset_count = e.resetCount();
        m_last_refusal = e.lastRefusal();
        if (e.helloValid()) {
            const link::Hello &hello = e.hello();
            m_fw_version = fwVersionWord(hello);
            m_build_id = hello.build_id;
            m_mcu = hello.mcu;
            m_transport = hello.transport;
            m_program = hello.program;
            m_board_id = hello.board_id;
            m_hwcaps_hash = hello.hwcaps_hash;
        }
    }

    // Params.
    uint32_t m_bus_ref = 0;
    uint8_t m_node_id = 0;
    uint8_t m_nrst = defs::kNoGpio;
    uint16_t m_timeout_ms = 0;

    // Signals.
    LinkState m_state = LinkState::Down;
    uint32_t m_good = 0;
    uint32_t m_lost_cycles = 0;
    uint32_t m_reply_age = 0;
    uint16_t m_effective = 0;
    uint8_t m_link_version = 0;
    uint32_t m_fw_version = 0;
    uint32_t m_build_id = 0;
    uint32_t m_hwcaps_hash = 0;
    uint16_t m_board_id = 0;
    link::McuKind m_mcu = static_cast<link::McuKind>(0);           // unknown
    link::Transport m_transport = static_cast<link::Transport>(0); // unknown
    link::Program m_program = static_cast<link::Program>(255);     // unknown
    uint32_t m_reset_count = 0;
    uint16_t m_last_refusal = 0;

    // State.
    uint8_t m_instance = 255;
    std::unique_ptr<hw::ResetLine> m_reset;
    std::unique_ptr<AuxLinkEngine> m_engine;
    /// False once destroyed: the aux backends check it (Node::lifetime()).
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    bool m_armed = false;
    bool m_down = false;
    bool m_lost = false;
    bool m_mismatch = false;
    bool m_board_mismatch = false;
    bool m_too_short = false;
    int64_t m_last_reset_record_us = 0;
    int64_t m_last_refusal_record_us = 0;
    EngineCounters m_reported;
};

core::Instance *make(const core::InstanceConfig &) { return new AuxLinkNode(); }

} // namespace

// Engine, node/lifetime, optional NRST, and a per-node I2C transfer/handle.
constexpr size_t kLinkRamBytes = 10U * 1024U + sizeof(link::CyclicState);
static_assert(sizeof(AuxLinkNode) + sizeof(AuxLinkEngine) + 768U <= kLinkRamBytes);
const core::ModuleType kAuxLinkType{d::kDesc, make, kLinkRamBytes};

} // namespace mod_aux_link

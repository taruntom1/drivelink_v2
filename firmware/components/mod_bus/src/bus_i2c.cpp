#include <array>
#include <bitset>
#include <memory>

#include "core_os/clock.hpp"
#include "bus_master/gpio.hpp"
#include "bus_master/i2c.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_bus_i2c.hpp"
#include "hardware_bus.hpp"
#include "i2c_recovery.hpp"
#include "mod_bus/i2c_ports.hpp"
#include "mod_bus/modules.hpp"

namespace mod_bus {
namespace {

namespace d = core::defs::bus_i2c;
namespace codes = core::defs::diag::codes::bus_i2c;

constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStagePort = 2;
constexpr uint32_t kStageController = 3;
constexpr uint32_t kStageBoot0 = 4;
constexpr int64_t kCallToRequestUs = 33;
constexpr int64_t kRecordIntervalUs = 1'000'000;

struct Peer {
    bus_master::I2cMaster::Device device;
    std::array<uint8_t, kMaxExchangeBytes> rx{};
    Exchange result{};
    uint32_t reply_round = 0;
};

class I2cBus final : public HardwareBus {
public:
    I2cBus() : HardwareBus(codes::kBusOverloaded, codes::kBusFault) {}

    ~I2cBus() override { (void)close(); }

    bool start(core::InstanceContext &ctx) override
    {
        bindContext(ctx);
        if (!ctx.bindParam(d::kPort, &m_port) || !ctx.bindParam(d::kSda, &m_sda) ||
            !ctx.bindParam(d::kScl, &m_scl) || !ctx.bindParam(d::kBoot0, &m_boot0_pin) ||
            !ctx.bindParam(d::kClockHz, &m_clock_hz) || !ctx.bindParam(d::kTimeoutMs, &m_timeout_ms)) {
            return false;
        }
        if (!bus_master::validOutputPin(m_sda) || !bus_master::validOutputPin(m_scl)) {
            ctx.fail(kStagePins, bus_master::invalidPinError());
            return false;
        }
        uint16_t conflict = 0;
        const bool ready = m_claim.initialize(sharedI2cPorts(), m_port, i2cOwner(ctx.typeId(), ctx.instanceId()),
                                              conflict, [&] { return initializeDriver(ctx); });
        if (!ready && !ctx.failed()) {
            ctx.fail(kStagePort, bus_master::unavailablePortError(), i2cConflict(m_port, conflict));
        }
        return ready;
    }

    Framing framing() const override { return Framing::I2c; }

    bool attach(uint8_t node) override
    {
        if (!validI2cNode(node) || m_peers[node]) {
            return false;
        }
        auto peer = std::make_unique<Peer>();
        if (m_master.add(peer->device, node, m_clock_hz) != core_os::kOk) {
            core_os::countDiag(codes::kDriverErrors, 1, instanceId());
            return false;
        }
        m_peers[node] = std::move(peer);
        m_attached.set(node);
        return true;
    }

    void detach(uint8_t node) override
    {
        if (node >= m_peers.size() || !m_peers[node]) {
            return;
        }
        // Keep the handle for teardown if IDF refuses to remove it.
        if (m_master.remove(m_peers[node]->device) == core_os::kOk) {
            m_peers[node].reset();
        }
        m_attached.reset(node);
        releaseBudget(node);
    }

    bool start(uint8_t node, std::span<const uint8_t> tx, size_t rx_len) override
    {
        if (node >= m_peers.size() || !m_attached.test(node) ||
            tx.empty() || tx.size() > kMaxExchangeBytes || rx_len == 0U || rx_len > kMaxExchangeBytes) {
            return false;
        }
        Peer &peer = *m_peers[node];
        peer.result = {.status = ExchangeStatus::Failed, .rx = {}};
        if (!peer.device.ready() || m_recovery.blocked()) {
            return false;
        }
        const uint8_t low = lowLines();
        if (low != 0U) {
            requestClear(low);
            return false;
        }
        int64_t call_us = 0;
        const auto err = m_master.transfer(peer.device, tx, {peer.rx.data(), rx_len}, m_timeout_ms, &call_us);
        if (err == core_os::kOk) {
            peer.result = {ExchangeStatus::Done, {peer.rx.data(), rx_len}, call_us + kCallToRequestUs, true};
            peer.reply_round = m_recovery.round();
        } else {
            failedTransfer(err);
        }
        return true;
    }

    Exchange poll(uint8_t node) override
    {
        return node < m_peers.size() && m_attached.test(node) ? m_peers[node]->result : Exchange{};
    }

    uint32_t exchangeTimeUs(size_t tx, size_t rx) const override
    {
        return i2cTimeUs(m_clock_hz, tx, rx);
    }

    void checkedReply(uint8_t node, bool valid) override
    {
        if (node < m_peers.size() && m_attached.test(node)) {
            m_recovery.observed(m_peers[node]->reply_round, valid);
        }
    }

    void tick(const core::TickContext &t) override
    {
        m_period_us = t.period_us;
        const I2cRecoveryAttempt attempt = m_recovery.service(t.now_us, m_period_us, *this);
        if (attempt.clocked) {
            core_os::countDiag(codes::kRecoveries, 1, instanceId());
            if (t.now_us >= m_next_record_us || attempt.clear.error == core_os::kOk) {
                m_next_record_us = t.now_us + kRecordIntervalUs;
                core_os::reportDiag(codes::kBusRecovered, attempt.clear.error, attempt.before, attempt.clear.low,
                                    instanceId());
            }
        }
        if (attempt.reopened) {
            core_os::countDiag(codes::kBusRecreated, 1, instanceId());
        }
        if (attempt.driver_error != core_os::kOk) {
            core_os::countDiag(codes::kDriverErrors, 1, instanceId());
        }
        setFault(m_recovery.blocked());
    }

private:
    friend class mod_bus::I2cRecovery;

    void afterModuleTicks(const core::TickContext &t) override
    {
        m_recovery.finishTick(t.now_us + t.before_end_us);
        setFault(m_recovery.blocked());
    }

    bool initializeDriver(core::InstanceContext &ctx)
    {
        const core_os::Err boot0_err = m_boot0.holdLow(m_boot0_pin);
        if (boot0_err != core_os::kOk) {
            ctx.fail(kStageBoot0, boot0_err);
            m_boot0.reset();
            return false;
        }
        const core_os::Err err = m_master.open(m_port, m_sda, m_scl);
        if (err != core_os::kOk) {
            ctx.fail(kStageController, err);
            m_boot0.reset();
            return false;
        }
        return true;
    }

    core_os::Err close()
    {
        for (const auto &peer : m_peers) {
            if (peer) {
                const auto err = m_master.remove(peer->device);
                if (err != core_os::kOk) {
                    return err;
                }
            }
        }
        return m_master.close();
    }

    uint8_t lowLines() const { return m_master.lowLines(); }
    I2cClearResult clearLines() { return m_master.clearLines(); }

    void failedTransfer(core_os::Err err)
    {
        switch (bus_master::i2cFailure(err)) {
        case bus_master::I2cFailure::Aborted:
            core_os::countDiag(codes::kTransferAborted, 1, instanceId());
            break;
        case bus_master::I2cFailure::Timeout:
            core_os::countDiag(codes::kTimeouts, 1, instanceId());
            break;
        case bus_master::I2cFailure::Driver:
            core_os::countDiag(codes::kDriverErrors, 1, instanceId());
            m_recovery.requestReopen();
            break;
        }
        const uint8_t low = lowLines();
        if (low != 0U) {
            requestClear(low);
        } else {
            m_recovery.aborted(core_os::nowUs(), m_period_us);
        }
        setFault(m_recovery.blocked());
    }

    void requestClear(uint8_t low)
    {
        m_recovery.requestClear(low);
        setFault(true);
    }

    core_os::Err reopen()
    {
        core_os::Err err = m_master.open(m_port, m_sda, m_scl);
        for (size_t i = 0; err == core_os::kOk && i < m_peers.size(); ++i) {
            if (m_attached.test(i)) {
                err = m_master.add(m_peers[i]->device, static_cast<uint8_t>(i), m_clock_hz);
            }
        }
        return err;
    }

    I2cPortClaim m_claim;
    bus_master::Boot0 m_boot0;
    bus_master::I2cMaster m_master;
    std::array<std::unique_ptr<Peer>, kI2cAddresses> m_peers{};
    std::bitset<kI2cAddresses> m_attached;
    I2cRecovery m_recovery;
    int64_t m_next_record_us = 0;
    uint32_t m_period_us = 0;
    uint32_t m_clock_hz = 400'000;
    uint16_t m_timeout_ms = 10;
    uint8_t m_port = 0;
    uint8_t m_sda = core::defs::kNoGpio;
    uint8_t m_scl = core::defs::kNoGpio;
    uint8_t m_boot0_pin = core::defs::kNoGpio;
};

core::Instance *make(const core::InstanceConfig &) { return new I2cBus(); }

} // namespace

// The platform controller, queues and object. Peer storage and device
// handles are covered by each link.aux instance's own RAM allowance.
const core::ModuleType kI2cType{d::kDesc, make, sizeof(I2cBus) + 4096U};

} // namespace mod_bus

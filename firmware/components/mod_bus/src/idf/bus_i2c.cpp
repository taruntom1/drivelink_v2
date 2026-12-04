#include <array>
#include <memory>

#include "core_os/clock.hpp"
#include "driver/i2c_master.h"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_bus_i2c.hpp"
#include "hardware_bus.hpp"
#include "mod_bus/i2c_ports.hpp"
#include "mod_bus/modules.hpp"
#include "tick_util.hpp"

namespace mod_bus {
namespace {

namespace d = core::defs::bus_i2c;
namespace codes = core::defs::diag::codes::bus_i2c;

constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStagePort = 2;
constexpr uint32_t kStageController = 3;
constexpr uint32_t kStageBoot0 = 4;
constexpr int64_t kCallToRequestUs = 33;
constexpr int64_t kRecoveryRetryUs = 20'000;
constexpr int64_t kRecordIntervalUs = 1'000'000;

struct Peer {
    i2c_master_dev_handle_t device = nullptr;
    std::array<uint8_t, kMaxExchangeBytes> rx{};
    Exchange result{};
    uint32_t reply_round = 0;
};

class I2cBus final : public HardwareBus {
public:
    I2cBus() : HardwareBus(codes::kBusOverloaded, codes::kBusFault) {}

    ~I2cBus() override { (void)closeDriver(); }

    bool start(core::InstanceContext &ctx) override
    {
        bindContext(ctx);
        if (!ctx.bindParam(d::kPort, &m_port) || !ctx.bindParam(d::kSda, &m_sda) ||
            !ctx.bindParam(d::kScl, &m_scl) || !ctx.bindParam(d::kBoot0, &m_boot0_pin) ||
            !ctx.bindParam(d::kClockHz, &m_clock_hz) || !ctx.bindParam(d::kTimeoutMs, &m_timeout_ms)) {
            return false;
        }
        if (!GPIO_IS_VALID_OUTPUT_GPIO(m_sda) || !GPIO_IS_VALID_OUTPUT_GPIO(m_scl)) {
            ctx.fail(kStagePins, ESP_ERR_INVALID_ARG);
            return false;
        }
        uint16_t conflict = 0;
        if (!m_claim.acquire(sharedI2cPorts(), m_port, i2cOwner(ctx.typeId(), ctx.instanceId()), conflict)) {
            ctx.fail(kStagePort, ESP_ERR_NOT_FOUND, i2cConflict(m_port, conflict));
            return false;
        }
        esp_err_t err = m_boot0.holdLow(m_boot0_pin);
        if (err != ESP_OK) {
            ctx.fail(kStageBoot0, err);
            return false;
        }
        err = openDriver();
        if (err != ESP_OK) {
            ctx.fail(kStageController, err);
            return false;
        }
        return true;
    }

    Framing framing() const override { return Framing::I2c; }

    bool attach(uint8_t node) override
    {
        if (!validI2cNode(node) || m_peers[node]) {
            return false;
        }
        auto peer = std::make_unique<Peer>();
        if (addDevice(*peer, node) != ESP_OK) {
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
        if (removeDevice(*m_peers[node]) == ESP_OK) {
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
        if (!peer.device || m_rebuild || m_clear) {
            return false;
        }
        const uint8_t low = lowLines();
        if (low != 0U) {
            requestClear(low);
            return false;
        }
        const int timeout_ms = static_cast<int>((rtos_util::msToTicksCeil(m_timeout_ms) + 1U) * portTICK_PERIOD_MS);
        const int64_t call_us = core_os::nowUs();
        const esp_err_t err = i2c_master_transmit_receive(peer.device, tx.data(), tx.size(),
                                                           peer.rx.data(), rx_len, timeout_ms);
        if (err == ESP_OK) {
            peer.result = {ExchangeStatus::Done, {peer.rx.data(), rx_len}, call_us + kCallToRequestUs, true};
            peer.reply_round = m_replies.round();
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
            m_replies.observed(m_peers[node]->reply_round, node, valid);
        }
    }

    void tick(const core::TickContext &t) override
    {
        if (m_replies.takeRebuild()) {
            m_rebuild = true;
            setFault(true);
        }
        if (t.now_us < m_next_recovery_us) {
            return;
        }
        if (m_clear) {
            clearBus(t.now_us);
        } else if (m_rebuild) {
            rebuildBus(t.now_us);
        }
    }

private:
    esp_err_t openDriver()
    {
        i2c_master_bus_config_t config{};
        config.i2c_port = m_port;
        config.sda_io_num = static_cast<gpio_num_t>(m_sda);
        config.scl_io_num = static_cast<gpio_num_t>(m_scl);
        config.clk_source = I2C_CLK_SRC_DEFAULT;
        config.glitch_ignore_cnt = 7;
        // Also allows the bare-board check with no external bus attached.
        config.flags.enable_internal_pullup = true;
        return i2c_new_master_bus(&config, &m_bus);
    }

    esp_err_t addDevice(Peer &peer, uint8_t address)
    {
        i2c_device_config_t config{};
        config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        config.device_address = address;
        config.scl_speed_hz = m_clock_hz;
        return i2c_master_bus_add_device(m_bus, &config, &peer.device);
    }

    esp_err_t removeDevice(Peer &peer)
    {
        if (!peer.device) {
            return ESP_OK;
        }
        const esp_err_t err = i2c_master_bus_rm_device(peer.device);
        if (err == ESP_OK) {
            peer.device = nullptr;
        }
        return err;
    }

    esp_err_t closeDriver()
    {
        if (!m_bus) {
            return ESP_OK;
        }
        for (const auto &peer : m_peers) {
            if (peer) {
                const esp_err_t err = removeDevice(*peer);
                if (err != ESP_OK) {
                    return err;
                }
            }
        }
        const esp_err_t err = i2c_del_master_bus(m_bus);
        if (err == ESP_OK) {
            m_bus = nullptr;
        }
        return err;
    }

    uint8_t lowLines() const
    {
        const bool sda = gpio_get_level(static_cast<gpio_num_t>(m_sda)) == 0;
        const bool scl = gpio_get_level(static_cast<gpio_num_t>(m_scl)) == 0;
        return static_cast<uint8_t>((sda ? 1U : 0U) | (scl ? 2U : 0U));
    }

    void failedTransfer(esp_err_t err)
    {
        // In IDF 5.5.2 a synchronous transfer maps every non-DONE event
        // (NACK, timeout or arbitration loss) to ESP_ERR_INVALID_STATE.
        if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_INVALID_RESPONSE) {
            core_os::countDiag(codes::kTransferAborted, 1, instanceId());
        } else if (err == ESP_ERR_TIMEOUT) {
            core_os::countDiag(codes::kTimeouts, 1, instanceId());
        } else {
            core_os::countDiag(codes::kDriverErrors, 1, instanceId());
            m_rebuild = true;
            setFault(true);
        }
        const uint8_t low = lowLines();
        if (low != 0U) {
            requestClear(low);
        }
    }

    void requestClear(uint8_t low)
    {
        m_clear = true;
        m_stuck_lines = low;
        m_replies.begin({});
        setFault(true);
    }

    void clearBus(int64_t now_us)
    {
        m_next_recovery_us = now_us + kRecoveryRetryUs;
        const esp_err_t err = i2c_master_bus_reset(m_bus);
        const uint8_t after = lowLines();
        core_os::countDiag(codes::kRecoveries, 1, instanceId());
        if (now_us >= m_next_record_us || (err == ESP_OK && after == 0U)) {
            m_next_record_us = now_us + kRecordIntervalUs;
            core_os::reportDiag(codes::kBusRecovered, err, m_stuck_lines, after, instanceId());
        }
        m_clear = err != ESP_OK || after != 0U;
        if (!m_clear && !m_rebuild) {
            m_replies.begin(m_attached);
            setFault(false);
        }
    }

    void rebuildBus(int64_t now_us)
    {
        m_next_recovery_us = now_us + kRecoveryRetryUs;
        esp_err_t err = closeDriver();
        if (err == ESP_OK) {
            err = openDriver();
        }
        for (size_t i = 0; err == ESP_OK && i < m_peers.size(); ++i) {
            if (m_attached.test(i)) {
                err = addDevice(*m_peers[i], static_cast<uint8_t>(i));
            }
        }
        if (err != ESP_OK) {
            core_os::countDiag(codes::kDriverErrors, 1, instanceId());
            return;
        }
        m_rebuild = false;
        core_os::countDiag(codes::kBusRecreated, 1, instanceId());
        const uint8_t low = lowLines();
        if (low != 0U) {
            requestClear(low);
        } else {
            setFault(false);
        }
    }

    I2cPortClaim m_claim;
    Boot0 m_boot0;
    i2c_master_bus_handle_t m_bus = nullptr;
    std::array<std::unique_ptr<Peer>, kI2cAddresses> m_peers{};
    RecoveryReplies::Addresses m_attached;
    RecoveryReplies m_replies;
    int64_t m_next_recovery_us = 0;
    int64_t m_next_record_us = 0;
    uint32_t m_clock_hz = 400'000;
    uint16_t m_timeout_ms = 10;
    uint8_t m_port = 0;
    uint8_t m_sda = core::defs::kNoGpio;
    uint8_t m_scl = core::defs::kNoGpio;
    uint8_t m_boot0_pin = core::defs::kNoGpio;
    uint8_t m_stuck_lines = 0;
    bool m_clear = false;
    bool m_rebuild = false;
};

core::Instance *make(const core::InstanceConfig &) { return new I2cBus(); }

} // namespace

// The shared IDF controller, queues and object. Peer storage and device
// handles are covered by each link.aux instance's own RAM allowance.
const core::ModuleType kI2cType{d::kDesc, make, sizeof(I2cBus) + 4096U};

} // namespace mod_bus

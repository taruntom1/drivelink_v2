#include <algorithm>
#include <array>

#include "bus_master/gpio.hpp"
#include "bus_master/spi.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_bus_spi.hpp"
#include "hardware_bus.hpp"
#include "mod_bus/modules.hpp"

namespace mod_bus {
namespace {

namespace d = core::defs::bus_spi;
namespace codes = core::defs::diag::codes::bus_spi;

constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStageController = 2;
constexpr uint32_t kStageCs = 3;
constexpr uint32_t kStageBoot0 = 4;
constexpr size_t kSlots = bus_master::SpiMaster::kSlots;

class SpiBus final : public HardwareBus {
public:
    SpiBus() : HardwareBus(codes::kBusOverloaded, codes::kBusFault) {}

    ~SpiBus() override
    {
        const unsigned errors = m_master.close();
        if (errors != 0U) {
            driverError(errors);
        }
    }

    bool start(core::InstanceContext &ctx) override
    {
        bindContext(ctx);
        if (!ctx.bindParam(d::kSclk, &m_sclk) || !ctx.bindParam(d::kMosi, &m_mosi) ||
            !ctx.bindParam(d::kMiso, &m_miso) || !ctx.bindParam(d::kCs0, &m_cs[0]) ||
            !ctx.bindParam(d::kCs1, &m_cs[1]) || !ctx.bindParam(d::kCs2, &m_cs[2]) ||
            !ctx.bindParam(d::kCs3, &m_cs[3]) || !ctx.bindParam(d::kBoot0, &m_boot0_pin) ||
            !ctx.bindParam(d::kSpiMode, &m_mode) || !ctx.bindParam(d::kClockHz, &m_clock_hz) ||
            !ctx.bindParam(d::kUnit, &m_unit)) {
            return false;
        }
        if (!bus_master::validOutputPin(m_sclk) || !bus_master::validOutputPin(m_mosi) ||
            !bus_master::validInputPin(m_miso)) {
            ctx.fail(kStagePins, bus_master::invalidPinError());
            return false;
        }
        core_os::Err err = m_boot0.holdLow(m_boot0_pin);
        if (err != core_os::kOk) {
            ctx.fail(kStageBoot0, err);
            return false;
        }
        const auto cs_count = std::count_if(m_cs.begin(), m_cs.end(),
            [](uint8_t pin) { return pin != core::defs::kNoGpio; });
        err = m_master.open(m_unit, m_sclk, m_mosi, m_miso, cs_count, m_clock_hz);
        if (err != core_os::kOk) {
            ctx.fail(kStageController, err);
            return false;
        }
        for (size_t i = 0; i < m_cs.size(); ++i) {
            if (m_cs[i] == core::defs::kNoGpio) {
                continue;
            }
            err = m_master.add(i, m_cs[i], m_mode);
            if (err != core_os::kOk) {
                ctx.fail(kStageCs, err, static_cast<uint32_t>(i));
                return false;
            }
        }
        return true;
    }

    Framing framing() const override { return Framing::Spi; }
    void tick(const core::TickContext &) override {}

    bool attach(uint8_t node) override
    {
        if (node >= m_cs.size() || m_cs[node] == core::defs::kNoGpio || m_attached[node]) {
            return false;
        }
        m_attached[node] = true;
        return true;
    }

    void detach(uint8_t node) override
    {
        if (node < m_cs.size() && m_cs[node] != core::defs::kNoGpio) {
            m_attached[node] = false;
            releaseBudget(node);
        }
    }

    bool start(uint8_t node, std::span<const uint8_t> tx, size_t rx_len) override
    {
        if (node >= m_attached.size() || !m_attached[node] ||
            m_results[node].status == ExchangeStatus::Pending || tx.empty() ||
            tx.size() != rx_len || rx_len > kMaxExchangeBytes || rx_len % 4U != 0U) {
            return false;
        }
        core_os::Err error = core_os::kOk;
        if (!m_master.queue(node, tx, error)) {
            if (error != core_os::kOk) {
                driverError();
            }
            return false;
        }
        m_results[node] = {.status = ExchangeStatus::Pending, .rx = {}};
        return true;
    }

    Exchange poll(uint8_t node) override
    {
        if (node >= m_attached.size() || !m_attached[node]) {
            return {};
        }
        Exchange &result = m_results[node];
        if (result.status == ExchangeStatus::Pending) {
            const auto done = m_master.poll(node);
            if (done.error != core_os::kOk) {
                driverError();
            }
            if (!done.pending) {
                result = {ExchangeStatus::Done, done.rx, done.start_us.value_or(0), done.start_us.has_value()};
                setFault(false);
            }
        }
        return result;
    }

    uint32_t exchangeTimeUs(size_t tx, size_t rx) const override
    {
        return spiTimeUs(m_master.actualHz(), tx, rx);
    }

private:
    void driverError(unsigned count = 1)
    {
        setFault(true);
        core_os::countDiag(codes::kDriverErrors, count, instanceId());
    }

    std::array<Exchange, kSlots> m_results{};
    std::array<bool, kSlots> m_attached{};
    std::array<uint8_t, kSlots> m_cs{
        core::defs::kNoGpio, core::defs::kNoGpio, core::defs::kNoGpio, core::defs::kNoGpio};
    bus_master::Boot0 m_boot0;
    bus_master::SpiMaster m_master;
    uint32_t m_clock_hz = 10'000'000;
    uint8_t m_sclk = core::defs::kNoGpio;
    uint8_t m_mosi = core::defs::kNoGpio;
    uint8_t m_miso = core::defs::kNoGpio;
    uint8_t m_boot0_pin = core::defs::kNoGpio;
    uint8_t m_mode = 0;
    uint8_t m_unit = core::defs::kNoUnit; ///< the SPI host (D-87), validated by the core
};

core::Instance *make(const core::InstanceConfig &) { return new SpiBus(); }

} // namespace

// Object and the platform's per-controller and per-slot allocations.
const core::ModuleType kSpiType{d::kDesc, make,
    sizeof(SpiBus) + bus_master::SpiMaster::kHeapBytes};

} // namespace mod_bus

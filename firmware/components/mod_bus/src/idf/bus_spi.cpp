#include <algorithm>
#include <array>
#include <atomic>
#include <memory>

#include "core_os/atomics.hpp"
#include "core_os/clock.hpp"
#include "driver/spi_master.h"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_bus_spi.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "hardware_bus.hpp"
#include "mod_bus/modules.hpp"
#include "soc/soc_caps.h"
#include "tick_util.hpp"

namespace mod_bus {
namespace {

namespace d = core::defs::bus_spi;
namespace codes = core::defs::diag::codes::bus_spi;

constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStageController = 2;
constexpr uint32_t kStageCs = 3;
constexpr uint32_t kStageBoot0 = 4;
constexpr size_t kSlots = 4;

static_assert(core_os::lockFreeAtomic<uint32_t>());

struct DmaFree {
    void operator()(uint8_t *p) const { heap_caps_free(p); }
};

using DmaBuffer = std::unique_ptr<uint8_t, DmaFree>;

DmaBuffer allocateBuffer()
{
    constexpr uint32_t caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
    return DmaBuffer(static_cast<uint8_t *>(heap_caps_aligned_alloc(16, kMaxExchangeBytes, caps)));
}

struct Slot {
    DmaBuffer tx;
    DmaBuffer rx;
    spi_device_handle_t device = nullptr;
    spi_transaction_t trans{};
    Exchange result{};
    std::atomic<uint32_t> edge_count{0};
    std::atomic<uint32_t> edge_time{0}; // low 32 bits of esp_timer_get_time()
    uint32_t before_edge = 0;
    int64_t queued_at = 0;
    uint16_t rx_len = 0;
    bool isr = false;
    bool attached = false;
};

void IRAM_ATTR csFalling(void *arg)
{
    auto &slot = *static_cast<Slot *>(arg);
    slot.edge_time.store(static_cast<uint32_t>(esp_timer_get_time()), std::memory_order_relaxed);
    const uint32_t edge = slot.edge_count.load(std::memory_order_relaxed);
    slot.edge_count.store(edge + 1U, std::memory_order_release);
}

// Setup and teardown are serialized by the core's configuration owner.
unsigned isr_users = 0;
bool own_isr_service = false;

esp_err_t acquireIsrService()
{
    if (isr_users == 0U) {
        const esp_err_t err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return err;
        }
        own_isr_service = err == ESP_OK;
    }
    ++isr_users;
    return ESP_OK;
}

void releaseIsrService()
{
    if (--isr_users == 0U && own_isr_service) {
        gpio_uninstall_isr_service();
    }
}

class SpiBus final : public HardwareBus {
public:
    SpiBus() : HardwareBus(codes::kBusOverloaded, codes::kBusFault) {}

    ~SpiBus() override
    {
        bool drained = true;
        for (size_t i = 0; i < m_slots.size(); ++i) {
            if (m_slots[i]) {
                drained = releaseSlot(i) && drained;
            }
        }
        if (m_have_isr_service) {
            releaseIsrService();
        }
        if (m_host != SPI_HOST_MAX && drained && spi_bus_free(m_host) != ESP_OK) {
            driverError();
        }
    }

    bool start(core::InstanceContext &ctx) override
    {
        bindContext(ctx);
        if (!ctx.bindParam(d::kSclk, &m_sclk) || !ctx.bindParam(d::kMosi, &m_mosi) ||
            !ctx.bindParam(d::kMiso, &m_miso) || !ctx.bindParam(d::kCs0, &m_cs[0]) ||
            !ctx.bindParam(d::kCs1, &m_cs[1]) || !ctx.bindParam(d::kCs2, &m_cs[2]) ||
            !ctx.bindParam(d::kCs3, &m_cs[3]) || !ctx.bindParam(d::kBoot0, &m_boot0_pin) ||
            !ctx.bindParam(d::kSpiMode, &m_mode) || !ctx.bindParam(d::kClockHz, &m_clock_hz)) {
            return false;
        }
        if (!GPIO_IS_VALID_OUTPUT_GPIO(m_sclk) || !GPIO_IS_VALID_OUTPUT_GPIO(m_mosi) ||
            !GPIO_IS_VALID_GPIO(m_miso)) {
            ctx.fail(kStagePins, ESP_ERR_INVALID_ARG);
            return false;
        }
        esp_err_t err = m_boot0.holdLow(m_boot0_pin);
        if (err != ESP_OK) {
            ctx.fail(kStageBoot0, err);
            return false;
        }
        err = openController();
        if (err == ESP_OK) {
            err = acquireIsrService();
            m_have_isr_service = err == ESP_OK;
        }
        if (err != ESP_OK) {
            ctx.fail(kStageController, err);
            return false;
        }
        for (size_t i = 0; i < m_cs.size(); ++i) {
            if (m_cs[i] == core::defs::kNoGpio) {
                continue;
            }
            err = openSlot(i);
            if (err != ESP_OK) {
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
        if (node >= m_slots.size() || !m_slots[node] || m_slots[node]->attached) {
            return false;
        }
        m_slots[node]->attached = true;
        return true;
    }

    void detach(uint8_t node) override
    {
        if (node < m_slots.size() && m_slots[node]) {
            m_slots[node]->attached = false;
            releaseBudget(node);
        }
    }

    bool start(uint8_t node, std::span<const uint8_t> tx, size_t rx_len) override
    {
        Slot *slot = attachedSlot(node);
        if (!slot || slot->result.status == ExchangeStatus::Pending || tx.empty() ||
            tx.size() != rx_len || rx_len > kMaxExchangeBytes || rx_len % 4U != 0U) {
            return false;
        }
        std::copy(tx.begin(), tx.end(), slot->tx.get());
        slot->trans = {};
        slot->trans.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
        slot->trans.tx_buffer = slot->tx.get();
        slot->trans.rx_buffer = slot->rx.get();
        slot->trans.length = rx_len * 8U;
        slot->trans.rxlength = rx_len * 8U;
        slot->rx_len = static_cast<uint16_t>(rx_len);
        slot->before_edge = slot->edge_count.load(std::memory_order_acquire);
        slot->queued_at = core_os::nowUs();
        const esp_err_t err = spi_device_queue_trans(slot->device, &slot->trans, 0);
        if (err != ESP_OK) {
            if (err != ESP_ERR_TIMEOUT) {
                driverError();
            }
            return false;
        }
        slot->result = {.status = ExchangeStatus::Pending, .rx = {}};
        return true;
    }

    Exchange poll(uint8_t node) override
    {
        Slot *slot = attachedSlot(node);
        if (!slot) {
            return {};
        }
        if (slot->result.status != ExchangeStatus::Pending) {
            return slot->result;
        }
        spi_transaction_t *done = nullptr;
        const esp_err_t err = spi_device_get_trans_result(slot->device, &done, 0);
        if (err != ESP_OK) {
            if (err != ESP_ERR_TIMEOUT) {
                driverError();
            }
            return slot->result; // IDF has not handed back the descriptor.
        }
        if (done != &slot->trans) {
            driverError();
            return slot->result;
        }

        const int64_t now_us = core_os::nowUs();
        const uint32_t edges = slot->edge_count.load(std::memory_order_acquire) - slot->before_edge;
        const uint32_t edge_us = slot->edge_time.load(std::memory_order_relaxed);
        const uint32_t age_us = static_cast<uint32_t>(now_us) - edge_us;
        const int64_t start_us = now_us - age_us;
        const bool have_start = edges == 1U && start_us >= slot->queued_at;
        slot->result = {ExchangeStatus::Done, {slot->rx.get(), slot->rx_len},
                        have_start ? start_us : 0, have_start};
        setFault(false);
        return slot->result;
    }

    uint32_t exchangeTimeUs(size_t tx, size_t rx) const override
    {
        return spiTimeUs(m_actual_hz, tx, rx);
    }

private:
    Slot *attachedSlot(uint8_t node)
    {
        if (node >= m_slots.size() || !m_slots[node] || !m_slots[node]->attached) {
            return nullptr;
        }
        return m_slots[node].get();
    }

    esp_err_t openController()
    {
        spi_bus_config_t config{};
        config.sclk_io_num = m_sclk;
        config.mosi_io_num = m_mosi;
        config.miso_io_num = m_miso;
        config.quadwp_io_num = -1;
        config.quadhd_io_num = -1;
        config.data4_io_num = -1;
        config.data5_io_num = -1;
        config.data6_io_num = -1;
        config.data7_io_num = -1;
        config.max_transfer_sz = kMaxExchangeBytes;
        config.intr_flags = ESP_INTR_FLAG_IRAM;
        const auto slots = std::count_if(m_cs.begin(), m_cs.end(), [](uint8_t pin) { return pin != core::defs::kNoGpio; });
        for (const spi_host_device_t host : {SPI2_HOST, SPI3_HOST}) {
            if (slots > SOC_SPI_PERIPH_CS_NUM(host)) {
                continue;
            }
            const esp_err_t err = spi_bus_initialize(host, &config, SPI_DMA_CH_AUTO);
            if (err == ESP_OK) {
                m_host = host;
                m_actual_hz = m_clock_hz;
                return ESP_OK;
            }
            if (err != ESP_ERR_INVALID_STATE) {
                return err;
            }
        }
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t openSlot(size_t index)
    {
        const uint8_t pin = m_cs[index];
        if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
            return ESP_ERR_INVALID_ARG;
        }
        m_slots[index] = std::make_unique<Slot>();
        Slot &slot = *m_slots[index];
        slot.tx = allocateBuffer();
        slot.rx = allocateBuffer();
        if (!slot.tx || !slot.rx) {
            return ESP_ERR_NO_MEM;
        }
        spi_device_interface_config_t config{};
        config.clock_speed_hz = static_cast<int>(m_clock_hz);
        config.mode = m_mode;
        config.spics_io_num = pin;
        config.queue_size = 1;
        esp_err_t err = spi_bus_add_device(m_host, &config, &slot.device);
        if (err != ESP_OK) {
            return err;
        }
        int freq_khz = 0;
        err = spi_device_get_actual_freq(slot.device, &freq_khz);
        if (err != ESP_OK) {
            return err;
        }
        m_actual_hz = static_cast<uint32_t>(freq_khz) * 1000U;
        const auto gpio = static_cast<gpio_num_t>(pin);
        err = gpio_input_enable(gpio);
        if (err == ESP_OK) {
            err = gpio_set_intr_type(gpio, GPIO_INTR_NEGEDGE);
        }
        if (err == ESP_OK) {
            err = gpio_isr_handler_add(gpio, csFalling, &slot);
            slot.isr = err == ESP_OK;
        }
        if (err == ESP_OK) {
            err = gpio_intr_enable(gpio);
        }
        return err;
    }

    bool releaseSlot(size_t index)
    {
        Slot &slot = *m_slots[index];
        if (slot.isr) {
            const auto gpio = static_cast<gpio_num_t>(m_cs[index]);
            (void)gpio_intr_disable(gpio);
            (void)gpio_isr_handler_remove(gpio);
        }
        if (!slot.device) {
            return true;
        }
        if (slot.result.status == ExchangeStatus::Pending) {
            // The owning loop is stopped. Give the outstanding DMA time to
            // finish before its descriptor and buffers can be destroyed.
            spi_transaction_t *done = nullptr;
            const auto ticks = rtos_util::msToTicksCeil(20) + 1U;
            if (spi_device_get_trans_result(slot.device, &done, ticks) != ESP_OK || done != &slot.trans) {
                driverError();
                (void)m_slots[index].release(); // IDF may still own this memory.
                return false;
            }
        }
        if (spi_bus_remove_device(slot.device) != ESP_OK) {
            driverError();
            (void)m_slots[index].release();
            return false;
        }
        return true;
    }

    void driverError()
    {
        setFault(true);
        core_os::countDiag(codes::kDriverErrors, 1, instanceId());
    }

    std::array<std::unique_ptr<Slot>, kSlots> m_slots;
    std::array<uint8_t, kSlots> m_cs{
        core::defs::kNoGpio, core::defs::kNoGpio, core::defs::kNoGpio, core::defs::kNoGpio};
    Boot0 m_boot0;
    spi_host_device_t m_host = SPI_HOST_MAX;
    uint32_t m_clock_hz = 10'000'000;
    uint32_t m_actual_hz = 10'000'000;
    uint8_t m_sclk = core::defs::kNoGpio;
    uint8_t m_mosi = core::defs::kNoGpio;
    uint8_t m_miso = core::defs::kNoGpio;
    uint8_t m_boot0_pin = core::defs::kNoGpio;
    uint8_t m_mode = 0;
    bool m_have_isr_service = false;
};

core::Instance *make(const core::InstanceConfig &) { return new SpiBus(); }

} // namespace

// Object, four pairs of DMA buffers, IDF controller and per-CS queues.
const core::ModuleType kSpiType{d::kDesc, make,
    sizeof(SpiBus) + kSlots * (sizeof(Slot) + 2U * kMaxExchangeBytes + 512U) + 4096U};

} // namespace mod_bus

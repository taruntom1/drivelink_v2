#include "bus_master/spi.hpp"

#include <algorithm>
#include <atomic>

#include "bus_master/spi_transfer.hpp"
#include "core_os/atomics.hpp"
#include "core_os/clock.hpp"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "drivelink/protocol/aux_link/transfer.hpp"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "tick_util.hpp"

namespace bus_master {
namespace {

constexpr size_t kMaxExchangeBytes = drivelink::protocol::aux_link::kMaxTransferBytes;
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

} // namespace

struct SpiMaster::Slot {
    DmaBuffer tx;
    DmaBuffer rx;
    spi_device_handle_t device = nullptr;
    spi_transaction_t trans{};
    gpio_num_t pin = GPIO_NUM_NC;
    bool pending = false;
    std::atomic<uint32_t> edge_count{0};
    std::atomic<uint32_t> edge_time{0}; // low 32 bits of esp_timer_get_time()
    uint32_t before_edge = 0;
    int64_t queued_at = 0;
    uint16_t rx_len = 0;
    bool isr = false;

    static void IRAM_ATTR csFalling(void *arg)
    {
        auto &slot = *static_cast<Slot *>(arg);
        slot.edge_time.store(static_cast<uint32_t>(esp_timer_get_time()), std::memory_order_relaxed);
        const uint32_t edge = slot.edge_count.load(std::memory_order_relaxed);
        slot.edge_count.store(edge + 1U, std::memory_order_release);
    }
};

namespace {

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

} // namespace

constinit const size_t SpiMaster::kHeapBytes = kSlots * (sizeof(Slot) + 2U * kMaxExchangeBytes + 512U) + 4096U;

SpiMaster::SpiMaster() = default;
SpiMaster::~SpiMaster() { (void)close(); }

core_os::Err SpiMaster::open(uint8_t unit, uint8_t sclk, uint8_t mosi, uint8_t miso, size_t slots, uint32_t hz)
{
    // The unit is the SPI peripheral number (hwcaps): SPI2 or SPI3.
    if (unit != 2U && unit != 3U) {
        return ESP_ERR_INVALID_ARG;
    }
    const spi_host_device_t host = unit == 2U ? SPI2_HOST : SPI3_HOST;
    if (slots > SOC_SPI_PERIPH_CS_NUM(host)) {
        return ESP_ERR_INVALID_ARG;
    }
    spi_bus_config_t config{};
    config.sclk_io_num = sclk;
    config.mosi_io_num = mosi;
    config.miso_io_num = miso;
    config.quadwp_io_num = -1;
    config.quadhd_io_num = -1;
    config.data4_io_num = -1;
    config.data5_io_num = -1;
    config.data6_io_num = -1;
    config.data7_io_num = -1;
    config.max_transfer_sz = kMaxExchangeBytes;
    config.intr_flags = ESP_INTR_FLAG_IRAM;
    const esp_err_t err = spi_bus_initialize(host, &config, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        return err; // ESP_ERR_INVALID_STATE: the unit is taken
    }
    m_host = host;
    m_clock_hz = hz;
    m_actual_hz = hz;
    const esp_err_t isr_err = acquireIsrService();
    m_have_isr_service = isr_err == ESP_OK;
    return isr_err;
}

core_os::Err SpiMaster::add(size_t index, uint8_t pin, uint8_t mode)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        return ESP_ERR_INVALID_ARG;
    }
    m_slots[index] = std::make_unique<Slot>();
    Slot &slot = *m_slots[index];
    slot.pin = static_cast<gpio_num_t>(pin);
    slot.tx = allocateBuffer();
    slot.rx = allocateBuffer();
    if (!slot.tx || !slot.rx) {
        return ESP_ERR_NO_MEM;
    }
    spi_device_interface_config_t config{};
    config.clock_speed_hz = static_cast<int>(m_clock_hz);
    config.mode = mode;
    config.spics_io_num = pin;
    config.queue_size = 1;
    esp_err_t err = spi_bus_add_device(static_cast<spi_host_device_t>(m_host), &config, &slot.device);
    if (err != ESP_OK) {
        return err;
    }
    int freq_khz = 0;
    err = spi_device_get_actual_freq(slot.device, &freq_khz);
    if (err != ESP_OK) {
        return err;
    }
    m_actual_hz = static_cast<uint32_t>(freq_khz) * 1000U;
    const auto gpio = slot.pin;
    err = gpio_input_enable(gpio);
    if (err == ESP_OK) {
        err = gpio_set_intr_type(gpio, GPIO_INTR_NEGEDGE);
    }
    if (err == ESP_OK) {
        err = gpio_isr_handler_add(gpio, Slot::csFalling, &slot);
        slot.isr = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = gpio_intr_enable(gpio);
    }
    return err;
}

bool SpiMaster::releaseSlot(size_t index)
{
    Slot &slot = *m_slots[index];
    if (slot.isr) {
        const auto gpio = slot.pin;
        (void)gpio_intr_disable(gpio);
        (void)gpio_isr_handler_remove(gpio);
    }
    if (!slot.device) {
        return true;
    }
    const auto drain = [&slot] {
        // The owning loop is stopped. Give the outstanding DMA time to
        // finish before its descriptor and buffers can be destroyed.
        spi_transaction_t *done = nullptr;
        const auto ticks = rtos_util::msToTicksCeil(20) + 1U;
        return spi_device_get_trans_result(slot.device, &done, ticks) == ESP_OK && done == &slot.trans;
    };
    const auto remove = [&slot] { return spi_bus_remove_device(slot.device) == ESP_OK; };
    return retireSpiDevice(m_slots[index], slot.pending, drain, remove);
}

unsigned SpiMaster::close()
{
    unsigned errors = 0;
    for (size_t i = 0; i < m_slots.size(); ++i) {
        if (m_slots[i] && !releaseSlot(i)) {
            ++errors;
        }
    }
    if (m_have_isr_service) {
        releaseIsrService();
        m_have_isr_service = false;
    }
    if (m_host >= 0 && errors == 0U && spi_bus_free(static_cast<spi_host_device_t>(m_host)) != ESP_OK) {
        ++errors;
    }
    m_host = -1;
    for (auto &slot : m_slots) {
        slot.reset();
    }
    return errors;
}

bool SpiMaster::queue(size_t index, std::span<const uint8_t> tx, core_os::Err &error)
{
    Slot &slot = *m_slots[index];
    std::copy(tx.begin(), tx.end(), slot.tx.get());
    slot.trans = {};
    slot.trans.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
    slot.trans.tx_buffer = slot.tx.get();
    slot.trans.rx_buffer = slot.rx.get();
    slot.trans.length = tx.size() * 8U;
    slot.trans.rxlength = tx.size() * 8U;
    slot.rx_len = static_cast<uint16_t>(tx.size());
    slot.before_edge = slot.edge_count.load(std::memory_order_acquire);
    slot.queued_at = core_os::nowUs();
    const esp_err_t err = spi_device_queue_trans(slot.device, &slot.trans, 0);
    error = err == ESP_ERR_TIMEOUT ? ESP_OK : err;
    slot.pending = err == ESP_OK;
    return slot.pending;
}

SpiCompletion SpiMaster::poll(size_t index)
{
    Slot &slot = *m_slots[index];
    spi_transaction_t *done = nullptr;
    const esp_err_t err = spi_device_get_trans_result(slot.device, &done, 0);
    if (err != ESP_OK) {
        return {true, err == ESP_ERR_TIMEOUT ? ESP_OK : err, {}, {}};
    }
    if (done != &slot.trans) {
        return {true, ESP_ERR_INVALID_STATE, {}, {}};
    }

    const int64_t now_us = core_os::nowUs();
    const uint32_t after = slot.edge_count.load(std::memory_order_acquire);
    const uint32_t edge_us = slot.edge_time.load(std::memory_order_relaxed);
    const auto start_us = after == slot.edge_count.load(std::memory_order_acquire)
        ? spiEdgeTime(slot.before_edge, after, edge_us, slot.queued_at, now_us)
        : std::nullopt;
    slot.pending = false;
    return {false, ESP_OK, {slot.rx.get(), slot.rx_len}, start_us};
}

} // namespace bus_master

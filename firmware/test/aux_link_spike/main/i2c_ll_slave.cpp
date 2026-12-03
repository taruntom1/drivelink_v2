// Register-level I2C slave for the ESP32-S3 (Phase 2 step 5): `i2c_slave
// drv=ll ...`. The IDF slave driver v2 can't recover from a partial read on
// the S3 (its TX path stays a byte behind until the controller is reset), so
// this slave owns the controller: its own ISR, the reply preloaded into the
// TX FIFO, and a peripheral reset and reconfigure before every reply, with no
// allocation after setup.
//
// The ISR runs on the core that allocated it (the console's), the task on
// core 1: the state they share is guarded by a spinlock (`lock`), and the
// task builds each reply in its own buffer and copies it in under the lock.
// The S3 raises transfer-complete for every STOP on the bus. The reset
// follows a STOP only if the controller was touched since the last reload:
// addressed (a request byte or our read-address match), a byte gone from the
// preloaded TX FIFO (a bus clear can clock one out unaddressed), or the last
// reload ran into a busy bus (a fault still on). So on a shared bus a healthy
// slave doesn't reset in front of the next aux's exchange.
//
// One exchange: the master writes the request, repeats START and reads the
// reply. The read-address match stretches SCL; the ISR takes the request
// from the RX FIFO, tops up the TX FIFO and releases SCL. At the STOP the
// task builds the next reply, resets the controller and preloads it.
// The mailbox frame is packed into the cyclic transfer (no back-to-back
// mailbox transfer).
//
// Exchange-start estimates, against the START edge on the slave's own SDA pad
// (a GPIO interrupt, the reference with one slave per bus):
//   recv  the read-address match minus the request's bit time at `clk`
//   byte  the first request byte in the RX FIFO (watermark 1) minus two bytes
// `start=edge|recv|byte` picks the one the reply's sample_offset_us uses.

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_private/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/i2c_ll.h"
#include "soc/i2c_periph.h"
#include "soc/soc_caps.h"

#include "frames.hpp"
#include "i2c_common.hpp"
#include "pins.hpp"
#include "stats.hpp"
#include "stoppable_task.hpp"
#include "tests.hpp"

namespace spike {
namespace {

constexpr size_t kMailboxLen = al::kMailboxFrameBytes;
constexpr size_t kBuf = 192;
constexpr uint32_t kFifo = SOC_I2C_FIFO_LEN;
constexpr uint16_t kAddr[2] = {0x28, 0x29};
constexpr uint32_t kEvents = I2C_INTR_SLV_RXFIFO_WM | I2C_INTR_SLV_COMPLETE | I2C_INTR_STRETCH;
constexpr int64_t kReloadTimeoutUs = 20000; // no STOP this long after a request: reload anyway

enum class StartSrc : uint8_t { Edge, Recv, Byte };

struct LlResults {
    FrameCounts cyc;
    FrameCounts mbx;
    // Read-address match ISR entry -> SCL released (interrupt latency not
    // included). Hist isn't IRAM code: fine here, as nothing writes flash;
    // production ISR code must not call it.
    Hist stretch_us{0};
    Hist reset_us{0};          // peripheral reset + reconfigure + preload
    Hist recv_lat_us{0, 2};    // START edge -> read-address match
    Hist recv_err_us{-512};    // recv estimate - START edge
    Hist byte_err_us{-512};    // byte estimate - START edge
    Hist busy_wait_us{0};      // STOP seen -> bus idle, before the reset
    uint32_t exchanges = 0;    // requests taken at the read-address match
    uint32_t completes = 0;    // STOPs after a read
    uint32_t other_stops = 0;  // STOPs of transfers not addressed to us (no reload)
    uint32_t touched_stops = 0; // STOPs not addressed to us that reloaded (FIFO touched, or dirty)
    uint32_t write_only = 0;   // STOPs after a write without a read (an aborted exchange)
    uint32_t reloads = 0;
    uint32_t timeout_reloads = 0;
    uint32_t leftover = 0;     // TX FIFO not empty at a reload (the last read was partial)
    uint32_t busy_timeout = 0;
    uint32_t tx_empty = 0;     // TX-empty stretches (the ISR fell behind the master)
    uint32_t rx_overflow = 0;
    uint32_t len_odd = 0;
    uint32_t unknown = 0;
    uint32_t no_first = 0;     // a request without a first-byte timestamp
};

struct LlInst {
    int port = 0;
    gpio_num_t sda = GPIO_NUM_NC;
    gpio_num_t scl = GPIO_NUM_NC;
    uint16_t addr = 0;
    bool marker = false;
    i2c_dev_t *hw = nullptr;
    intr_handle_t intr = nullptr;
    TaskHandle_t task = nullptr;
    StartLog starts;
    LlResults res;

    portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

    // ISR state, guarded by `lock`
    bool addressed = false; // a request byte or our read-address match since the last reload
    bool dirty = false;     // the last reload ran into a busy bus
    uint32_t preload_n = 0; // bytes put in the TX FIFO at the reload
    uint8_t rx[kBuf] = {};
    uint32_t rx_n = 0;
    bool first_seen = false;
    int64_t t_first = 0;
    uint8_t tx[kBuf] = {};
    uint32_t tx_n = 0;
    uint32_t tx_pos = 0;

    // ISR -> task: the request, copied at the read-address match (under `lock`)
    uint8_t req[kBuf] = {};
    uint32_t req_n = 0;
    int64_t req_t_match = 0;
    int64_t req_t_first = 0;
    bool req_first_ok = false;
    std::atomic<uint32_t> req_count{0};
    std::atomic<uint32_t> done_count{0};
    uint32_t req_done = 0;
    uint32_t done_done = 0;
    bool need_reload = false;
    int64_t req_seen_at = 0;

    // task only: its copy of the request, and the next reply being built
    uint8_t treq[kBuf] = {};
    uint32_t treq_n = 0;
    int64_t treq_t_match = 0;
    int64_t treq_t_first = 0;
    bool treq_first_ok = false;
    uint8_t staging[kBuf] = {};
    uint32_t staging_n = 0;

    // reply state
    int64_t last_start = 0; // the exchange start of the last request
    bool have_start = false;
    bool have_cyc_seq = false;
    uint8_t last_cyc_seq = 0;
    uint8_t last_mbx_seq = 0;
    bool pending_mbx = false;
    uint32_t count = 0;
};

struct LlSlave {
    LayoutKind layout_kind = LayoutKind::Servo;
    al::Layout layout;
    bool pack = false;
    bool reset = true; // peripheral reset before each reply (0: TX/RX FIFO reset only)
    StartSrc start = StartSrc::Recv;
    uint32_t clk = 400000;      // the master's nominal SCL, for the recv and byte estimates
    int32_t recv_c = 0;         // µs subtracted on top of the recv estimate's bit time
    int32_t byte_c = 0;         // ... and the byte estimate's
    uint8_t node = 1;
    int count = 1;
    LlInst inst[2];
    TaskHandle_t task_handle = nullptr;
    rtos_util::StoppableTask task;
};

LlSlave *g_ll = nullptr;

void IRAM_ATTR drainRx(LlInst &in)
{
    uint32_t n = 0;
    i2c_ll_get_rxfifo_cnt(in.hw, &n);
    if (n == 0) {
        return;
    }
    uint8_t tmp[kFifo];
    i2c_ll_read_rxfifo(in.hw, tmp, static_cast<uint8_t>(n));
    for (uint32_t i = 0; i < n; ++i) {
        if (in.rx_n < kBuf) {
            in.rx[in.rx_n++] = tmp[i];
        } else {
            ++in.res.rx_overflow;
        }
    }
}

void IRAM_ATTR refillTx(LlInst &in)
{
    uint32_t space = 0;
    i2c_ll_get_txfifo_len(in.hw, &space);
    uint32_t n = in.tx_n - in.tx_pos;
    if (n > space) {
        n = space;
    }
    if (n > 0) {
        i2c_ll_write_txfifo(in.hw, in.tx + in.tx_pos, static_cast<uint8_t>(n));
        in.tx_pos += n;
    }
    if (in.tx_pos >= in.tx_n) {
        i2c_ll_disable_intr_mask(in.hw, I2C_INTR_SLV_TXFIFO_WM);
    }
}

void IRAM_ATTR llIsr(void *arg)
{
    auto *in = static_cast<LlInst *>(arg);
    portENTER_CRITICAL_ISR(&in->lock);
    i2c_dev_t *hw = in->hw;
    uint32_t st = 0;
    i2c_ll_get_intr_mask(hw, &st);
    i2c_ll_clear_intr_mask(hw, st);
    const int64_t now = esp_timer_get_time();
    bool notify = false;

    if ((st & I2C_INTR_SLV_RXFIFO_WM) != 0U) {
        if (!in->first_seen) {
            // The first request byte: the exchange started two bytes ago.
            in->first_seen = true;
            in->addressed = true;
            in->t_first = now;
            i2c_ll_set_rxfifo_full_thr(hw, kFifo / 2);
        }
        drainRx(*in);
    }
    if ((st & I2C_INTR_STRETCH) != 0U) {
        i2c_slave_stretch_cause_t cause;
        i2c_ll_slave_get_stretch_cause(hw, &cause);
        if (cause == I2C_SLAVE_STRETCH_CAUSE_ADDRESS_MATCH) {
            // The master reads: the request is complete. The reply's first
            // bytes are already in the TX FIFO.
            drainRx(*in);
            in->addressed = true;
            memcpy(in->req, in->rx, in->rx_n);
            in->req_n = in->rx_n;
            in->req_t_match = now;
            in->req_t_first = in->t_first;
            in->req_first_ok = in->first_seen;
            in->rx_n = 0;
            refillTx(*in);
            i2c_ll_slave_clear_stretch(hw);
            in->res.stretch_us.add(static_cast<int32_t>(esp_timer_get_time() - now));
            in->req_count.fetch_add(1, std::memory_order_release);
            notify = true;
        } else if (cause == I2C_SLAVE_STRETCH_CAUSE_TX_EMPTY) {
            ++in->res.tx_empty;
            refillTx(*in);
            i2c_ll_slave_clear_stretch(hw);
        } else if (cause == I2C_SLAVE_STRETCH_CAUSE_RX_FULL) {
            drainRx(*in);
            i2c_ll_slave_clear_stretch(hw);
        } else {
            i2c_ll_slave_clear_stretch(hw);
        }
    }
    if ((st & I2C_INTR_SLV_TXFIFO_WM) != 0U) {
        refillTx(*in);
    }
    if ((st & I2C_INTR_SLV_COMPLETE) != 0U) {
        drainRx(*in);
        uint32_t space = 0;
        i2c_ll_get_txfifo_len(hw, &space);
        const bool touched = in->tx_pos != in->preload_n || kFifo - space != in->preload_n;
        if (in->addressed || touched || in->dirty) {
            // Our transfer, or a fault touched the controller: the task reloads.
            if (!in->addressed) {
                ++in->res.touched_stops;
            }
            in->addressed = false;
            in->dirty = false;
            if (i2c_ll_slave_get_read_write_status(hw) == I2C_SLAVE_READ_BY_MASTER) {
                ++in->res.completes;
            } else {
                ++in->res.write_only;
            }
            in->done_count.fetch_add(1, std::memory_order_release);
            notify = true;
        } else {
            ++in->res.other_stops;
        }
    }
    TaskHandle_t task = in->task;
    portEXIT_CRITICAL_ISR(&in->lock);
    if (notify && task != nullptr) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(task, &woken);
        if (woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }
}

/// Set up a freshly reset controller as our slave, with the staged reply
/// preloaded. Called under `lock`, the controller's interrupts masked.
void configure(LlInst &in)
{
    i2c_dev_t *hw = in.hw;
    memcpy(in.tx, in.staging, in.staging_n);
    in.tx_n = in.staging_n;
    i2c_ll_enable_controller_clock(hw, true);
    i2c_ll_set_source_clk(hw, I2C_CLK_SRC_DEFAULT);
    i2c_ll_set_mode(hw, I2C_BUS_MODE_SLAVE);
    i2c_ll_enable_pins_open_drain(hw, true);
    i2c_ll_enable_arbitration(hw, false);
    i2c_ll_set_data_mode(hw, I2C_DATA_MODE_MSB_FIRST, I2C_DATA_MODE_MSB_FIRST);
    i2c_ll_enable_fifo_mode(hw, true);
    i2c_ll_set_slave_addr(hw, in.addr, false);
    i2c_ll_set_tout(hw, I2C_LL_MAX_TIMEOUT);
    i2c_ll_set_txfifo_empty_thr(hw, kFifo / 2);
    i2c_ll_set_rxfifo_full_thr(hw, 1); // the first byte's timestamp
    i2c_ll_set_sda_timing(hw, 10, 10);
    i2c_ll_slave_set_stretch_protect_num(hw, I2C_LL_STRETCH_PROTECT_TIME);
    i2c_ll_slave_enable_scl_stretch(hw, true);
    i2c_ll_update(hw);
    i2c_ll_txfifo_rst(hw);
    i2c_ll_rxfifo_rst(hw);
    i2c_ll_slave_clear_stretch(hw);

    in.rx_n = 0;
    in.first_seen = false;
    in.addressed = false;
    in.tx_pos = 0;
    uint32_t n = in.tx_n < kFifo ? in.tx_n : kFifo;
    i2c_ll_write_txfifo(hw, in.tx, static_cast<uint8_t>(n));
    in.tx_pos = n;
    in.preload_n = n;

    i2c_ll_clear_intr_mask(hw, I2C_LL_INTR_MASK);
    const uint32_t tx_wm = in.tx_pos < in.tx_n ? static_cast<uint32_t>(I2C_INTR_SLV_TXFIFO_WM) : 0U;
    i2c_ll_enable_intr_mask(hw, kEvents | tx_wm);
}

/// Build the next reply into `in.staging` (task only, no lock).
void buildReply(LlSlave &s, LlInst &in)
{
    memset(in.staging, 0, sizeof(in.staging));
    const size_t cyc = s.layout.stateFrameBytes();
    const int64_t t_sample = esp_timer_get_time();
    if (in.marker) {
        gpio_set_level(pins::kMarker, 1);
    }
    al::CyclicState st;
    st.session_id = 0x5A17;
    st.epoch = layoutEpoch(s.layout);
    const uint32_t off = in.have_start ? static_cast<uint32_t>(t_sample - in.last_start) : 0U;
    for (size_t i = 0; i < s.layout.size(); ++i) {
        st.channels[i].count = static_cast<int32_t>(in.count);
        st.channels[i].sample_offset_us = off;
    }
    al::encodeState(s.layout, s.node, in.last_cyc_seq, st, in.staging, cyc);
    in.staging_n = static_cast<uint32_t>(cyc);
    if (s.pack && in.pending_mbx) {
        buildMailbox(in.staging + cyc, kMailboxLen, al::Kind::MailboxReply, s.node, in.last_mbx_seq);
        in.staging_n += static_cast<uint32_t>(kMailboxLen);
    }
    if (in.marker) {
        gpio_set_level(pins::kMarker, 0);
    }
}

/// Build the next reply, reset the controller and preload it.
void reload(LlSlave &s, LlInst &in)
{
    i2c_dev_t *hw = in.hw;
    const int64_t t0 = esp_timer_get_time();
    bool busy = false;
    while (i2c_ll_is_bus_busy(hw)) {
        if (esp_timer_get_time() - t0 > 20000) {
            ++in.res.busy_timeout;
            busy = true;
            break;
        }
    }
    const int64_t t1 = esp_timer_get_time();
    in.res.busy_wait_us.add(static_cast<int32_t>(t1 - t0));
    buildReply(s, in);
    portENTER_CRITICAL(&in.lock);
    if (hw->sr.txfifo_cnt != 0) {
        ++in.res.leftover;
    }
    i2c_ll_disable_intr_mask(hw, I2C_LL_INTR_MASK);
    if (s.reset) {
        PERIPH_RCC_ATOMIC()
        {
            i2c_ll_reset_register(in.port);
        }
    }
    configure(in);
    in.dirty = busy; // reload again at the next STOP, whoever it ends
    portEXIT_CRITICAL(&in.lock);
    in.res.reset_us.add(static_cast<int32_t>(esp_timer_get_time() - t1));
    ++in.res.reloads;
    in.need_reload = false;
}

/// Bit time of `bits` at the nominal clock, in µs.
int64_t bitsUs(const LlSlave &s, uint32_t bits)
{
    return static_cast<int64_t>(bits) * 1000000 / static_cast<int64_t>(s.clk);
}

void handleRequest(LlSlave &s, LlInst &in)
{
    LlResults &r = in.res;
    ++r.exchanges;
    in.need_reload = true;
    in.req_seen_at = esp_timer_get_time();
    const uint8_t *rx = in.treq;
    const size_t len = in.treq_n;

    // Exchange-start estimates against the START edge.
    int64_t edge = 0;
    uint32_t idx = 0;
    const bool have_edge = in.starts.starts.latestBefore(in.treq_t_match, edge, idx);
    const int64_t est_recv = in.treq_t_match - bitsUs(s, static_cast<uint32_t>((len + 2) * 9)) - s.recv_c;
    const int64_t est_byte = in.treq_t_first - bitsUs(s, 18) - s.byte_c;
    if (!in.treq_first_ok) {
        ++r.no_first;
    }
    if (have_edge) {
        r.recv_lat_us.add(static_cast<int32_t>(in.treq_t_match - edge));
        r.recv_err_us.add(static_cast<int32_t>(est_recv - edge));
        if (in.treq_first_ok) {
            r.byte_err_us.add(static_cast<int32_t>(est_byte - edge));
        }
    }
    switch (s.start) {
    case StartSrc::Edge:
        in.have_start = have_edge;
        in.last_start = edge;
        break;
    case StartSrc::Recv:
        in.have_start = true;
        in.last_start = est_recv;
        break;
    case StartSrc::Byte:
        in.have_start = in.treq_first_ok;
        in.last_start = est_byte;
        break;
    }

    const size_t cyc_tx = s.layout.commandFrameBytes();
    const uint8_t kind = len >= 2 ? rx[1] : 0;
    if (kind != static_cast<uint8_t>(al::Kind::CyclicRequest)) {
        ++r.unknown;
        return;
    }
    if (len != cyc_tx && len != cyc_tx + kMailboxLen) {
        ++r.len_odd;
    }
    al::FrameHeader h;
    al::CyclicCommand cmd;
    const al::FrameError e = al::decodeCommand(s.layout, s.node, rx, len, h, cmd);
    if (e == al::FrameError::None && in.have_cyc_seq && h.seq != static_cast<uint8_t>(in.last_cyc_seq + 1U)) {
        ++r.cyc.seq;
    } else {
        countFrame(r.cyc, e);
    }
    if (e == al::FrameError::None) {
        in.have_cyc_seq = true;
        in.last_cyc_seq = h.seq;
    }
    if (len >= cyc_tx + kMailboxLen) {
        al::FrameHeader mh;
        const al::FrameError me = checkMailbox(rx + cyc_tx, kMailboxLen, al::Kind::MailboxRequest, s.node, mh);
        countFrame(r.mbx, me);
        if (me == al::FrameError::None) {
            in.last_mbx_seq = mh.seq;
        }
    }
    in.pending_mbx = e == al::FrameError::None && (cmd.flags & al::command_flag::kMailboxFollows) != 0;
    ++in.count;
}

void llBody(LlSlave &s)
{
    while (!s.task.stopRequested()) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
        for (int i = 0; i < s.count; ++i) {
            LlInst &in = s.inst[i];
            const uint32_t rc = in.req_count.load(std::memory_order_acquire);
            if (rc != in.req_done) {
                in.req_done = rc;
                portENTER_CRITICAL(&in.lock);
                memcpy(in.treq, in.req, in.req_n);
                in.treq_n = in.req_n;
                in.treq_t_match = in.req_t_match;
                in.treq_t_first = in.req_t_first;
                in.treq_first_ok = in.req_first_ok;
                portEXIT_CRITICAL(&in.lock);
                handleRequest(s, in);
            }
            const uint32_t dc = in.done_count.load(std::memory_order_acquire);
            if (dc != in.done_done) {
                in.done_done = dc;
                reload(s, in);
            } else if (in.need_reload && esp_timer_get_time() - in.req_seen_at > kReloadTimeoutUs) {
                ++in.res.timeout_reloads;
                reload(s, in);
            }
        }
    }
}

esp_err_t openInst(LlSlave &s, LlInst &in)
{
    const i2c_signal_conn_t &sig = i2c_periph_signal[in.port];
    for (gpio_num_t pad : {in.sda, in.scl}) {
        gpio_reset_pin(pad);
        gpio_set_level(pad, 1);
        gpio_set_pull_mode(pad, GPIO_PULLUP_ONLY);
        gpio_set_direction(pad, GPIO_MODE_INPUT_OUTPUT_OD);
    }
    esp_rom_gpio_connect_out_signal(in.sda, sig.sda_out_sig, false, false);
    esp_rom_gpio_connect_in_signal(in.sda, sig.sda_in_sig, false);
    esp_rom_gpio_connect_out_signal(in.scl, sig.scl_out_sig, false, false);
    esp_rom_gpio_connect_in_signal(in.scl, sig.scl_in_sig, false);

    PERIPH_RCC_ATOMIC()
    {
        i2c_ll_enable_bus_clock(in.port, true);
        i2c_ll_reset_register(in.port);
    }
    in.hw = I2C_LL_GET_HW(in.port);
    i2c_ll_disable_intr_mask(in.hw, I2C_LL_INTR_MASK);
    esp_err_t err = esp_intr_alloc(sig.irq, ESP_INTR_FLAG_IRAM, llIsr, &in, &in.intr);
    if (err == ESP_OK) {
        buildReply(s, in);
        portENTER_CRITICAL(&in.lock);
        configure(in);
        portEXIT_CRITICAL(&in.lock);
        err = in.starts.attach(in.sda);
    }
    return err;
}

/// Stop the ISR before the task: mask and free the interrupt, drop the task
/// handle it notifies.
void quiesceInst(LlInst &in)
{
    in.starts.detach();
    if (in.hw != nullptr) {
        portENTER_CRITICAL(&in.lock);
        i2c_ll_disable_intr_mask(in.hw, I2C_LL_INTR_MASK);
        in.task = nullptr;
        portEXIT_CRITICAL(&in.lock);
    }
    if (in.intr != nullptr) {
        esp_intr_free(in.intr);
        in.intr = nullptr;
    }
}

void closeInst(LlInst &in)
{
    quiesceInst(in);
    if (in.hw != nullptr) {
        PERIPH_RCC_ATOMIC()
        {
            i2c_ll_enable_bus_clock(in.port, false);
        }
        in.hw = nullptr;
    }
    if (in.sda != GPIO_NUM_NC) {
        gpio_reset_pin(in.sda);
        gpio_reset_pin(in.scl);
    }
}

void printLlInst(const char *name, const LlInst &in)
{
    const LlResults &r = in.res;
    printf("\"%s\":{\"addr\":%u,\"exchanges\":%" PRIu32 ",\"completes\":%" PRIu32 ",\"other_stops\":%" PRIu32 ",\"touched_stops\":%" PRIu32 ",\"write_only\":%" PRIu32
           ",\"reloads\":%" PRIu32 ",\"timeout_reloads\":%" PRIu32 ",\"leftover\":%" PRIu32 ",\"busy_timeout\":%" PRIu32
           ",\"tx_empty\":%" PRIu32 ",\"rx_overflow\":%" PRIu32 ",\"len_odd\":%" PRIu32 ",\"unknown\":%" PRIu32
           ",\"no_first\":%" PRIu32 ",\"sda_falls\":%" PRIu32 ",\"starts\":%" PRIu32 ",",
           name, static_cast<unsigned>(in.addr), r.exchanges, r.completes, r.other_stops, r.touched_stops, r.write_only, r.reloads, r.timeout_reloads, r.leftover, r.busy_timeout,
           r.tx_empty, r.rx_overflow, r.len_odd, r.unknown, r.no_first, in.starts.falls(), in.starts.starts.count());
    r.cyc.print("cyc");
    printf(",");
    r.mbx.print("mbx");
    printf(",");
    r.stretch_us.print("stretch_us");
    printf(",");
    r.reset_us.print("reset_us");
    printf(",");
    r.recv_lat_us.print("recv_lat_us");
    printf(",");
    r.recv_err_us.print("recv_err_us");
    printf(",");
    r.byte_err_us.print("byte_err_us");
    printf(",");
    r.busy_wait_us.print("busy_wait_us");
    printf("}");
}

const char *startName(StartSrc s)
{
    switch (s) {
    case StartSrc::Edge:
        return "edge";
    case StartSrc::Recv:
        return "recv";
    case StartSrc::Byte:
        return "byte";
    }
    return "?";
}

} // namespace

bool i2cLlSlaveRunning() { return g_ll != nullptr; }

bool startI2cLlSlave(const Args &args)
{
    if (g_ll != nullptr) {
        printError("i2c_slave", "already running");
        return false;
    }
    auto s = std::make_unique<LlSlave>();
    if (!parseLayout(args.str("layout", "servo"), s->layout_kind)) {
        printError("i2c_slave", "bad layout");
        return false;
    }
    const char *start = args.str("start", "recv");
    if (strcmp(start, "edge") == 0) {
        s->start = StartSrc::Edge;
    } else if (strcmp(start, "recv") == 0) {
        s->start = StartSrc::Recv;
    } else if (strcmp(start, "byte") == 0) {
        s->start = StartSrc::Byte;
    } else {
        printError("i2c_slave", "start is edge, recv or byte");
        return false;
    }
    s->pack = args.u32("pack", 0) != 0;
    s->reset = args.u32("rst", 1) != 0;
    s->clk = args.u32("clk", 400000);
    s->recv_c = static_cast<int32_t>(strtol(args.str("recv_c", "0"), nullptr, 10));
    s->byte_c = static_cast<int32_t>(strtol(args.str("byte_c", "0"), nullptr, 10));
    s->node = static_cast<uint8_t>(args.u32("node", 1));
    s->count = args.u32("both", 0) != 0 ? 2 : 1;
    s->layout = makeLayout(s->layout_kind);
    if (s->clk < 10000 || s->clk > 1000000) {
        printError("i2c_slave", "clk out of range");
        return false;
    }
    const uint32_t prio = args.u32("prio", 20);

    gpio_reset_pin(pins::kMarker);
    gpio_set_direction(pins::kMarker, GPIO_MODE_OUTPUT);
    gpio_set_level(pins::kMarker, 0);

    s->inst[0].port = 0;
    s->inst[0].sda = pins::kSdaA;
    s->inst[0].scl = pins::kSclA;
    s->inst[0].marker = true;
    s->inst[1].port = 1;
    s->inst[1].sda = pins::kSdaB;
    s->inst[1].scl = pins::kSclB;
    for (int i = 0; i < 2; ++i) {
        s->inst[i].addr = kAddr[i];
        s->inst[i].starts.idle_us = args.u32("idle", kIdleUsDefault);
    }

    LlSlave *sp = s.get();
    esp_err_t err = s->task.start("i2c_ll_slave", 6144, prio, [sp] { llBody(*sp); }, 1);
    for (int i = 0; err == ESP_OK && i < 20 && s->task_handle == nullptr; ++i) {
        s->task_handle = xTaskGetHandle("i2c_ll_slave");
        if (s->task_handle == nullptr) {
            vTaskDelay(1);
        }
    }
    if (err == ESP_OK && s->task_handle == nullptr) {
        err = ESP_ERR_NOT_FOUND;
    }
    for (int i = 0; i < s->count && err == ESP_OK; ++i) {
        s->inst[i].task = s->task_handle;
        err = openInst(*s, s->inst[i]);
    }
    if (err != ESP_OK) {
        for (auto &in : s->inst) {
            quiesceInst(in);
        }
        s->task.stop();
        for (auto &in : s->inst) {
            closeInst(in);
        }
        gpio_reset_pin(pins::kMarker);
        printError("i2c_slave setup", esp_err_to_name(err));
        return false;
    }
    g_ll = s.release();
    printf("{\"started\":\"i2c_slave\",\"drv\":\"ll\",\"layout\":\"%s\",\"pack\":%d,\"rst\":%d,\"start\":\"%s\","
           "\"instances\":%d}\n",
           layoutName(g_ll->layout_kind), g_ll->pack ? 1 : 0, g_ll->reset ? 1 : 0, startName(g_ll->start), g_ll->count);
    return true;
}

void stopI2cLlSlave()
{
    if (g_ll == nullptr) {
        printError("i2c_slave", "not running");
        return;
    }
    std::unique_ptr<LlSlave> s(g_ll);
    g_ll = nullptr;
    for (auto &in : s->inst) {
        quiesceInst(in);
    }
    s->task.stop();
    for (auto &in : s->inst) {
        closeInst(in);
    }
    gpio_reset_pin(pins::kMarker);
    printf("{\"test\":\"i2c_slave\",\"drv\":\"ll\",\"layout\":\"%s\",\"pack\":%d,\"rst\":%d,\"start\":\"%s\","
           "\"clk\":%" PRIu32 ",",
           layoutName(s->layout_kind), s->pack ? 1 : 0, s->reset ? 1 : 0, startName(s->start), s->clk);
    printLlInst("a", s->inst[0]);
    if (s->count > 1) {
        printf(",");
        printLlInst("b", s->inst[1]);
    }
    printf("}\n");
}

void holdI2cLlLine(const Args &args)
{
    const uint32_t i = args.u32("inst", 0);
    const bool sda = strcmp(args.str("line", "sda"), "sda") == 0;
    const uint32_t ms = args.u32("ms", 50);
    if (g_ll == nullptr || i >= static_cast<uint32_t>(g_ll->count) || ms > 5000) {
        printError("i2c_hold", "not running, or bad inst or ms");
        return;
    }
    const LlInst &in = g_ll->inst[i];
    const i2c_signal_conn_t &sig = i2c_periph_signal[in.port];
    const gpio_num_t pad = sda ? in.sda : in.scl;
    const uint32_t out_sig = sda ? sig.sda_out_sig : sig.scl_out_sig;
    const int64_t t0 = esp_timer_get_time();
    holdLow(pad, out_sig, true);
    vTaskDelay(pdMS_TO_TICKS(ms));
    holdLow(pad, out_sig, false);
    printf("{\"held\":\"%s\",\"inst\":%" PRIu32 ",\"ms\":%" PRId64 "}\n", sda ? "sda" : "scl", i,
           (esp_timer_get_time() - t0) / 1000);
}

} // namespace spike

// I2C side of the spike.
//
// Master (DriveLink side): `i2c_master` on I2C0, SDA 8 / SCL 9 (pair A). Its
// SDA and SCL outputs are also routed to pads 4/5 (pair B), so both slaves
// see every START and address; before each transfer the master's inputs are
// routed from the addressed slave's pair (no breadboard to join the lines).
// One exchange = i2c_master_transmit_receive (write, repeated start, read),
// in a TaskTimer loop, as `bus.i2c` will do (design §4.3).
//
// Slave (aux side): the IDF v5.5.2 slave driver v2, instance A on I2C0 (8/9)
// and optionally B on I2C1 (4/5). Modes:
//   req  the reply is written from a task when the master asks for it
//        (on_request); the slave stretches SCL until then (the driver's own
//        flow).
//   pre  the reply is written after the previous exchange (preloaded) and
//        the address-match stretch is cleared straight from on_request.
// The exchange start is the first SDA falling edge after the bus was idle
// (a GPIO interrupt on the slave's own SDA pad), which also sees STARTs
// aimed at the other address.

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2c_slave.h"
#include "esp_attr.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/i2c_ll.h"
#include "soc/gpio_sig_map.h"
#include "soc/i2c_periph.h"

#include "frames.hpp"
#include "edges.hpp"
#include "pins.hpp"
#include "stats.hpp"
#include "stoppable_task.hpp"
#include "task_timer.hpp"
#include "tests.hpp"

namespace spike {
namespace {

constexpr size_t kMailboxLen = al::kMailboxFrameBytes; // no padding on I2C
constexpr size_t kBufLen = 192;
constexpr uint32_t kIdleUsDefault = 500; // SDA quiet this long before a falling edge = a new START
constexpr uint16_t kAddrA = 0x28;
constexpr uint16_t kAddrB = 0x29;

/// SDA falling edges with an idle filter: `starts` keeps the first fall after
/// at least `idle_us` without one (a START after an idle bus; repeated starts
/// and data bits fall inside a transfer and don't count).
class StartLog {
public:
    void reset()
    {
        m_last = 0;
        m_falls.store(0, std::memory_order_relaxed);
        starts.reset();
    }

    void IRAM_ATTR onFall(int64_t t)
    {
        if (m_last == 0 || t - m_last > idle_us) {
            starts.push(t);
        }
        m_last = t;
        m_falls.fetch_add(1, std::memory_order_relaxed);
    }

    uint32_t falls() const { return m_falls.load(std::memory_order_relaxed); }

    esp_err_t attach(gpio_num_t pin)
    {
        m_pin = pin;
        esp_err_t err = gpio_input_enable(pin);
        if (err == ESP_OK) {
            err = gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
        }
        if (err == ESP_OK) {
            err = gpio_isr_handler_add(pin, &StartLog::isr, this);
        }
        if (err == ESP_OK) {
            err = gpio_intr_enable(pin);
        }
        return err;
    }

    void detach()
    {
        if (m_pin != GPIO_NUM_NC) {
            gpio_intr_disable(m_pin);
            gpio_isr_handler_remove(m_pin);
            m_pin = GPIO_NUM_NC;
        }
    }

    EdgeLog starts;
    int64_t idle_us = kIdleUsDefault;

private:
    static void IRAM_ATTR isr(void *arg) { static_cast<StartLog *>(arg)->onFall(esp_timer_get_time()); }

    int64_t m_last = 0;
    std::atomic<uint32_t> m_falls{0};
    gpio_num_t m_pin = GPIO_NUM_NC;
};

/// Route a pad to an I2C output signal, open drain, with the internal pull-up.
void routeOut(gpio_num_t pad, uint32_t sig)
{
    gpio_set_pull_mode(pad, GPIO_PULLUP_ONLY);
    gpio_set_direction(pad, GPIO_MODE_INPUT_OUTPUT_OD);
    esp_rom_gpio_connect_out_signal(pad, sig, false, false);
}

/// Drive a pad low (open drain) or give it back to `sig`.
void holdLow(gpio_num_t pad, uint32_t sig, bool hold)
{
    if (hold) {
        esp_rom_gpio_connect_out_signal(pad, SIG_GPIO_OUT_IDX, false, false);
        gpio_set_level(pad, 0);
    } else {
        gpio_set_level(pad, 1);
        esp_rom_gpio_connect_out_signal(pad, sig, false, false);
    }
}

// ---------------------------------------------------------------------------
// Master

struct Peer {
    i2c_master_dev_handle_t dev = nullptr;
    gpio_num_t sda = GPIO_NUM_NC;
    gpio_num_t scl = GPIO_NUM_NC;
    FrameCounts cyc;
    FrameCounts mbx;
    bool have_prev_cyc = false;
    uint8_t prev_cyc_seq = 0;
    bool have_prev_mbx = false;
    uint8_t prev_mbx_seq = 0;
    uint32_t ok = 0;
    uint32_t timeout = 0;
    uint32_t fail = 0; // NACK or other driver failure
    uint32_t other = 0;
    esp_err_t last_other = ESP_OK;
};

struct MResults {
    Hist xfer_us{0, 8};       // one transmit_receive, cyclic (or packed)
    Hist xfer_mbx_us{0, 8};   // a back-to-back mailbox transmit_receive
    Hist over_us{-1024, 4};   // xfer minus the bit-time estimate
    Hist soff_edge_us{-1024}; // converted sample time - marker, start = SDA START edge
    Hist soff_q_us{-1024};    // converted sample time - marker, start = call time
    Hist start_lat_us{0};     // call -> SDA START edge
    Hist recovery_ms{0};      // first failed exchange -> next good one
    // The slowest transfers (over the estimate by > 500 µs): tick, µs over,
    // and the call time within the second.
    static constexpr int kSlow = 8;
    uint32_t slow = 0;
    uint32_t slow_tick[kSlow] = {};
    int32_t slow_over[kSlow] = {};
    int32_t slow_phase_us[kSlow] = {};
    uint32_t ticks = 0;
    uint32_t overruns = 0;
    uint32_t resets = 0;
    uint32_t reset_fail = 0;
    uint32_t short_reads = 0;
    uint32_t marker_missing = 0;
    uint32_t aborts = 0;
    // The first bad cyclic replies: tick and the bytes read.
    static constexpr int kBad = 4;
    static constexpr int kBadBytes = 16;
    uint32_t bad = 0;
    uint32_t bad_tick[kBad] = {};
    uint8_t bad_rx[kBad][kBadBytes] = {};
};

struct Master {
    uint32_t hz = 100;
    uint32_t clk = 400000;
    uint32_t n = 1000;
    uint32_t mbx_every = 0;
    bool pack = false;
    bool both = false;
    uint32_t short_every = 0;
    bool short_reset = false; // reset the master's controller after each short read
    uint32_t tmo_ms = 30; // at least 2 FreeRTOS ticks: the driver rounds down to ticks
    uint32_t abort_at = 0;  // tick at which SCL is forced low mid-transfer
    uint32_t abort_ms = 20; // for this long
    uint32_t abort_us = 100; // this long after the transfer starts
    uint8_t node = 1;
    LayoutKind layout_kind = LayoutKind::Servo;
    al::Layout layout;
    size_t cyc_tx = 0;
    size_t cyc_rx = 0;

    i2c_master_bus_handle_t bus = nullptr;
    Peer peers[2];
    uint8_t tx[kBufLen] = {};
    uint8_t rx[kBufLen] = {};
    uint8_t cyc_seq = 0;
    uint8_t mbx_seq = 0;
    bool announced = false;
    bool failing = false;
    int64_t fail_since = 0;
    int64_t prev_start_q = 0;   // A's previous cyclic exchange: call time
    int64_t prev_start_edge = 0; // ... and its START edge
    bool have_prev_start = false;
    uint32_t last_marker_n = 0;

    StartLog sda_starts; // the master's own SDA pad (pair A)
    EdgeLog marker;
    esp_timer_handle_t abort_timer = nullptr;
    std::unique_ptr<MResults> res;
    rtos_util::StoppableTask task;
    rtos_util::TaskTimer timer;
};

void routeInputs(const Master &m, const Peer &p)
{
    (void)m;
    esp_rom_gpio_connect_in_signal(p.sda, i2c_periph_signal[0].sda_in_sig, false);
    esp_rom_gpio_connect_in_signal(p.scl, i2c_periph_signal[0].scl_in_sig, false);
}

void routeMirror()
{
    routeOut(pins::kSdaB, i2c_periph_signal[0].sda_out_sig);
    routeOut(pins::kSclB, i2c_periph_signal[0].scl_out_sig);
}

/// Bit time of one write-then-read exchange: START, address+W, the write,
/// repeated START, address+R, the read, STOP (9 clocks a byte).
uint32_t estimateUs(const Master &m, size_t tx, size_t rx)
{
    const uint64_t clocks = 9U * (2U + tx + rx) + 3U;
    return static_cast<uint32_t>(clocks * 1000000U / m.clk);
}

void IRAM_ATTR abortTimer(void *arg)
{
    (void)arg;
    holdLow(pins::kSclA, i2c_periph_signal[0].scl_out_sig, true);
    holdLow(pins::kSclB, i2c_periph_signal[0].scl_out_sig, true);
}

void countErr(Peer &p, esp_err_t err)
{
    if (err == ESP_OK) {
        ++p.ok;
    } else if (err == ESP_ERR_TIMEOUT) {
        ++p.timeout;
    } else if (err == ESP_FAIL || err == ESP_ERR_INVALID_RESPONSE) {
        ++p.fail;
    } else {
        ++p.other;
        p.last_other = err;
    }
}

void checkMbxReply(Master &m, Peer &p, const uint8_t *rx, uint8_t sent_seq)
{
    al::FrameHeader h;
    const al::FrameError e = checkMailbox(rx, kMailboxLen, al::Kind::MailboxReply, m.node, h);
    if (e == al::FrameError::None && p.have_prev_mbx && h.seq != p.prev_mbx_seq) {
        ++p.mbx.seq;
    } else {
        countFrame(p.mbx, e);
    }
    p.have_prev_mbx = true;
    p.prev_mbx_seq = sent_seq;
}

/// One exchange with peer `pi`; returns true if the transfer itself succeeded.
bool exchange(Master &m, int pi, bool with_mbx_packed, bool mbx_next, bool short_read)
{
    MResults &r = *m.res;
    Peer &p = m.peers[pi];
    memset(m.tx, 0, sizeof(m.tx));
    memset(m.rx, 0, sizeof(m.rx));
    al::CyclicCommand cmd;
    cmd.epoch = layoutEpoch(m.layout);
    cmd.arm_gen = 1;
    cmd.flags = mbx_next ? al::command_flag::kMailboxFollows : 0;
    for (size_t i = 0; i < m.layout.size(); ++i) {
        cmd.channels[i].duty = 100;
        cmd.channels[i].output_us = 1500;
        cmd.channels[i].fallback_us = 1500;
    }
    const uint8_t seq = m.cyc_seq;
    al::encodeCommand(m.layout, m.node, seq, cmd, m.tx, m.cyc_tx);
    size_t txn = m.cyc_tx;
    size_t rxn = m.cyc_rx;
    const uint8_t mseq = m.mbx_seq;
    if (with_mbx_packed) {
        buildMailbox(m.tx + m.cyc_tx, kMailboxLen, al::Kind::MailboxRequest, m.node, mseq);
        txn += kMailboxLen;
        rxn += kMailboxLen;
    }
    if (short_read) {
        rxn = 3; // leave the rest of the reply in the slave's TX FIFO
        ++r.short_reads;
    }
    routeInputs(m, p);
    int64_t marker_t = 0;
    const bool marker_valid = pi == 0 && m.marker.last(marker_t);
    const uint32_t marker_n = m.marker.count();
    const uint32_t starts_before = m.sda_starts.starts.count();

    if (m.abort_at != 0 && r.ticks == m.abort_at && pi == 0) {
        esp_timer_start_once(m.abort_timer, m.abort_us);
        ++r.aborts;
    }
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err =
        i2c_master_transmit_receive(p.dev, m.tx, txn, m.rx, rxn, static_cast<int>(m.tmo_ms));
    const int64_t t1 = esp_timer_get_time();
    countErr(p, err);
    if (m.abort_at != 0 && r.ticks == m.abort_at && pi == 0) {
        // Keep SCL low for abort_ms in all, then let go.
        const int64_t until = t0 + static_cast<int64_t>(m.abort_ms) * 1000;
        while (esp_timer_get_time() < until) {
            vTaskDelay(1);
        }
        holdLow(pins::kSclA, i2c_periph_signal[0].scl_out_sig, false);
        holdLow(pins::kSclB, i2c_periph_signal[0].scl_out_sig, false);
    }
    if (err != ESP_OK) {
        if (!m.failing) {
            m.failing = true;
            m.fail_since = t0;
        }
        // Clock the bus free (9 pulses and a STOP) and reset the controller.
        ++r.resets;
        if (i2c_master_bus_reset(m.bus) != ESP_OK) {
            ++r.reset_fail;
        }
        routeMirror();
        return false;
    }
    if (m.failing) {
        m.failing = false;
        r.recovery_ms.add(static_cast<int32_t>((t1 - m.fail_since) / 1000));
    }
    r.xfer_us.add(static_cast<int32_t>(t1 - t0));
    if (!short_read) {
        const int32_t over = static_cast<int32_t>(t1 - t0) - static_cast<int32_t>(estimateUs(m, txn, rxn));
        r.over_us.add(over);
        if (over > 500) {
            if (r.slow < static_cast<uint32_t>(MResults::kSlow)) {
                r.slow_tick[r.slow] = r.ticks;
                r.slow_over[r.slow] = over;
                r.slow_phase_us[r.slow] = static_cast<int32_t>(t0 % 1000000);
            }
            ++r.slow;
        }
    }

    int64_t edge = 0;
    const bool have_edge = pi == 0 && m.sda_starts.starts.count() > starts_before &&
                           m.sda_starts.starts.get(starts_before, edge);
    if (have_edge) {
        r.start_lat_us.add(static_cast<int32_t>(edge - t0));
    }

    if (short_read) {
        // The reply was cut short; the slave got the whole request, so the
        // next reply must carry this sequence (and start at its first byte).
        p.have_prev_cyc = true;
        p.prev_cyc_seq = seq;
        if (with_mbx_packed) {
            p.have_prev_mbx = true;
            p.prev_mbx_seq = mseq;
        }
        if (pi == 0) {
            m.prev_start_q = t0;
            m.prev_start_edge = have_edge ? edge : 0;
            m.have_prev_start = true;
        }
        if (m.short_reset) {
            // Rule out the master's own controller as the keeper of a stale byte.
            ++r.resets;
            if (i2c_master_bus_reset(m.bus) != ESP_OK) {
                ++r.reset_fail;
            }
            routeMirror();
        }
        return true;
    }
    al::FrameHeader h;
    al::CyclicState st;
    const al::FrameError e = al::decodeState(m.layout, m.node, m.rx, m.cyc_rx, h, st);
    if (e == al::FrameError::None && p.have_prev_cyc && h.seq != p.prev_cyc_seq) {
        ++p.cyc.seq;
    } else {
        countFrame(p.cyc, e);
    }
    if (e != al::FrameError::None) {
        if (r.bad < static_cast<uint32_t>(MResults::kBad)) {
            r.bad_tick[r.bad] = r.ticks;
            memcpy(r.bad_rx[r.bad], m.rx, MResults::kBadBytes);
        }
        ++r.bad;
    }
    p.have_prev_cyc = true;
    p.prev_cyc_seq = seq;
    if (with_mbx_packed) {
        checkMbxReply(m, p, m.rx + m.cyc_rx, mseq);
    }

    // sample_offset_us end to end, for slave A (it drives the marker), with a
    // layout that has an encoder (raw or max). The offset in this reply is
    // from the start of A's previous cyclic exchange.
    const int enc = firstEncoder(m.layout);
    if (pi == 0 && e == al::FrameError::None && m.have_prev_start && enc >= 0) {
        if (marker_valid && marker_n != m.last_marker_n) {
            m.last_marker_n = marker_n;
            const int64_t off = st.channels[static_cast<size_t>(enc)].sample_offset_us;
            if (m.prev_start_edge != 0) {
                r.soff_edge_us.add(static_cast<int32_t>(m.prev_start_edge + off - marker_t));
            }
            r.soff_q_us.add(static_cast<int32_t>(m.prev_start_q + off - marker_t));
        } else if (enc >= 0) {
            ++r.marker_missing;
        }
    }
    if (pi == 0) {
        m.prev_start_q = t0;
        m.prev_start_edge = have_edge ? edge : 0;
        m.have_prev_start = true;
    }
    return true;
}

bool mailboxExchange(Master &m, int pi)
{
    MResults &r = *m.res;
    Peer &p = m.peers[pi];
    memset(m.tx, 0, sizeof(m.tx));
    memset(m.rx, 0, sizeof(m.rx));
    const uint8_t mseq = m.mbx_seq;
    buildMailbox(m.tx, kMailboxLen, al::Kind::MailboxRequest, m.node, mseq);
    routeInputs(m, p);
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err =
        i2c_master_transmit_receive(p.dev, m.tx, kMailboxLen, m.rx, kMailboxLen, static_cast<int>(m.tmo_ms));
    const int64_t t1 = esp_timer_get_time();
    countErr(p, err);
    if (err != ESP_OK) {
        ++r.resets;
        if (i2c_master_bus_reset(m.bus) != ESP_OK) {
            ++r.reset_fail;
        }
        routeMirror();
        return false;
    }
    r.xfer_mbx_us.add(static_cast<int32_t>(t1 - t0));
    checkMbxReply(m, p, m.rx, mseq);
    return true;
}

void masterBody(Master &m)
{
    MResults &r = *m.res;
    while (!m.task.stopRequested() && r.ticks < m.n) {
        const uint32_t woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        if (woke == 0 || m.task.stopRequested()) {
            continue;
        }
        if (woke > 1) {
            r.overruns += woke - 1;
        }
        ++r.ticks;
        const uint32_t k = r.ticks;
        const bool mbx_now = m.announced;
        const bool mbx_next = m.mbx_every != 0 && ((k + 1U) % m.mbx_every) == 0;
        const bool short_read = m.short_every != 0 && (k % m.short_every) == 0;
        const int peers = m.both ? 2 : 1;
        for (int pi = 0; pi < peers; ++pi) {
            const bool ok = exchange(m, pi, m.pack && mbx_now, mbx_next, short_read);
            if (ok && mbx_now && !m.pack && !short_read) {
                mailboxExchange(m, pi);
            }
        }
        ++m.cyc_seq;
        if (mbx_now) {
            ++m.mbx_seq;
        }
        m.announced = mbx_next;
    }
}

void printPeer(const char *name, const Peer &p)
{
    printf("\"%s\":{\"ok\":%" PRIu32 ",\"timeout\":%" PRIu32 ",\"fail\":%" PRIu32 ",\"other\":%" PRIu32 ",\"last_other\":\"%s\",", name,
           p.ok, p.timeout, p.fail, p.other, esp_err_to_name(p.last_other));
    p.cyc.print("cyc");
    printf(",");
    p.mbx.print("mbx");
    printf("}");
}

} // namespace

void runI2cMaster(const Args &args)
{
    auto m = std::make_unique<Master>();
    m->hz = args.u32("hz", 100);
    m->clk = args.u32("clk", 400000);
    m->n = args.u32("n", 1000);
    m->mbx_every = args.u32("mbx", 0);
    m->pack = args.u32("pack", 0) != 0;
    m->both = args.u32("both", 0) != 0;
    m->short_every = args.u32("short", 0);
    m->short_reset = args.u32("short_reset", 0) != 0;
    m->tmo_ms = args.u32("tmo", 30);
    m->abort_at = args.u32("abort_at", 0);
    m->abort_ms = args.u32("abort_ms", 20);
    m->abort_us = args.u32("abort_us", 100);
    m->node = static_cast<uint8_t>(args.u32("node", 1));
    if (!parseLayout(args.str("layout", "servo"), m->layout_kind) || m->hz == 0 || m->hz > 1000 ||
        m->clk < 10000 || m->clk > 1000000) {
        printError("i2c_master", "bad layout, hz or clk");
        return;
    }
    m->layout = makeLayout(m->layout_kind);
    m->cyc_tx = m->layout.commandFrameBytes();
    m->cyc_rx = m->layout.stateFrameBytes();
    if (m->cyc_tx + kMailboxLen > kBufLen || m->cyc_rx + kMailboxLen > kBufLen) {
        printError("i2c_master", "layout too long");
        return;
    }
    m->res = std::make_unique<MResults>();

    i2c_master_bus_config_t bc{};
    bc.i2c_port = I2C_NUM_0;
    bc.sda_io_num = pins::kSdaA;
    bc.scl_io_num = pins::kSclA;
    bc.clk_source = I2C_CLK_SRC_DEFAULT;
    bc.glitch_ignore_cnt = 7;
    bc.trans_queue_depth = 0;
    bc.flags.enable_internal_pullup = 1;
    esp_err_t err = i2c_new_master_bus(&bc, &m->bus);
    if (err != ESP_OK) {
        printError("i2c_new_master_bus", esp_err_to_name(err));
        return;
    }
    const uint16_t addrs[2] = {kAddrA, kAddrB};
    for (int i = 0; i < 2 && err == ESP_OK; ++i) {
        i2c_device_config_t dc{};
        dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dc.device_address = addrs[i];
        dc.scl_speed_hz = m->clk;
        err = i2c_master_bus_add_device(m->bus, &dc, &m->peers[i].dev);
    }
    m->peers[0].sda = pins::kSdaA;
    m->peers[0].scl = pins::kSclA;
    m->peers[1].sda = pins::kSdaB;
    m->peers[1].scl = pins::kSclB;
    routeMirror();
    m->sda_starts.idle_us = args.u32("idle", kIdleUsDefault);
    if (err == ESP_OK && args.u32("starts", 1) != 0) {
        err = m->sda_starts.attach(pins::kSdaA);
    }
    if (err == ESP_OK) {
        gpio_reset_pin(pins::kMarker);
        gpio_set_direction(pins::kMarker, GPIO_MODE_INPUT);
        gpio_set_pull_mode(pins::kMarker, GPIO_PULLDOWN_ONLY);
        err = m->marker.attach(pins::kMarker, GPIO_INTR_POSEDGE);
    }
    if (err == ESP_OK) {
        esp_timer_create_args_t ta{};
        ta.callback = abortTimer;
        ta.dispatch_method = ESP_TIMER_TASK;
        ta.name = "i2c_abort";
        err = esp_timer_create(&ta, &m->abort_timer);
    }
    Master *mp = m.get();
    if (err == ESP_OK) {
        err = m->task.start("i2c_master", 6144, 10, [mp] { masterBody(*mp); }, static_cast<BaseType_t>(args.u32("core", 1)));
    }
    if (err == ESP_OK) {
        err = m->timer.create(m->task, "i2c_master");
    }
    if (err == ESP_OK) {
        err = m->timer.start(1000000U / m->hz);
    }
    if (err == ESP_OK) {
        const int64_t limit = esp_timer_get_time() + static_cast<int64_t>(m->n) * 1000000 / m->hz + 10000000;
        while (m->res->ticks < m->n && esp_timer_get_time() < limit) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    } else {
        printError("i2c_master setup", esp_err_to_name(err));
    }
    m->timer.destroy();
    m->task.stop();
    m->sda_starts.detach();
    m->marker.detach();
    if (m->abort_timer != nullptr) {
        esp_timer_stop(m->abort_timer);
        esp_timer_delete(m->abort_timer);
    }
    if (err == ESP_OK) {
        const MResults &r = *m->res;
        printf("{\"test\":\"i2c_master\",\"hz\":%" PRIu32 ",\"clk\":%" PRIu32 ",\"layout\":\"%s\",\"cyc_tx\":%u,"
               "\"cyc_rx\":%u,\"mbx_every\":%" PRIu32 ",\"pack\":%d,\"both\":%d,\"short\":%" PRIu32
               ",\"ticks\":%" PRIu32 ",\"overruns\":%" PRIu32 ",\"resets\":%" PRIu32 ",\"reset_fail\":%" PRIu32
               ",\"short_reads\":%" PRIu32 ",\"aborts\":%" PRIu32 ",\"sda_falls\":%" PRIu32 ",\"sda_starts\":%" PRIu32
               ",\"markers\":%" PRIu32 ",\"marker_missing\":%" PRIu32 ",\"est_cyc_us\":%" PRIu32 ",",
               m->hz, m->clk, layoutName(m->layout_kind), static_cast<unsigned>(m->cyc_tx),
               static_cast<unsigned>(m->cyc_rx), m->mbx_every, m->pack ? 1 : 0, m->both ? 1 : 0, m->short_every,
               r.ticks, r.overruns, r.resets, r.reset_fail, r.short_reads, r.aborts, m->sda_starts.falls(),
               m->sda_starts.starts.count(), m->marker.count(), r.marker_missing,
               estimateUs(*m, m->cyc_tx, m->cyc_rx));
        printPeer("a", m->peers[0]);
        printf(",");
        printPeer("b", m->peers[1]);
        printf(",");
        r.xfer_us.print("xfer_us");
        printf(",");
        r.xfer_mbx_us.print("xfer_mbx_us");
        printf(",");
        r.over_us.print("over_us");
        printf(",");
        r.start_lat_us.print("start_lat_us");
        printf(",");
        r.soff_edge_us.print("soff_edge_us");
        printf(",");
        r.soff_q_us.print("soff_q_us");
        printf(",");
        r.recovery_ms.print("recovery_ms");
        printf(",\"slow\":%" PRIu32 ",\"slow_list\":[", r.slow);
        for (uint32_t i = 0; i < r.slow && i < static_cast<uint32_t>(MResults::kSlow); ++i) {
            printf("%s[%" PRIu32 ",%" PRId32 ",%" PRId32 "]", i == 0 ? "" : ",", r.slow_tick[i], r.slow_over[i],
                   r.slow_phase_us[i]);
        }
        printf("],\"bad_list\":[");
        for (uint32_t i = 0; i < r.bad && i < static_cast<uint32_t>(MResults::kBad); ++i) {
            printf("%s[%" PRIu32 ",\"", i == 0 ? "" : ",", r.bad_tick[i]);
            for (int b = 0; b < MResults::kBadBytes; ++b) {
                printf("%02x", r.bad_rx[i][b]);
            }
            printf("\"]");
        }
        printf("]}\n");
    }
    for (auto &p : m->peers) {
        if (p.dev != nullptr) {
            i2c_master_bus_rm_device(p.dev);
        }
    }
    i2c_del_master_bus(m->bus);
    for (gpio_num_t pad : {pins::kSdaA, pins::kSclA, pins::kSdaB, pins::kSclB}) {
        gpio_reset_pin(pad);
    }
}

// ---------------------------------------------------------------------------
// Slave (driver v2)

namespace {

enum class Mode : uint8_t { Req, Pre };

struct SResults {
    FrameCounts cyc;
    FrameCounts mbx;
    Hist stretch_us{0};   // on_request -> reply written / stretch cleared
    Hist recv_lat_us{0};  // START edge -> on_receive (the request in hand)
    Hist busy_wait_us{0}; // end of the read the task waited for before preloading
    Hist leftover{0};     // bytes still in the TX FIFO before the next reply (pre mode)
    Hist reopen_us{0, 4}; // flush=3/4: delete and re-create the slave device
    uint32_t exchanges = 0;
    uint32_t requests = 0;
    uint32_t write_err = 0;
    uint32_t write_short = 0;
    uint32_t busy_timeout = 0;
    uint32_t unknown = 0;
    uint32_t len_odd = 0;
    uint32_t rx_overflow = 0;
    uint32_t reopens = 0; // flush=3: the device deleted and re-created
};

struct Inst {
    int port = 0;
    gpio_num_t sda = GPIO_NUM_NC;
    gpio_num_t scl = GPIO_NUM_NC;
    uint16_t addr = 0;
    bool marker = false; // this instance pulses the marker
    i2c_slave_dev_handle_t dev = nullptr;
    StartLog starts;
    SResults res;

    // ISR -> task
    uint8_t rx[kBufLen] = {};
    volatile uint32_t rx_len = 0;
    volatile int64_t t_recv = 0;
    volatile int64_t t_req = 0;
    std::atomic<uint32_t> recv_count{0};
    std::atomic<uint32_t> req_count{0};
    uint32_t recv_done = 0;
    uint32_t req_done = 0;

    // reply state
    uint8_t reply[kBufLen] = {};
    size_t reply_len = 0;
    bool have_cyc_seq = false;
    uint8_t last_cyc_seq = 0;
    bool have_mbx_seq = false;
    uint8_t last_mbx_seq = 0;
    bool pending_mbx = false; // the last command announced a mailbox exchange
    bool next_is_mbx = false; // back to back: the next reply is the mailbox one
    uint32_t count = 0;
};

struct Slave {
    Mode mode = Mode::Pre;
    bool pack = false;
    // After a partial read. On the S3 the v2 driver's i2c_slave_write keeps
    // leftover bytes (its dirty-FIFO reset is only built for targets that
    // can't read the stretch cause), and the TX path stays one byte behind.
    // 0: nothing; 1: reset the TX FIFO before each reply; 2: also reset the
    // controller FSM when bytes were left; 3 (pre mode): delete and re-create
    // the slave device when bytes were left; 4 (pre mode): re-create it
    // before every reply.
    uint32_t flush = 0;
    uint8_t node = 1;
    LayoutKind layout_kind = LayoutKind::Servo;
    al::Layout layout;
    Inst inst[2];
    int count = 1;
    TaskHandle_t task_handle = nullptr;
    rtos_util::StoppableTask task;
};

Slave *g_i2c = nullptr;

bool IRAM_ATTR onReceive(i2c_slave_dev_handle_t, const i2c_slave_rx_done_event_data_t *e, void *arg)
{
    auto *in = static_cast<Inst *>(arg);
    const uint32_t n = e->length < kBufLen ? e->length : kBufLen;
    if (e->length > kBufLen) {
        ++in->res.rx_overflow;
    }
    memcpy(in->rx, e->buffer, n);
    in->rx_len = n;
    in->t_recv = esp_timer_get_time();
    in->recv_count.fetch_add(1, std::memory_order_release);
    BaseType_t woken = pdFALSE;
    if (g_i2c != nullptr && g_i2c->task_handle != nullptr) {
        vTaskNotifyGiveFromISR(g_i2c->task_handle, &woken);
    }
    return woken == pdTRUE;
}

bool IRAM_ATTR onRequest(i2c_slave_dev_handle_t, const i2c_slave_request_event_data_t *, void *arg)
{
    auto *in = static_cast<Inst *>(arg);
    const int64_t now = esp_timer_get_time();
    in->t_req = now;
    if (g_i2c != nullptr && g_i2c->mode == Mode::Pre) {
        // The reply is already in the TX FIFO: let the master clock it out.
        i2c_ll_slave_clear_stretch(I2C_LL_GET_HW(in->port));
        in->res.stretch_us.add(static_cast<int32_t>(esp_timer_get_time() - now));
    } else if (g_i2c != nullptr && g_i2c->flush) {
        // Req mode: SCL is stretched and the reply not written yet, so
        // whatever the FIFO holds is left over from a partial read.
        i2c_ll_txfifo_rst(I2C_LL_GET_HW(in->port));
    }
    in->req_count.fetch_add(1, std::memory_order_release);
    BaseType_t woken = pdFALSE;
    if (g_i2c != nullptr && g_i2c->task_handle != nullptr) {
        vTaskNotifyGiveFromISR(g_i2c->task_handle, &woken);
    }
    return woken == pdTRUE;
}

/// Build the reply for the next exchange into in.reply.
void buildReply(Slave &s, Inst &in, int64_t exchange_start, bool have_start)
{
    memset(in.reply, 0, sizeof(in.reply));
    const size_t cyc = s.layout.stateFrameBytes();
    if (in.next_is_mbx) {
        buildMailbox(in.reply, kMailboxLen, al::Kind::MailboxReply, s.node, in.last_mbx_seq);
        in.reply_len = kMailboxLen;
        return;
    }
    const int64_t t_sample = esp_timer_get_time();
    if (in.marker) {
        gpio_set_level(pins::kMarker, 1);
    }
    al::CyclicState st;
    st.session_id = 0x5A17;
    st.epoch = layoutEpoch(s.layout);
    const uint32_t off = have_start ? static_cast<uint32_t>(t_sample - exchange_start) : 0U;
    for (size_t i = 0; i < s.layout.size(); ++i) {
        st.channels[i].count = static_cast<int32_t>(in.count);
        st.channels[i].sample_offset_us = off;
    }
    al::encodeState(s.layout, s.node, in.last_cyc_seq, st, in.reply, cyc);
    in.reply_len = cyc;
    if (s.pack && in.pending_mbx) {
        buildMailbox(in.reply + cyc, kMailboxLen, al::Kind::MailboxReply, s.node, in.last_mbx_seq);
        in.reply_len += kMailboxLen;
    }
    if (in.marker) {
        gpio_set_level(pins::kMarker, 0);
    }
}

void writeReply(Inst &in)
{
    uint32_t written = 0;
    const esp_err_t err = i2c_slave_write(in.dev, in.reply, in.reply_len, &written, 5);
    if (err != ESP_OK) {
        ++in.res.write_err;
    } else if (written != in.reply_len) {
        ++in.res.write_short;
    }
}

esp_err_t openDevice(Inst &in)
{
    i2c_slave_config_t sc{};
    sc.i2c_port = in.port;
    sc.sda_io_num = in.sda;
    sc.scl_io_num = in.scl;
    sc.clk_source = I2C_CLK_SRC_DEFAULT;
    sc.send_buf_depth = 256;
    sc.receive_buf_depth = 256;
    sc.slave_addr = in.addr;
    sc.addr_bit_len = I2C_ADDR_BIT_LEN_7;
    sc.flags.enable_internal_pullup = 1;
    esp_err_t err = i2c_new_slave_device(&sc, &in.dev);
    if (err == ESP_OK) {
        i2c_slave_event_callbacks_t cbs{};
        cbs.on_request = onRequest;
        cbs.on_receive = onReceive;
        err = i2c_slave_register_event_callbacks(in.dev, &cbs, &in);
    }
    return err;
}

/// Delete and re-create the slave device (a full controller reset), keeping
/// the START log on its SDA pad.
esp_err_t reopenDevice(Inst &in)
{
    in.starts.detach();
    i2c_del_slave_device(in.dev);
    in.dev = nullptr;
    esp_err_t err = openDevice(in);
    if (err == ESP_OK) {
        err = in.starts.attach(in.sda);
    }
    return err;
}

/// Handle a request the master wrote (on_receive).
void handleRequest(Slave &s, Inst &in)
{
    SResults &r = in.res;
    ++r.exchanges;
    const size_t len = in.rx_len;
    const uint8_t *rx = in.rx;
    int64_t start = 0;
    uint32_t idx = 0;
    const bool have_start = in.starts.starts.latestBefore(in.t_recv, start, idx);
    if (have_start) {
        r.recv_lat_us.add(static_cast<int32_t>(in.t_recv - start));
    }
    const size_t cyc_tx = s.layout.commandFrameBytes();
    const uint8_t kind = len >= 2 ? rx[1] : 0;
    bool was_cyclic = false;
    if (kind == static_cast<uint8_t>(al::Kind::CyclicRequest)) {
        was_cyclic = true;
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
            const al::FrameError me =
                checkMailbox(rx + cyc_tx, kMailboxLen, al::Kind::MailboxRequest, s.node, mh);
            countFrame(r.mbx, me);
            if (me == al::FrameError::None) {
                in.have_mbx_seq = true;
                in.last_mbx_seq = mh.seq;
            }
        }
        const bool announce = e == al::FrameError::None && (cmd.flags & al::command_flag::kMailboxFollows) != 0;
        // Back to back: a mailbox exchange announced by the previous command
        // follows this cyclic one now.
        in.next_is_mbx = !s.pack && in.pending_mbx;
        in.pending_mbx = announce;
        ++in.count;
    } else if (kind == static_cast<uint8_t>(al::Kind::MailboxRequest)) {
        al::FrameHeader h;
        const al::FrameError e = checkMailbox(rx, len, al::Kind::MailboxRequest, s.node, h);
        countFrame(r.mbx, e);
        if (e == al::FrameError::None) {
            in.have_mbx_seq = true;
            in.last_mbx_seq = h.seq;
        }
        in.next_is_mbx = false;
    } else {
        ++r.unknown;
    }

    if (s.mode == Mode::Pre) {
        // Preload the next reply once the master has read this one: wait for
        // the bus to go idle (bounded), as i2c_slave_write resets a TX FIFO
        // that still holds bytes.
        const int64_t t0 = esp_timer_get_time();
        i2c_dev_t *hw = I2C_LL_GET_HW(in.port);
        while (i2c_ll_is_bus_busy(hw)) {
            if (esp_timer_get_time() - t0 > 20000) {
                ++r.busy_timeout;
                break;
            }
        }
        r.busy_wait_us.add(static_cast<int32_t>(esp_timer_get_time() - t0));
        const uint32_t left = hw->sr.txfifo_cnt;
        r.leftover.add(static_cast<int32_t>(left));
        if ((s.flush == 3 && left != 0) || s.flush == 4) {
            ++r.reopens;
            const int64_t t_re = esp_timer_get_time();
            if (reopenDevice(in) != ESP_OK) {
                ++r.write_err;
            }
            r.reopen_us.add(static_cast<int32_t>(esp_timer_get_time() - t_re));
        } else if (s.flush != 0) {
            i2c_ll_txfifo_rst(hw);
            if (s.flush == 2 && left != 0) {
                hw->ctr.fsm_rst = 1;
                hw->ctr.fsm_rst = 0;
            }
        }
        buildReply(s, in, start, have_start && was_cyclic);
        writeReply(in);
    } else {
        buildReply(s, in, start, have_start && was_cyclic);
    }
}

void slaveBody(Slave &s)
{
    while (!s.task.stopRequested()) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        for (int i = 0; i < s.count; ++i) {
            Inst &in = s.inst[i];
            const uint32_t rc = in.recv_count.load(std::memory_order_acquire);
            const uint32_t qc = in.req_count.load(std::memory_order_acquire);
            if (s.mode == Mode::Req && qc != in.req_done) {
                // The master is reading: write the prepared reply now (this
                // clears the stretch).
                in.req_done = qc;
                ++in.res.requests;
                writeReply(in);
                in.res.stretch_us.add(static_cast<int32_t>(esp_timer_get_time() - in.t_req));
            }
            if (rc != in.recv_done) {
                in.recv_done = rc;
                handleRequest(s, in);
            }
            if (s.mode == Mode::Pre && qc != in.req_done) {
                in.req_done = qc;
                ++in.res.requests;
            }
        }
    }
}

void printInst(const char *name, const Inst &in)
{
    const SResults &r = in.res;
    printf("\"%s\":{\"addr\":%u,\"exchanges\":%" PRIu32 ",\"requests\":%" PRIu32 ",\"sda_falls\":%" PRIu32
           ",\"starts\":%" PRIu32 ",\"write_err\":%" PRIu32 ",\"write_short\":%" PRIu32 ",\"busy_timeout\":%" PRIu32
           ",\"unknown\":%" PRIu32 ",\"len_odd\":%" PRIu32 ",\"rx_overflow\":%" PRIu32 ",\"reopens\":%" PRIu32 ",",
           name, in.addr, r.exchanges, r.requests, in.starts.falls(), in.starts.starts.count(), r.write_err,
           r.write_short, r.busy_timeout, r.unknown, r.len_odd, r.rx_overflow, r.reopens);
    r.cyc.print("cyc");
    printf(",");
    r.mbx.print("mbx");
    printf(",");
    r.stretch_us.print("stretch_us");
    printf(",");
    r.recv_lat_us.print("recv_lat_us");
    printf(",");
    r.busy_wait_us.print("busy_wait_us");
    printf(",");
    r.leftover.print("leftover");
    printf(",");
    r.reopen_us.print("reopen_us");
    printf("}");
}

void freeSlave(Slave &s)
{
    for (int i = 0; i < 2; ++i) {
        Inst &in = s.inst[i];
        in.starts.detach();
        if (in.dev != nullptr) {
            i2c_del_slave_device(in.dev);
            in.dev = nullptr;
        }
        if (in.sda != GPIO_NUM_NC) {
            gpio_reset_pin(in.sda);
            gpio_reset_pin(in.scl);
        }
    }
    gpio_reset_pin(pins::kMarker);
}

} // namespace

bool i2cSlaveRunning() { return g_i2c != nullptr; }

bool startI2cSlave(const Args &args)
{
    if (g_i2c != nullptr) {
        printError("i2c_slave", "already running");
        return false;
    }
    auto s = std::make_unique<Slave>();
    const char *mode = args.str("mode", "pre");
    if (strcmp(mode, "pre") == 0) {
        s->mode = Mode::Pre;
    } else if (strcmp(mode, "req") == 0) {
        s->mode = Mode::Req;
    } else {
        printError("i2c_slave", "mode is pre or req");
        return false;
    }
    if (!parseLayout(args.str("layout", "servo"), s->layout_kind)) {
        printError("i2c_slave", "bad layout");
        return false;
    }
    s->pack = args.u32("pack", 0) != 0;
    s->flush = args.u32("flush", 0);
    s->node = static_cast<uint8_t>(args.u32("node", 1));
    s->count = args.u32("both", 0) != 0 ? 2 : 1;
    s->layout = makeLayout(s->layout_kind);
    const uint32_t prio = args.u32("prio", 20);

    gpio_reset_pin(pins::kMarker);
    gpio_set_direction(pins::kMarker, GPIO_MODE_OUTPUT);
    gpio_set_level(pins::kMarker, 0);

    s->inst[0].port = 0;
    s->inst[0].sda = pins::kSdaA;
    s->inst[0].scl = pins::kSclA;
    s->inst[0].addr = kAddrA;
    s->inst[0].marker = true;
    s->inst[1].port = 1;
    s->inst[1].sda = pins::kSdaB;
    s->inst[1].scl = pins::kSclB;
    s->inst[1].addr = kAddrB;
    g_i2c = s.get(); // the callbacks look at the mode
    esp_err_t err = ESP_OK;
    for (int i = 0; i < s->count && err == ESP_OK; ++i) {
        Inst &in = s->inst[i];
        err = openDevice(in);
        in.starts.idle_us = args.u32("idle", kIdleUsDefault);
        if (err == ESP_OK && args.u32("starts", 1) != 0) {
            err = in.starts.attach(in.sda);
        }
        if (err == ESP_OK) {
            buildReply(*s, in, 0, false);
            if (s->mode == Mode::Pre) {
                writeReply(in);
            }
        }
    }
    Slave *sp = s.get();
    if (err == ESP_OK) {
        err = s->task.start("i2c_slave", 6144, prio, [sp] { slaveBody(*sp); }, 1);
    }
    if (err == ESP_OK) {
        // The task handle for the ISR notifications.
        for (int i = 0; i < 20 && s->task_handle == nullptr; ++i) {
            s->task_handle = xTaskGetHandle("i2c_slave");
            if (s->task_handle == nullptr) {
                vTaskDelay(1);
            }
        }
        if (s->task_handle == nullptr) {
            err = ESP_ERR_NOT_FOUND;
        }
    }
    if (err != ESP_OK) {
        s->task.stop();
        g_i2c = nullptr;
        freeSlave(*s);
        printError("i2c_slave setup", esp_err_to_name(err));
        return false;
    }
    s.release();
    printf("{\"started\":\"i2c_slave\",\"mode\":\"%s\",\"layout\":\"%s\",\"pack\":%d,\"instances\":%d}\n", mode,
           layoutName(g_i2c->layout_kind), g_i2c->pack ? 1 : 0, g_i2c->count);
    return true;
}

/// `i2c_hold line=sda|scl ms=N [inst=0|1]`: the slave pulls its own pad low
/// for N ms (a stuck slave), then gives it back to the I2C controller.
void holdI2cLine(const Args &args)
{
    if (g_i2c == nullptr) {
        printError("i2c_hold", "slave not running");
        return;
    }
    const uint32_t i = args.u32("inst", 0);
    const bool sda = strcmp(args.str("line", "sda"), "sda") == 0;
    const uint32_t ms = args.u32("ms", 50);
    if (i >= static_cast<uint32_t>(g_i2c->count) || ms > 5000) {
        printError("i2c_hold", "bad inst or ms");
        return;
    }
    const Inst &in = g_i2c->inst[i];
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

void stopI2cSlave()
{
    if (g_i2c == nullptr) {
        printError("i2c_slave", "not running");
        return;
    }
    std::unique_ptr<Slave> s(g_i2c);
    s->task.stop();
    g_i2c = nullptr;
    printf("{\"test\":\"i2c_slave\",\"mode\":\"%s\",\"layout\":\"%s\",\"pack\":%d,\"flush\":%" PRIu32 ",",
           s->mode == Mode::Pre ? "pre" : "req", layoutName(s->layout_kind), s->pack ? 1 : 0, s->flush);
    printInst("a", s->inst[0]);
    if (s->count > 1) {
        printf(",");
        printInst("b", s->inst[1]);
    }
    printf("}\n");
    freeSlave(*s);
}

} // namespace spike

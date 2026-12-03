// DriveLink side of the SPI spike: a real-time loop on rtos_util::TaskTimer
// that, every tick, fetches last tick's replies with zero timeout and queues
// the next cyclic exchange (and, when due, a mailbox exchange right behind it)
// with zero timeout, as `bus.spi` will (design §4.3).

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>

#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "edges.hpp"
#include "frames.hpp"
#include "pins.hpp"
#include "stats.hpp"
#include "task_timer.hpp"
#include "tests.hpp"

namespace spike {
namespace {

constexpr uint32_t kSlots = 8;    // transaction descriptors, by global index
constexpr uint32_t kQueueDepth = 4;
constexpr size_t kMailboxLen = roundUp4(al::kMailboxFrameBytes);

// Packed: the cyclic and the mailbox frame in one CS frame (pack=1), the
// mailbox frame right after the cyclic one at offset cyc_len.
enum class XKind : uint8_t { Cyclic, Mailbox, Packed };

struct Slot {
    spi_transaction_t trans{};
    uint8_t *tx = nullptr;
    uint8_t *rx = nullptr;
    XKind kind = XKind::Cyclic;
    uint8_t seq = 0;
    uint8_t mseq = 0;      // the mailbox sequence of a packed exchange
    uint32_t index = 0;    // global transaction index (= CS falling edge index)
    int64_t t_queue = 0;   // esp_timer µs when queued
    bool marker_valid = false;
    int64_t marker_t = 0;  // the latest marker edge when this one was queued
    uint32_t marker_n = 0; // marker edge count then
};

struct Results {
    FrameCounts cyc;
    FrameCounts mbx;
    Hist queue_us{0};       // spi_device_queue_trans cost
    Hist fetch_us{0};       // spi_device_get_trans_result cost
    Hist tick_err_us{-1024};    // wake time minus the ideal tick
    Hist cs_lat_us{0};      // queue -> CS falling edge
    Hist cs_period_err_us{-1024}; // CS-to-CS of cyclic exchanges minus the period
    Hist gap_us{-1024};     // mailbox CS fall - (cyclic CS fall + cyclic duration)
    Hist soff_cs_us{-1024}; // converted sample time - marker, start = CS edge
    Hist soff_q_us{-1024};  // converted sample time - marker, start = queue time
    uint32_t ticks = 0;
    uint32_t overruns = 0;
    uint32_t late = 0;       // a reply not finished at the next tick
    uint32_t queue_full = 0;
    uint32_t queued = 0;
    uint32_t marker_missing = 0;
};

struct Master {
    // config
    uint32_t hz = 1000;
    uint32_t clk = 10000000;
    uint32_t n = 10000;
    uint32_t mbx_every = 0; // 0: no mailbox; k: after every k-th cyclic exchange
    uint32_t cs_post = 0;   // extra SCLK cycles CS stays low after a transfer
    bool pack = false;      // cyclic + mailbox in one CS frame
    uint8_t node = 1;
    LayoutKind layout_kind = LayoutKind::Raw;

    al::Layout layout;
    size_t cyc_len = 0;
    uint32_t cyc_ns = 0; // cyclic transfer time

    spi_device_handle_t dev = nullptr;
    Slot slots[kSlots];
    uint32_t next_index = 0;
    uint32_t inflight = 0;
    uint8_t cyc_seq = 0;
    uint8_t mbx_seq = 0;
    bool have_prev_cyc = false;
    uint32_t prev_cyc_index = 0;
    int64_t prev_cyc_queue = 0;
    uint8_t prev_cyc_seq = 0;
    bool have_prev_mbx = false;
    uint8_t prev_mbx_seq = 0;
    uint32_t last_marker_n_used = 0;
    bool announced = false; // the last command announced a mailbox exchange
    int64_t last_cs_cyc = 0;
    bool have_last_cs_cyc = false;

    EdgeLog cs_edges;
    EdgeLog marker_edges;
    std::unique_ptr<Results> res;
    rtos_util::StoppableTask task;
    rtos_util::TaskTimer timer;
};

void freeSlots(Master &m)
{
    for (auto &s : m.slots) {
        heap_caps_free(s.tx);
        heap_caps_free(s.rx);
        s.tx = nullptr;
        s.rx = nullptr;
    }
}

bool allocSlots(Master &m, size_t len)
{
    for (auto &s : m.slots) {
        s.tx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        s.rx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (s.tx == nullptr || s.rx == nullptr) {
            return false;
        }
    }
    return true;
}

void handleMailbox(Master &m, const uint8_t *rx, uint8_t seq)
{
    Results &r = *m.res;
    al::FrameHeader h;
    const al::FrameError e = checkMailbox(rx, kMailboxLen, al::Kind::MailboxReply, m.node, h);
    if (e == al::FrameError::None && m.have_prev_mbx && h.seq != m.prev_mbx_seq) {
        ++r.mbx.seq;
    } else {
        countFrame(r.mbx, e);
    }
    m.have_prev_mbx = true;
    m.prev_mbx_seq = seq;
}

void handleReply(Master &m, Slot &s)
{
    Results &r = *m.res;
    if (s.kind == XKind::Packed) {
        handleMailbox(m, s.rx + m.cyc_len, s.mseq);
    }
    if (s.kind == XKind::Mailbox) {
        // Gap between the cyclic transfer's end and this one's start: the
        // cyclic exchange was queued right before it.
        int64_t cs_c = 0;
        int64_t cs_m = 0;
        if (s.index > 0 && m.cs_edges.get(s.index - 1U, cs_c) && m.cs_edges.get(s.index, cs_m)) {
            r.gap_us.add(static_cast<int32_t>(cs_m - cs_c - static_cast<int64_t>(m.cyc_ns / 1000U)));
        }
        handleMailbox(m, s.rx, s.seq);
        return;
    }

    al::FrameHeader h;
    al::CyclicState st;
    const al::FrameError e = al::decodeState(m.layout, m.node, s.rx, m.cyc_len, h, st);
    if (e == al::FrameError::None && m.have_prev_cyc && h.seq != m.prev_cyc_seq) {
        ++r.cyc.seq;
    } else {
        countFrame(r.cyc, e);
    }

    // CS-to-CS of consecutive cyclic exchanges.
    int64_t cs = 0;
    if (m.cs_edges.get(s.index, cs)) {
        if (m.have_last_cs_cyc) {
            const int64_t period = 1000000 / static_cast<int64_t>(m.hz);
            r.cs_period_err_us.add(static_cast<int32_t>(cs - m.last_cs_cyc - period));
        }
        m.last_cs_cyc = cs;
        m.have_last_cs_cyc = true;
        r.cs_lat_us.add(static_cast<int32_t>(cs - s.t_queue));
    }

    // sample_offset_us end to end: the reply in this exchange was sampled when
    // the slave prepared it (after the previous cyclic exchange), marked by a
    // marker pulse, and reports the offset from that previous exchange's start.
    const int enc = firstEncoder(m.layout);
    if (e == al::FrameError::None && enc >= 0 && m.have_prev_cyc) {
        if (s.marker_valid && s.marker_n != m.last_marker_n_used) {
            m.last_marker_n_used = s.marker_n;
            const int64_t off = st.channels[static_cast<size_t>(enc)].sample_offset_us;
            int64_t prev_cs = 0;
            if (m.cs_edges.get(m.prev_cyc_index, prev_cs)) {
                r.soff_cs_us.add(static_cast<int32_t>(prev_cs + off - s.marker_t));
            }
            r.soff_q_us.add(static_cast<int32_t>(m.prev_cyc_queue + off - s.marker_t));
        } else {
            ++r.marker_missing;
        }
    }

    m.have_prev_cyc = true;
    m.prev_cyc_seq = s.seq;
    m.prev_cyc_index = s.index;
    m.prev_cyc_queue = s.t_queue;
}

/// Queue one transaction; false if the queue was full.
bool queueOne(Master &m, XKind kind, size_t len, uint8_t seq, bool mailbox_next, uint8_t mseq = 0)
{
    Results &r = *m.res;
    Slot &s = m.slots[m.next_index % kSlots];
    memset(s.tx, 0, len);
    memset(s.rx, 0, len);
    if (kind == XKind::Packed) {
        buildMailbox(s.tx + m.cyc_len, kMailboxLen, al::Kind::MailboxRequest, m.node, mseq);
    }
    if (kind != XKind::Mailbox) {
        al::CyclicCommand cmd;
        cmd.epoch = layoutEpoch(m.layout);
        cmd.arm_gen = 1;
        cmd.flags = mailbox_next ? al::command_flag::kMailboxFollows : 0;
        for (size_t i = 0; i < m.layout.size(); ++i) {
            cmd.channels[i].duty = static_cast<int16_t>(seq * 64);
            cmd.channels[i].output_us = 1500;
            cmd.channels[i].fallback_us = 1500;
        }
        al::encodeCommand(m.layout, m.node, seq, cmd, s.tx, m.cyc_len);
    } else {
        buildMailbox(s.tx, len, al::Kind::MailboxRequest, m.node, seq);
    }
    s.kind = kind;
    s.seq = seq;
    s.mseq = mseq;
    s.index = m.next_index;
    s.trans = spi_transaction_t{};
    s.trans.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL;
    s.trans.length = len * 8U;
    s.trans.rxlength = len * 8U;
    s.trans.tx_buffer = s.tx;
    s.trans.rx_buffer = s.rx;
    s.trans.user = &s;
    s.marker_valid = m.marker_edges.last(s.marker_t);
    s.marker_n = m.marker_edges.count();

    s.t_queue = esp_timer_get_time();
    const esp_err_t err = spi_device_queue_trans(m.dev, &s.trans, 0);
    r.queue_us.add(static_cast<int32_t>(esp_timer_get_time() - s.t_queue));
    if (err != ESP_OK) {
        ++r.queue_full;
        return false;
    }
    ++m.next_index;
    ++m.inflight;
    ++r.queued;
    return true;
}

void loopBody(Master &m)
{
    Results &r = *m.res;
    const int64_t period = 1000000 / static_cast<int64_t>(m.hz);
    int64_t t_first = 0;
    uint32_t tick = 0;
    while (!m.task.stopRequested() && r.ticks < m.n) {
        const uint32_t woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        if (woke == 0 || m.task.stopRequested()) {
            continue;
        }
        if (woke > 1) {
            r.overruns += woke - 1;
        }
        const int64_t now = esp_timer_get_time();
        if (r.ticks == 0) {
            t_first = now;
        } else {
            tick += woke;
            r.tick_err_us.add(static_cast<int32_t>(now - t_first - static_cast<int64_t>(tick) * period));
        }
        ++r.ticks;

        // Tick start: replies of the exchanges started last tick.
        while (m.inflight > 0) {
            spi_transaction_t *done = nullptr;
            const int64_t a = esp_timer_get_time();
            const esp_err_t err = spi_device_get_trans_result(m.dev, &done, 0);
            r.fetch_us.add(static_cast<int32_t>(esp_timer_get_time() - a));
            if (err != ESP_OK) {
                ++r.late;
                break;
            }
            --m.inflight;
            handleReply(m, *static_cast<Slot *>(done->user));
        }
        if (m.inflight + 2U > kQueueDepth) {
            continue; // still busy: skip this tick's exchanges
        }

        // End of tick: the next cyclic exchange, and the mailbox announced
        // one tick ahead right behind it.
        // A mailbox exchange runs only where the previous command announced it.
        const uint32_t k = r.ticks; // this cyclic exchange's number
        const bool mbx_now = m.announced;
        const bool mbx_next = m.mbx_every != 0 && ((k + 1U) % m.mbx_every) == 0;
        if (m.pack && mbx_now) {
            if (!queueOne(m, XKind::Packed, m.cyc_len + kMailboxLen, m.cyc_seq, mbx_next, m.mbx_seq)) {
                continue;
            }
            ++m.cyc_seq;
            ++m.mbx_seq;
            m.announced = mbx_next;
            continue;
        }
        if (!queueOne(m, XKind::Cyclic, m.cyc_len, m.cyc_seq, mbx_next)) {
            continue;
        }
        ++m.cyc_seq;
        m.announced = mbx_next;
        if (mbx_now && queueOne(m, XKind::Mailbox, kMailboxLen, m.mbx_seq, false)) {
            ++m.mbx_seq;
        }
    }
}

void printResult(const Master &m)
{
    const Results &r = *m.res;
    printf("{\"test\":\"spi_master\",\"hz\":%" PRIu32 ",\"clk\":%" PRIu32 ",\"layout\":\"%s\",\"cyc_len\":%u,"
           "\"mbx_every\":%" PRIu32 ",\"pack\":%d,\"cs_post\":%" PRIu32 ",\"ticks\":%" PRIu32 ",\"overruns\":%" PRIu32
           ",\"late\":%" PRIu32 ",\"queue_full\":%" PRIu32 ",\"queued\":%" PRIu32 ",\"cs_falls\":%" PRIu32
           ",\"markers\":%" PRIu32 ",\"marker_missing\":%" PRIu32 ",",
           m.hz, m.clk, layoutName(m.layout_kind), static_cast<unsigned>(m.cyc_len), m.mbx_every, m.pack ? 1 : 0, m.cs_post,
           r.ticks, r.overruns, r.late, r.queue_full, r.queued, m.cs_edges.count(), m.marker_edges.count(),
           r.marker_missing);
    r.cyc.print("cyc");
    printf(",");
    r.mbx.print("mbx");
    printf(",");
    r.queue_us.print("queue_us");
    printf(",");
    r.fetch_us.print("fetch_us");
    printf(",");
    r.tick_err_us.print("tick_err_us");
    printf(",");
    r.cs_lat_us.print("cs_lat_us");
    printf(",");
    r.cs_period_err_us.print("cs_period_err_us");
    printf(",");
    r.gap_us.print("gap_us");
    printf(",");
    r.soff_cs_us.print("soff_cs_us");
    printf(",");
    r.soff_q_us.print("soff_q_us");
    printf("}\n");
}

} // namespace

void runSpiMaster(const Args &args)
{
    auto m = std::make_unique<Master>();
    m->hz = args.u32("hz", 1000);
    m->clk = args.u32("clk", 10000000);
    m->n = args.u32("n", 10000);
    m->mbx_every = args.u32("mbx", 0);
    m->cs_post = args.u32("cs_post", 0);
    m->pack = args.u32("pack", 0) != 0;
    m->node = static_cast<uint8_t>(args.u32("node", 1));
    if (!parseLayout(args.str("layout", "raw"), m->layout_kind)) {
        printError("spi_master", "bad layout");
        return;
    }
    if (m->hz == 0 || m->hz > 4000 || m->cs_post > 16) {
        printError("spi_master", "bad hz or cs_post");
        return;
    }
    m->layout = makeLayout(m->layout_kind);
    m->cyc_len = roundUp4(m->layout.commandFrameBytes() > m->layout.stateFrameBytes() ? m->layout.commandFrameBytes()
                                                                                     : m->layout.stateFrameBytes());
    m->cyc_ns = static_cast<uint32_t>(static_cast<uint64_t>(m->cyc_len) * 8U * 1000000000ULL / m->clk);
    m->res = std::make_unique<Results>();
    const size_t buf_len = m->cyc_len + kMailboxLen;
    if (!allocSlots(*m, buf_len)) {
        freeSlots(*m);
        printError("spi_master", "no DMA memory");
        return;
    }

    spi_bus_config_t bus{};
    bus.mosi_io_num = pins::kMosi;
    bus.miso_io_num = pins::kMiso;
    bus.sclk_io_num = pins::kSclk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = static_cast<int>(buf_len);
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_IOMUX_PINS;
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        freeSlots(*m);
        printError("spi_bus_initialize", esp_err_to_name(err));
        return;
    }
    spi_device_interface_config_t dc{};
    dc.mode = 0;
    dc.clock_speed_hz = static_cast<int>(m->clk);
    dc.spics_io_num = pins::kCs;
    dc.queue_size = kQueueDepth;
    dc.cs_ena_posttrans = static_cast<uint8_t>(m->cs_post);
    err = spi_bus_add_device(SPI2_HOST, &dc, &m->dev);
    if (err == ESP_OK) {
        err = m->cs_edges.attach(pins::kCs, GPIO_INTR_NEGEDGE);
    }
    if (err == ESP_OK) {
        gpio_reset_pin(pins::kMarker);
        gpio_set_direction(pins::kMarker, GPIO_MODE_INPUT);
        gpio_set_pull_mode(pins::kMarker, GPIO_PULLDOWN_ONLY);
        err = m->marker_edges.attach(pins::kMarker, GPIO_INTR_POSEDGE);
    }
    int freq_khz = 0;
    if (err == ESP_OK) {
        spi_device_get_actual_freq(m->dev, &freq_khz);
    }

    Master *mp = m.get();
    if (err == ESP_OK) {
        err = m->task.start("spi_master", 6144, 10, [mp] { loopBody(*mp); }, 1);
    }
    if (err == ESP_OK) {
        err = m->timer.create(m->task, "spi_master");
    }
    if (err == ESP_OK) {
        err = m->timer.start(1000000U / m->hz);
    }
    if (err == ESP_OK) {
        // Wait for the loop to finish its n ticks (bounded by the run time).
        const int64_t limit = esp_timer_get_time() + static_cast<int64_t>(m->n) * 1000000 / m->hz + 5000000;
        while (m->res->ticks < m->n && esp_timer_get_time() < limit) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    } else {
        printError("spi_master setup", esp_err_to_name(err));
    }
    m->timer.destroy();
    m->task.stop();
    // Drain what is still in flight (bounded).
    while (m->inflight > 0) {
        spi_transaction_t *done = nullptr;
        if (spi_device_get_trans_result(m->dev, &done, pdMS_TO_TICKS(100)) != ESP_OK) {
            break;
        }
        --m->inflight;
    }
    m->cs_edges.detach();
    m->marker_edges.detach();
    if (err == ESP_OK) {
        printf("{\"info\":\"spi_master\",\"actual_khz\":%d}\n", freq_khz);
        printResult(*m);
    }
    if (m->dev != nullptr) {
        spi_bus_remove_device(m->dev);
    }
    spi_bus_free(SPI2_HOST);
    freeSlots(*m);
}

} // namespace spike

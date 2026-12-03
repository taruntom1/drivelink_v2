// Aux side of the SPI spike: replies prepared before each exchange (design
// §5.2), the next cyclic reply rebuilt after each cyclic exchange and the
// mailbox reply queued behind it when the previous command announced one
// (one tick ahead, §5.4). NSS falling edges are the exchange-start event
// (§5.6); sample_offset_us is measured from the previous cyclic exchange's
// start and marked on the marker pin.

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>

#include "driver/gpio.h"
#include "driver/spi_slave.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "edges.hpp"
#include "frames.hpp"
#include "pins.hpp"
#include "stats.hpp"
#include "stoppable_task.hpp"
#include "tests.hpp"

namespace spike {
namespace {

constexpr uint32_t kSlots = 8;
constexpr uint32_t kQueueDepth = 4;
constexpr size_t kMailboxLen = roundUp4(al::kMailboxFrameBytes);

// Packed (pack=1): the cyclic and the mailbox reply in one CS frame, the
// mailbox frame at offset cyc_len.
enum class XKind : uint8_t { Cyclic, Mailbox, Packed };

struct Slot {
    spi_slave_transaction_t trans{};
    uint8_t *tx = nullptr;
    uint8_t *rx = nullptr;
    XKind tag = XKind::Cyclic; // the reply this slot carries
    volatile int64_t t_loaded = 0;
    volatile int64_t t_done = 0;
};

struct Results {
    FrameCounts cyc;
    FrameCounts mbx;
    Hist rearm_us{0};      // exchange end -> next reply of that kind queued
    Hist margin_cyc_us{-1024}; // cyclic reply loaded in hardware -> NSS fall (negative: late)
    Hist margin_mbx_us{-1024}; // the same for mailbox replies
    Hist proc_us{0};       // processing one finished exchange
    Hist load_lat_us{0};   // previous exchange end -> this reply loaded (back to back)
    uint32_t exchanges = 0;
    uint32_t phase = 0;    // a request of another kind than the reply it met
    uint32_t garbage = 0;  // not a request at all
    uint32_t queue_err = 0;
    uint32_t len_mismatch = 0;
    uint32_t no_edge = 0;
};

struct Slave {
    uint8_t node = 1;
    bool pack = false;
    LayoutKind layout_kind = LayoutKind::Raw;
    al::Layout layout;
    size_t cyc_len = 0;
    size_t buf_len = 0;

    Slot slots[kSlots];
    uint32_t next_slot = 0;
    uint32_t processed = 0;
    uint32_t mbx_outstanding = 0;
    bool pending_announce = false;
    bool have_cyc_seq = false;
    uint8_t last_cyc_seq = 0;
    bool have_mbx_seq = false;
    uint8_t last_mbx_seq = 0;
    uint32_t count = 0;
    int64_t prev_done = 0; // end of the previous exchange

    EdgeLog nss;
    std::unique_ptr<Results> res;
    rtos_util::StoppableTask task;
    bool running = false;
};

Slave *g_slave = nullptr;

void IRAM_ATTR postSetup(spi_slave_transaction_t *t) { static_cast<Slot *>(t->user)->t_loaded = esp_timer_get_time(); }

void IRAM_ATTR postTrans(spi_slave_transaction_t *t) { static_cast<Slot *>(t->user)->t_done = esp_timer_get_time(); }

size_t replyLen(const Slave &s, XKind tag)
{
    switch (tag) {
    case XKind::Cyclic:
        return s.cyc_len;
    case XKind::Mailbox:
        return kMailboxLen;
    case XKind::Packed:
        return s.cyc_len + kMailboxLen;
    }
    return 0;
}

void checkMailboxRequest(Slave &s, const uint8_t *rx, size_t len)
{
    Results &r = *s.res;
    al::FrameHeader h;
    const al::FrameError e = checkMailbox(rx, len, al::Kind::MailboxRequest, s.node, h);
    if (e == al::FrameError::None && s.have_mbx_seq && h.seq != static_cast<uint8_t>(s.last_mbx_seq + 1U)) {
        ++r.mbx.seq;
    } else {
        countFrame(r.mbx, e);
    }
    if (e == al::FrameError::None) {
        s.have_mbx_seq = true;
        s.last_mbx_seq = h.seq;
    }
}

bool queueReply(Slave &s, XKind tag, int64_t exchange_start, bool have_start)
{
    Slot &slot = s.slots[s.next_slot % kSlots];
    ++s.next_slot;
    memset(slot.tx, 0, s.buf_len);
    memset(slot.rx, 0, s.buf_len);
    slot.tag = tag;
    if (tag == XKind::Packed) {
        buildMailbox(slot.tx + s.cyc_len, kMailboxLen, al::Kind::MailboxReply, s.node, s.last_mbx_seq);
    }
    if (tag != XKind::Mailbox) {
        // Sample now, mark it, and report the offset from the start of the
        // cyclic exchange that just finished.
        const int64_t t_sample = esp_timer_get_time();
        gpio_set_level(pins::kMarker, 1);
        al::CyclicState st;
        st.session_id = 0x5A17;
        st.epoch = layoutEpoch(s.layout);
        st.status = s.layout.empty() ? al::status_flag::kUnconfigured : 0;
        const uint32_t off = have_start ? static_cast<uint32_t>(t_sample - exchange_start) : 0U;
        for (size_t i = 0; i < s.layout.size(); ++i) {
            st.channels[i].count = static_cast<int32_t>(s.count);
            st.channels[i].sample_offset_us = off;
        }
        al::encodeState(s.layout, s.node, s.last_cyc_seq, st, slot.tx, s.cyc_len);
    } else {
        buildMailbox(slot.tx, s.buf_len, al::Kind::MailboxReply, s.node, s.last_mbx_seq);
    }
    slot.trans = spi_slave_transaction_t{};
    slot.trans.length = replyLen(s, tag) * 8U;
    slot.trans.tx_buffer = slot.tx;
    slot.trans.rx_buffer = slot.rx;
    slot.trans.user = &slot;
    slot.t_loaded = 0;
    slot.t_done = 0;
    const esp_err_t err = spi_slave_queue_trans(SPI2_HOST, &slot.trans, 0);
    if (tag != XKind::Mailbox) {
        gpio_set_level(pins::kMarker, 0);
    }
    if (err != ESP_OK) {
        ++s.res->queue_err;
        return false;
    }
    return true;
}

void process(Slave &s, Slot &slot, size_t rx_bits)
{
    Results &r = *s.res;
    const int64_t t0 = esp_timer_get_time();
    ++r.exchanges;
    // The exchange started at the last NSS fall before it ended: matching by
    // time, as an exchange the master clocked with no reply queued leaves an
    // NSS edge but no transaction.
    int64_t start = 0;
    uint32_t edge_index = 0;
    const bool have_start = slot.t_done != 0 && s.nss.latestBefore(slot.t_done, start, edge_index);
    ++s.processed;
    if (have_start) {
        if (slot.t_loaded != 0) {
            Hist &h = slot.tag == XKind::Mailbox ? r.margin_mbx_us : r.margin_cyc_us;
            h.add(static_cast<int32_t>(start - slot.t_loaded));
            if (slot.tag == XKind::Mailbox && s.prev_done != 0 && slot.t_loaded > s.prev_done) {
                r.load_lat_us.add(static_cast<int32_t>(slot.t_loaded - s.prev_done));
            }
        }
    } else {
        ++r.no_edge;
    }

    const size_t rx_len = rx_bits / 8U;
    const uint8_t kind = slot.rx[1];
    if (kind == static_cast<uint8_t>(al::Kind::CyclicRequest)) {
        if (slot.tag == XKind::Mailbox) {
            ++r.phase;
        }
        if (rx_len != replyLen(s, slot.tag)) {
            ++r.len_mismatch;
        }
        if (slot.tag == XKind::Packed && rx_len >= s.cyc_len + kMailboxLen) {
            checkMailboxRequest(s, slot.rx + s.cyc_len, kMailboxLen);
        }
        al::FrameHeader h;
        al::CyclicCommand cmd;
        const al::FrameError e = al::decodeCommand(s.layout, s.node, slot.rx, rx_len, h, cmd);
        if (e == al::FrameError::None && s.have_cyc_seq && h.seq != static_cast<uint8_t>(s.last_cyc_seq + 1U)) {
            ++r.cyc.seq;
        } else {
            countFrame(r.cyc, e);
        }
        if (e == al::FrameError::None) {
            s.have_cyc_seq = true;
            s.last_cyc_seq = h.seq;
            if ((cmd.flags & al::command_flag::kMailboxFollows) != 0) {
                s.pending_announce = true;
            }
        }
    } else if (kind == static_cast<uint8_t>(al::Kind::MailboxRequest)) {
        if (slot.tag != XKind::Mailbox) {
            ++r.phase;
        }
        if (rx_len != kMailboxLen) {
            ++r.len_mismatch;
        }
        checkMailboxRequest(s, slot.rx, rx_len);
    } else {
        ++r.garbage;
    }

    // Replace the reply this exchange consumed.
    if (s.pack && slot.tag != XKind::Mailbox) {
        // The next reply is packed when this command announced a mailbox.
        ++s.count;
        const XKind next = s.pending_announce ? XKind::Packed : XKind::Cyclic;
        s.pending_announce = false;
        if (queueReply(s, next, start, have_start) && slot.t_done != 0) {
            r.rearm_us.add(static_cast<int32_t>(esp_timer_get_time() - slot.t_done));
        }
    } else if (slot.tag == XKind::Cyclic) {
        ++s.count;
        if (queueReply(s, XKind::Cyclic, start, have_start) && slot.t_done != 0) {
            r.rearm_us.add(static_cast<int32_t>(esp_timer_get_time() - slot.t_done));
        }
    } else if (s.mbx_outstanding > 0) {
        --s.mbx_outstanding;
    }
    // A mailbox announced by the last command goes behind the next cyclic
    // reply, once the previous mailbox exchange has been processed (so its
    // reply carries that exchange's sequence).
    if (s.pending_announce && s.mbx_outstanding == 0) {
        const int64_t done = slot.t_done;
        if (queueReply(s, XKind::Mailbox, 0, false)) {
            ++s.mbx_outstanding;
            if (slot.tag == XKind::Mailbox && done != 0) {
                r.rearm_us.add(static_cast<int32_t>(esp_timer_get_time() - done));
            }
        }
        s.pending_announce = false;
    }
    s.prev_done = slot.t_done;
    r.proc_us.add(static_cast<int32_t>(esp_timer_get_time() - t0));
}

void slaveBody(Slave &s)
{
    while (!s.task.stopRequested()) {
        spi_slave_transaction_t *done = nullptr;
        if (spi_slave_get_trans_result(SPI2_HOST, &done, pdMS_TO_TICKS(50)) != ESP_OK) {
            continue;
        }
        process(s, *static_cast<Slot *>(done->user), done->trans_len);
    }
}

void freeSlots(Slave &s)
{
    for (auto &slot : s.slots) {
        heap_caps_free(slot.tx);
        heap_caps_free(slot.rx);
        slot.tx = nullptr;
        slot.rx = nullptr;
    }
}

} // namespace

bool spiSlaveRunning() { return g_slave != nullptr; }

bool startSpiSlave(const Args &args)
{
    if (g_slave != nullptr) {
        printError("spi_slave", "already running");
        return false;
    }
    auto s = std::make_unique<Slave>();
    s->node = static_cast<uint8_t>(args.u32("node", 1));
    s->pack = args.u32("pack", 0) != 0;
    if (!parseLayout(args.str("layout", "raw"), s->layout_kind)) {
        printError("spi_slave", "bad layout");
        return false;
    }
    const uint32_t prio = args.u32("prio", 20);
    s->layout = makeLayout(s->layout_kind);
    s->cyc_len = roundUp4(s->layout.commandFrameBytes() > s->layout.stateFrameBytes() ? s->layout.commandFrameBytes()
                                                                                     : s->layout.stateFrameBytes());
    s->buf_len = s->cyc_len + kMailboxLen;
    s->res = std::make_unique<Results>();
    for (auto &slot : s->slots) {
        slot.tx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, s->buf_len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        slot.rx = static_cast<uint8_t *>(heap_caps_aligned_calloc(16, 1, s->buf_len, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        if (slot.tx == nullptr || slot.rx == nullptr) {
            freeSlots(*s);
            printError("spi_slave", "no DMA memory");
            return false;
        }
    }

    gpio_reset_pin(pins::kMarker);
    gpio_set_direction(pins::kMarker, GPIO_MODE_OUTPUT);
    gpio_set_level(pins::kMarker, 0);

    spi_bus_config_t bus{};
    bus.mosi_io_num = pins::kMosi;
    bus.miso_io_num = pins::kMiso;
    bus.sclk_io_num = pins::kSclk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = static_cast<int>(s->buf_len);
    bus.flags = SPICOMMON_BUSFLAG_SLAVE | SPICOMMON_BUSFLAG_IOMUX_PINS;
    spi_slave_interface_config_t sc{};
    sc.spics_io_num = pins::kCs;
    sc.queue_size = kQueueDepth;
    sc.mode = 0;
    sc.post_setup_cb = postSetup;
    sc.post_trans_cb = postTrans;
    esp_err_t err = spi_slave_initialize(SPI2_HOST, &bus, &sc, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        freeSlots(*s);
        printError("spi_slave_initialize", esp_err_to_name(err));
        return false;
    }
    // Pull-up on NSS so a floating line doesn't start exchanges.
    gpio_set_pull_mode(pins::kCs, GPIO_PULLUP_ONLY);
    err = s->nss.attach(pins::kCs, GPIO_INTR_NEGEDGE);
    if (err == ESP_OK && !queueReply(*s, XKind::Cyclic, 0, false)) {
        err = ESP_FAIL;
    }
    Slave *sp = s.get();
    if (err == ESP_OK) {
        err = s->task.start("spi_slave", 6144, prio, [sp] { slaveBody(*sp); }, 1);
    }
    if (err != ESP_OK) {
        s->nss.detach();
        spi_slave_free(SPI2_HOST);
        freeSlots(*s);
        printError("spi_slave setup", esp_err_to_name(err));
        return false;
    }
    g_slave = s.release();
    printf("{\"started\":\"spi_slave\",\"layout\":\"%s\",\"cyc_len\":%u,\"pack\":%d}\n",
           layoutName(g_slave->layout_kind), static_cast<unsigned>(g_slave->cyc_len), g_slave->pack ? 1 : 0);
    return true;
}

void stopSpiSlave()
{
    if (g_slave == nullptr) {
        printError("spi_slave", "not running");
        return;
    }
    std::unique_ptr<Slave> s(g_slave);
    g_slave = nullptr;
    s->task.stop();
    s->nss.detach();
    const Results &r = *s->res;
    printf("{\"test\":\"spi_slave\",\"layout\":\"%s\",\"exchanges\":%" PRIu32 ",\"nss_falls\":%" PRIu32
           ",\"phase\":%" PRIu32 ",\"garbage\":%" PRIu32 ",\"queue_err\":%" PRIu32 ",\"len_mismatch\":%" PRIu32
           ",\"no_edge\":%" PRIu32 ",",
           layoutName(s->layout_kind), r.exchanges, s->nss.count(), r.phase, r.garbage, r.queue_err, r.len_mismatch,
           r.no_edge);
    r.cyc.print("cyc");
    printf(",");
    r.mbx.print("mbx");
    printf(",");
    r.rearm_us.print("rearm_us");
    printf(",");
    r.margin_cyc_us.print("margin_cyc_us");
    printf(",");
    r.margin_mbx_us.print("margin_mbx_us");
    printf(",");
    r.proc_us.print("proc_us");
    printf(",");
    r.load_lat_us.print("load_lat_us");
    printf("}\n");
    spi_slave_free(SPI2_HOST);
    gpio_reset_pin(pins::kMarker);
    freeSlots(*s);
}

} // namespace spike

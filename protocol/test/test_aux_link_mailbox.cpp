#include "doctest.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "drivelink/protocol/aux_link/mailbox.hpp"

namespace al = drivelink::protocol::aux_link;

namespace {

std::vector<uint8_t> pattern(size_t n, uint8_t seed)
{
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) {
        v[i] = static_cast<uint8_t>(seed + i * 7U);
    }
    return v;
}

size_t fragmentsOf(size_t bytes)
{
    return bytes == 0 ? 1 : (bytes + al::kFragmentDataBytes - 1) / al::kFragmentDataBytes;
}

/// DriveLink and an aux exchanging mailbox frames as on the real link: the
/// aux prepares the reply for mailbox exchange m+1 right after exchange m
/// (whether or not m's request arrived), so a reply acks only the request
/// before. Each side calls outgoing() once per exchange, and every frame goes
/// through the encoder and decoder.
struct Link {
    al::MailboxEndpoint node; // DriveLink
    al::MailboxEndpoint aux;
    al::Fragment prepared;    // the aux's reply for the next exchange
    std::function<bool(size_t)> lose_request = [](size_t) { return false; };
    std::function<bool(size_t)> lose_reply = [](size_t) { return false; };
    size_t exchanges = 0;

    void exchange()
    {
        std::array<uint8_t, al::kMailboxFrameBytes> wire{};
        al::FrameHeader h;
        al::Fragment got;

        REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 1, 0}, node.outgoing()) ==
                al::kMailboxFrameBytes);
        if (!lose_request(exchanges)) {
            REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxRequest, 1, h, got) ==
                    al::FrameError::None);
            aux.incoming(got);
        }
        REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxReply, 1, 0}, prepared) ==
                al::kMailboxFrameBytes);
        if (!lose_reply(exchanges)) {
            REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxReply, 1, h, got) ==
                    al::FrameError::None);
            node.incoming(got);
        }
        prepared = aux.outgoing();
        ++exchanges;
    }

    /// Run exchanges while either side wants one, up to a limit.
    void settle(size_t limit = 4000)
    {
        for (size_t i = 0; i < limit && (node.wantsExchange() || aux.wantsExchange()); ++i) {
            exchange();
        }
    }
};

void checkMessage(const al::MailboxEndpoint &end, uint8_t id, const std::vector<uint8_t> &body)
{
    REQUIRE(end.hasMessage());
    CHECK(end.messageId() == id);
    REQUIRE(end.messageBytes() == body.size());
    CHECK(std::vector<uint8_t>(end.message(), end.message() + end.messageBytes()) == body);
}

al::Fragment dataFragment(uint8_t fseq, uint8_t msg_id, uint8_t index, bool last, uint8_t len, uint8_t fill = 0x33)
{
    al::Fragment f;
    f.fseq = fseq;
    f.msg_id = msg_id;
    f.index = index;
    f.last = last;
    f.len = len;
    for (size_t i = 0; i < len; ++i) {
        f.data[i] = fill;
    }
    return f;
}

} // namespace

TEST_CASE("Aux mailbox frame: round trip and golden idle frame")
{
    std::array<uint8_t, al::kMailboxFrameBytes> wire{};
    al::Fragment f = dataFragment(9, 0x81, 2, true, 3);
    f.ack = 4;
    f.data[1] = 0;
    REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxReply, 0x10, 3}, f) == 32);
    CHECK(wire[4] == 9);
    CHECK(wire[5] == 4);
    CHECK(wire[6] == 0x81);
    CHECK(wire[7] == 0x82);
    CHECK(wire[8] == 3);

    al::FrameHeader h;
    al::Fragment got;
    REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxReply, 0x10, h, got) ==
            al::FrameError::None);
    CHECK(h.node_id == 0x10);
    CHECK(got.fseq == 9);
    CHECK(got.ack == 4);
    CHECK(got.msg_id == 0x81);
    CHECK(got.index == 2);
    CHECK(got.last);
    CHECK(got.len == 3);
    CHECK(got.data == f.data);
    CHECK(al::decodeMailbox(wire.data(), 31, al::Kind::MailboxReply, 0x10, h, got) == al::FrameError::Short);
    CHECK(al::decodeMailbox(wire.data(), 32, al::Kind::MailboxRequest, 0x10, h, got) == al::FrameError::Kind);
    CHECK(al::decodeMailbox(wire.data(), 32, al::Kind::CyclicReply, 0x10, h, got) == al::FrameError::Kind);
    CHECK(al::decodeMailbox(wire.data(), 32, al::Kind::MailboxReply, 0x11, h, got) == al::FrameError::NodeId);

    // docs/protocol/aux-link.md, "Golden frames": an idle request acking FSEQ 7.
    al::Fragment idle;
    idle.ack = 7;
    REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 1}, idle) == 32);
    std::array<uint8_t, 32> golden{0x03, 0x02, 0x00, 0x01, 0x00, 0x07};
    golden[30] = 0xC2;
    golden[31] = 0x1D;
    CHECK(wire == golden);
}

TEST_CASE("Aux mailbox frame: malformed fragments")
{
    std::array<uint8_t, al::kMailboxFrameBytes> wire{};
    al::FrameHeader h{al::Kind::CyclicRequest, 55, 44};
    al::Fragment got;
    got.ack = 99;

    const al::Fragment good = dataFragment(1, 1, 0, true, 0);
    REQUIRE(al::fragmentValid(good));

    std::vector<al::Fragment> bad;
    auto add = [&](auto change) {
        al::Fragment f = good;
        change(f);
        bad.push_back(f);
    };
    add([](al::Fragment &f) { f.len = 22; });
    add([](al::Fragment &f) { f.data[5] = 1; });                   // data past LEN
    add([](al::Fragment &f) { f.msg_id = 0; });                    // a fragment without a message
    add([](al::Fragment &f) { f.last = false; f.len = 20; });      // a short fragment that is not last
    add([](al::Fragment &f) { f.index = al::kMaxFragments; });     // past the largest message
    add([](al::Fragment &f) { f.fseq = 0; });                      // empty, but with a message id
    add([](al::Fragment &f) { f = al::Fragment{}; f.len = 1; f.data[0] = 1; }); // empty with data

    for (const auto &f : bad) {
        CHECK_FALSE(al::fragmentValid(f));
        CHECK(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 0}, f) == 0);
        // Build it by hand and check the decoder refuses it too.
        REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 0}, good) == 32);
        wire[4] = f.fseq;
        wire[6] = f.msg_id;
        wire[7] = static_cast<uint8_t>(f.index | (f.last ? al::kLastFragment : 0));
        wire[8] = f.len;
        for (size_t i = 0; i < al::kFragmentDataBytes; ++i) {
            wire[9 + i] = f.data[i];
        }
        REQUIRE(al::sealFrame(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 0}, al::kMailboxPayloadBytes) ==
                32);
        CHECK(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxRequest, 0, h, got) ==
              al::FrameError::Malformed);
    }
    CHECK(got.ack == 99);
    CHECK(h.node_id == 55);
    CHECK(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::CyclicRequest, 0, 0}, good) == 0);
    CHECK(al::encodeMailbox(wire.data(), 31, {al::Kind::MailboxRequest, 0, 0}, good) == 0);
}

TEST_CASE("Aux mailbox frame: random bytes decode only as frames that re-encode exactly")
{
    std::array<uint8_t, al::kMailboxFrameBytes> buf{};
    std::array<uint8_t, al::kMailboxFrameBytes> again{};
    uint32_t lcg = 7;
    for (int round = 0; round < 20000; ++round) {
        for (auto &b : buf) {
            lcg = lcg * 1664525U + 1013904223U;
            b = static_cast<uint8_t>(lcg >> 24U);
        }
        buf[0] = al::kVersion;
        buf[1] = static_cast<uint8_t>(al::Kind::MailboxReply);
        buf[2] = 0;
        al::FrameHeader h;
        al::Fragment f;
        if (al::decodeMailbox(buf.data(), buf.size(), al::Kind::MailboxReply, 0, h, f) == al::FrameError::None) {
            REQUIRE(al::encodeMailbox(again.data(), again.size(), h, f) == 32);
            CHECK(again == buf);
        }
    }
}

TEST_CASE("Aux mailbox: an idle stream wants no exchange")
{
    Link link;
    CHECK_FALSE(link.node.wantsExchange());
    CHECK_FALSE(link.aux.wantsExchange());
    const al::Fragment f = link.node.outgoing();
    CHECK(f.fseq == 0);
    CHECK(f.ack == 0);
}

TEST_CASE("Aux mailbox: one fragment per exchange and no duplicates without loss")
{
    for (size_t n : {size_t{5}, size_t{50}, size_t{300}}) {
        CAPTURE(n);
        Link link;
        const auto request = pattern(n, 1);
        REQUIRE(link.node.send(0x02, request.data(), request.size()));
        CHECK_FALSE(link.node.send(0x03, request.data(), 1)); // one message at a time
        link.settle();
        checkMessage(link.aux, 0x02, request);
        // The window keeps one fragment moving per exchange; the last ack
        // takes two more.
        CHECK(link.exchanges <= fragmentsOf(n) + 2);

        link.aux.release();
        const auto response = pattern(n + 7, 9);
        const size_t before = link.exchanges;
        REQUIRE(link.aux.send(0x82, response.data(), response.size()));
        CHECK(link.aux.wantsExchange());
        link.settle();
        checkMessage(link.node, 0x82, response);
        // The aux's first fragment waits for an already prepared reply.
        CHECK(link.exchanges - before <= fragmentsOf(n + 7) + 3);
        CHECK_FALSE(link.aux.sending());
        for (const auto *end : {&link.node, &link.aux}) {
            CHECK(end->counters().duplicates == 0);
            CHECK(end->counters().out_of_order == 0);
            CHECK(end->counters().dropped == 0);
        }
    }
}

TEST_CASE("Aux mailbox: sizes at the limits")
{
    for (size_t n : {size_t{0}, size_t{1}, size_t{20}, size_t{21}, size_t{22}, size_t{42}, size_t{43},
                     al::kMaxMessageBytes}) {
        CAPTURE(n);
        Link link;
        const auto body = pattern(n, static_cast<uint8_t>(n));
        REQUIRE(link.node.send(0x01, body.data(), body.size()));
        link.settle();
        checkMessage(link.aux, 0x01, body);
    }
    al::MailboxEndpoint end;
    const auto big = pattern(al::kMaxMessageBytes + 1, 0);
    CHECK_FALSE(end.send(0x01, big.data(), big.size()));
    CHECK_FALSE(end.send(0x00, big.data(), 1));
    CHECK_FALSE(end.send(0x01, nullptr, 1));
    CHECK_FALSE(end.sending());
}

TEST_CASE("Aux mailbox: loss in each direction")
{
    struct Pattern {
        const char *name;
        std::function<bool(size_t)> request, reply;
    };
    uint32_t lcg = 12345;
    auto random = [&lcg](size_t) {
        lcg = lcg * 1103515245U + 12345U;
        return (lcg >> 16U) % 3U == 0U; // about a third lost
    };
    const std::vector<Pattern> patterns{
        {"every 3rd request", [](size_t i) { return i % 3 == 0; }, [](size_t) { return false; }},
        {"every 2nd reply", [](size_t) { return false; }, [](size_t i) { return i % 2 == 1; }},
        {"bursts both ways", [](size_t i) { return i % 10 < 3; }, [](size_t i) { return i % 7 < 2; }},
        {"random both ways", random, random},
    };
    for (const auto &p : patterns) {
        const std::string name = p.name;
        CAPTURE(name);
        Link link;
        link.lose_request = p.request;
        link.lose_reply = p.reply;
        for (uint8_t round = 1; round <= 5; ++round) {
            const auto request = pattern(30U + round * 17U, round);
            REQUIRE(link.node.send(round, request.data(), request.size()));
            link.settle();
            checkMessage(link.aux, round, request);
            link.aux.release();

            const auto response = pattern(round * 40U, static_cast<uint8_t>(round + 100U));
            REQUIRE(link.aux.send(static_cast<uint8_t>(round | 0x80U), response.data(), response.size()));
            link.settle();
            checkMessage(link.node, static_cast<uint8_t>(round | 0x80U), response);
            link.node.release();
        }
        CHECK(link.node.counters().dropped == 0);
        CHECK(link.aux.counters().dropped == 0);
        // Loss shows up as duplicates (a lost ack) or a gap (a lost fragment).
        const auto &a = link.aux.counters();
        const auto &n = link.node.counters();
        CHECK(a.duplicates + a.out_of_order + n.duplicates + n.out_of_order > 0);
    }
}

TEST_CASE("Aux mailbox: no periodic loss pattern stalls the stream")
{
    // A fixed go-back period would keep hitting the lost slots of a loss
    // pattern with the same period; the growing wait must get through.
    for (size_t period = 2; period <= 6; ++period) {
        for (size_t phase = 0; phase < period; ++phase) {
            for (int direction = 0; direction < 2; ++direction) {
                CAPTURE(period);
                CAPTURE(phase);
                CAPTURE(direction);
                Link link;
                auto lose = [period, phase](size_t i) { return i % period == phase; };
                (direction == 0 ? link.lose_request : link.lose_reply) = lose;
                const auto request = pattern(100, 1);
                REQUIRE(link.node.send(0x02, request.data(), request.size()));
                link.settle(400);
                checkMessage(link.aux, 0x02, request);
                link.aux.release();
                const auto response = pattern(100, 2);
                REQUIRE(link.aux.send(0x82, response.data(), response.size()));
                link.settle(400);
                checkMessage(link.node, 0x82, response);
            }
        }
    }
}

TEST_CASE("Aux mailbox: duplicates are dropped and acked again")
{
    al::MailboxEndpoint end;
    end.incoming(dataFragment(5, 1, 0, false, 21));
    CHECK(end.wantsExchange());
    CHECK(end.outgoing().ack == 5);
    CHECK_FALSE(end.wantsExchange());
    end.incoming(dataFragment(6, 1, 1, false, 21));
    end.incoming(dataFragment(5, 1, 0, false, 21)); // the sender went back: both are repeats
    end.incoming(dataFragment(6, 1, 1, false, 21));
    CHECK(end.counters().duplicates == 2);
    CHECK(end.wantsExchange());
    CHECK(end.outgoing().ack == 6);
    al::Fragment last = dataFragment(7, 1, 2, true, 1, 0x44);
    end.incoming(last);
    REQUIRE(end.hasMessage());
    CHECK(end.messageBytes() == 43);
    CHECK(end.message()[42] == 0x44);
    CHECK(end.counters().out_of_order == 0);
}

TEST_CASE("Aux mailbox: a fragment past a gap is ignored until the sender goes back")
{
    al::MailboxEndpoint end;
    end.incoming(dataFragment(10, 2, 0, false, 21));
    end.incoming(dataFragment(12, 2, 2, true, 1)); // FSEQ 11 was lost
    CHECK(end.counters().out_of_order == 1);
    CHECK(end.outgoing().ack == 10); // the ack stays, so the sender goes back
    end.incoming(dataFragment(11, 2, 1, false, 21));
    end.incoming(dataFragment(12, 2, 2, true, 1));
    REQUIRE(end.hasMessage());
    CHECK(end.messageBytes() == 43);
}

TEST_CASE("Aux mailbox: the sender goes back after a lost fragment")
{
    al::MailboxEndpoint tx;
    const auto body = pattern(63, 3); // three fragments
    REQUIRE(tx.send(0x04, body.data(), body.size()));
    const al::Fragment a = tx.outgoing();
    const al::Fragment b = tx.outgoing();
    CHECK(a.index == 0);
    CHECK(b.index == 1);
    CHECK(b.fseq == al::nextFseq(a.fseq));
    // No ack for a by the third exchange: a was lost, so go back.
    const al::Fragment c = tx.outgoing();
    CHECK(c.fseq == a.fseq);
    al::Fragment ack;
    ack.ack = a.fseq;
    tx.incoming(ack);
    const al::Fragment d = tx.outgoing(); // b again: the receiver ignored it past the gap
    CHECK(d.index == 1);
    ack.ack = d.fseq;
    tx.incoming(ack);
    const al::Fragment e = tx.outgoing();
    CHECK(e.index == 2);
    CHECK(e.last);
    // The last fragment alone: wait one exchange for its ack before repeating.
    CHECK(tx.outgoing().fseq == 0);
    ack.ack = e.fseq;
    tx.incoming(ack);
    CHECK_FALSE(tx.sending());
}

TEST_CASE("Aux mailbox: FSEQ wraps from 255 to 1")
{
    CHECK(al::nextFseq(254) == 255);
    CHECK(al::nextFseq(255) == 1);
    CHECK(al::nextFseq(0) == 1);

    al::MailboxEndpoint end;
    end.incoming(dataFragment(255, 3, 0, false, 21));
    end.incoming(dataFragment(1, 3, 1, true, 2));
    REQUIRE(end.hasMessage());
    CHECK(end.messageBytes() == 23);

    // Over a link: enough messages that both counters wrap more than once.
    Link link;
    link.lose_reply = [](size_t i) { return i % 5 == 2; };
    for (int round = 0; round < 40; ++round) {
        const auto body = pattern(170, static_cast<uint8_t>(round)); // 9 fragments
        REQUIRE(link.node.send(0x02, body.data(), body.size()));
        link.settle();
        checkMessage(link.aux, 0x02, body);
        link.aux.release();
    }
    CHECK(link.aux.counters().dropped == 0);
}

TEST_CASE("Aux mailbox: an index out of order drops the partial message")
{
    al::MailboxEndpoint end;
    end.incoming(dataFragment(1, 3, 0, false, 21));

    SUBCASE("a skipped index") { end.incoming(dataFragment(2, 3, 2, false, 21)); }
    SUBCASE("another message's fragment") { end.incoming(dataFragment(2, 4, 1, false, 21)); }
    CHECK(end.counters().dropped == 1);
    CHECK(end.outgoing().ack == 2); // accepted in FSEQ order, so the sender moves on
    end.incoming(dataFragment(3, 3, 3, true, 0)); // the rest of the lost message is dropped too
    CHECK_FALSE(end.hasMessage());

    end.incoming(dataFragment(4, 5, 0, true, 2)); // the next message starts clean
    REQUIRE(end.hasMessage());
    CHECK(end.messageId() == 5);
}

TEST_CASE("Aux mailbox: a message past 1024 bytes is dropped")
{
    al::MailboxEndpoint end;
    uint8_t fseq = 1;
    for (uint8_t index = 0; index < 48; ++index) {
        end.incoming(dataFragment(fseq, 1, index, false, 21));
        fseq = al::nextFseq(fseq);
    }
    CHECK(end.counters().dropped == 0);
    end.incoming(dataFragment(fseq, 1, 48, false, 21)); // 49 × 21 = 1029 bytes
    CHECK(end.counters().dropped == 1);
    CHECK_FALSE(end.hasMessage());
}

TEST_CASE("Aux mailbox: a DriveLink reboot needs the new-session reset")
{
    // The aux accepted a one-fragment request with FSEQ 1 from DriveLink's
    // previous boot, and a fresh DriveLink starts its FSEQ at 1 again.
    const auto hello = pattern(0, 0);
    Link link;
    REQUIRE(link.node.send(0x01, hello.data(), hello.size()));
    link.settle();
    REQUIRE(link.aux.hasMessage());
    link.aux.release();

    SUBCASE("without the reset the new request looks like a duplicate")
    {
        link.node = al::MailboxEndpoint{}; // the reboot
        REQUIRE(link.node.send(0x01, hello.data(), hello.size()));
        for (int i = 0; i < 10; ++i) {
            link.exchange();
        }
        CHECK_FALSE(link.aux.hasMessage());
        CHECK(link.aux.counters().duplicates > 0);
    }
    SUBCASE("commands with the new-session flag reset the aux's streams")
    {
        link.node = al::MailboxEndpoint{};
        link.aux.reset(); // what the aux does on kNewSession
        link.prepared = al::Fragment{};
        REQUIRE(link.node.send(0x01, hello.data(), hello.size()));
        link.settle();
        checkMessage(link.aux, 0x01, hello);
    }
}

TEST_CASE("Aux mailbox: a waiting message holds the peer back")
{
    Link link;
    const auto a = pattern(5, 1);
    const auto b = pattern(30, 2);
    REQUIRE(link.node.send(0x01, a.data(), a.size()));
    link.settle();
    REQUIRE(link.aux.hasMessage());
    REQUIRE(link.node.send(0x02, b.data(), b.size()));
    for (int i = 0; i < 20; ++i) {
        link.exchange();
    }
    checkMessage(link.aux, 0x01, a); // not overwritten
    CHECK(link.node.sending());
    link.aux.release();
    link.settle();
    checkMessage(link.aux, 0x02, b);
}

TEST_CASE("Aux mailbox: reset forgets both directions but keeps the FSEQ counter")
{
    al::MailboxEndpoint end;
    const auto body = pattern(40, 0);
    REQUIRE(end.send(0x01, body.data(), body.size()));
    const uint8_t first = end.outgoing().fseq;
    end.incoming(dataFragment(9, 2, 0, true, 0));
    REQUIRE(end.hasMessage());
    end.reset();
    CHECK_FALSE(end.sending());
    CHECK_FALSE(end.hasMessage());
    CHECK_FALSE(end.wantsExchange());
    CHECK(end.outgoing().ack == 0);
    end.incoming(dataFragment(9, 2, 0, true, 0)); // any FSEQ starts the stream after a reset
    CHECK(end.hasMessage());
    REQUIRE(end.send(0x01, body.data(), body.size()));
    CHECK(end.outgoing().fseq == al::nextFseq(first));
}

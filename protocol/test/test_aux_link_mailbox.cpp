#include "doctest.h"

#include <array>
#include <cstdint>
#include <functional>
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

/// DriveLink and an aux exchanging mailbox frames. As on the real link, the
/// aux's reply to an exchange is prepared before it (after the previous
/// request), so a reply can ack only the previous request's fragment. Every
/// frame goes through the encoder and decoder.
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
        const bool request_lost = lose_request(exchanges);
        if (!request_lost) {
            REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxRequest, h, got) ==
                    al::FrameError::None);
            aux.incoming(got);
        }
        REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxReply, 1, 0}, prepared) ==
                al::kMailboxFrameBytes);
        if (!lose_reply(exchanges)) {
            REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxReply, h, got) ==
                    al::FrameError::None);
            node.incoming(got);
        }
        if (!request_lost) {
            prepared = aux.outgoing(); // the next "mailbox follows" request lets the aux prepare
        }
        ++exchanges;
    }

    /// Run exchanges while either side wants one, up to a limit.
    void settle(size_t limit = 2000)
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

} // namespace

TEST_CASE("Aux mailbox frame: round trip and golden idle frame")
{
    std::array<uint8_t, al::kMailboxFrameBytes> wire{};
    al::Fragment f;
    f.fseq = 9;
    f.ack = 4;
    f.msg_id = 0x81;
    f.index = 2;
    f.last = true;
    f.len = 3;
    f.data[0] = 0xA1;
    f.data[2] = 0xA3;
    REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxReply, 0x10, 3}, f) == 32);
    CHECK(wire[4] == 9);
    CHECK(wire[5] == 4);
    CHECK(wire[6] == 0x81);
    CHECK(wire[7] == 0x82);
    CHECK(wire[8] == 3);

    al::FrameHeader h;
    al::Fragment got;
    REQUIRE(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxReply, h, got) == al::FrameError::None);
    CHECK(h.node_id == 0x10);
    CHECK(got.fseq == 9);
    CHECK(got.ack == 4);
    CHECK(got.msg_id == 0x81);
    CHECK(got.index == 2);
    CHECK(got.last);
    CHECK(got.len == 3);
    CHECK(got.data == f.data);
    CHECK(al::decodeMailbox(wire.data(), 31, al::Kind::MailboxReply, h, got) == al::FrameError::Short);
    CHECK(al::decodeMailbox(wire.data(), 32, al::Kind::MailboxRequest, h, got) == al::FrameError::Kind);
    CHECK(al::decodeMailbox(wire.data(), 32, al::Kind::CyclicReply, h, got) == al::FrameError::Kind);

    // docs/protocol/aux-link.md, "Golden frames": an idle request acking FSEQ 7.
    al::Fragment idle;
    idle.ack = 7;
    REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 1}, idle) == 32);
    std::array<uint8_t, 32> golden{0x01, 0x02, 0x00, 0x01, 0x00, 0x07};
    golden[30] = 0xFC;
    golden[31] = 0x0F;
    CHECK(wire == golden);
}

TEST_CASE("Aux mailbox frame: malformed fragments")
{
    std::array<uint8_t, al::kMailboxFrameBytes> wire{};
    al::FrameHeader h{al::Kind::CyclicRequest, 55, 44};
    al::Fragment got;
    got.ack = 99;

    al::Fragment good;
    good.fseq = 1;
    good.msg_id = 1;
    good.last = true;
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
        al::Fragment raw = good;
        REQUIRE(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 0}, raw) == 32);
        wire[4] = f.fseq;
        wire[6] = f.msg_id;
        wire[7] = static_cast<uint8_t>(f.index | (f.last ? al::kLastFragment : 0));
        wire[8] = f.len;
        for (size_t i = 0; i < al::kFragmentDataBytes; ++i) {
            wire[9 + i] = f.data[i];
        }
        REQUIRE(al::sealFrame(wire.data(), wire.size(), {al::Kind::MailboxRequest, 0, 0}, al::kMailboxPayloadBytes) ==
                32);
        CHECK(al::decodeMailbox(wire.data(), wire.size(), al::Kind::MailboxRequest, h, got) ==
              al::FrameError::Malformed);
    }
    CHECK(got.ack == 99);
    CHECK(h.node_id == 55);
    CHECK(al::encodeMailbox(wire.data(), wire.size(), {al::Kind::CyclicRequest, 0, 0}, good) == 0);
    CHECK(al::encodeMailbox(wire.data(), 31, {al::Kind::MailboxRequest, 0, 0}, good) == 0);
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

TEST_CASE("Aux mailbox: request and response without loss")
{
    Link link;
    const auto request = pattern(50, 1); // three fragments: 21 + 21 + 8
    REQUIRE(link.node.send(0x02, request.data(), request.size()));
    CHECK_FALSE(link.node.send(0x03, request.data(), 1)); // one message at a time
    link.settle();
    checkMessage(link.aux, 0x02, request);
    // Stop-and-wait: one fragment per two exchanges, then one to deliver the last ack.
    CHECK(link.exchanges <= 2 * 3 + 1);

    const auto response = pattern(3, 9);
    link.aux.release();
    REQUIRE(link.aux.send(0x82, response.data(), response.size()));
    CHECK(link.aux.wantsExchange());
    link.settle();
    checkMessage(link.node, 0x82, response);
    CHECK_FALSE(link.aux.sending());
    CHECK(link.node.counters().dropped == 0);
    CHECK(link.aux.counters().dropped == 0);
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
        CAPTURE(p.name);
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
        CHECK(link.aux.counters().duplicates + link.node.counters().duplicates > 0);
    }
}

TEST_CASE("Aux mailbox: duplicates are dropped and acked again")
{
    al::MailboxEndpoint end;
    al::Fragment f;
    f.fseq = 5;
    f.msg_id = 1;
    f.len = 21;
    f.data.fill(0x33);
    end.incoming(f);
    CHECK(end.wantsExchange());
    CHECK(end.outgoing().ack == 5);
    CHECK_FALSE(end.wantsExchange());
    end.incoming(f); // the ack was lost; the peer repeats
    CHECK(end.counters().duplicates == 1);
    CHECK(end.wantsExchange());
    CHECK(end.outgoing().ack == 5);
    f.fseq = 6;
    f.index = 1;
    f.last = true;
    f.len = 1;
    f.data.fill(0);
    f.data[0] = 0x44;
    end.incoming(f);
    REQUIRE(end.hasMessage());
    CHECK(end.messageBytes() == 22);
    CHECK(end.message()[21] == 0x44);
}

TEST_CASE("Aux mailbox: an out-of-order fragment drops the partial message")
{
    al::MailboxEndpoint end;
    al::Fragment f;
    f.fseq = 1;
    f.msg_id = 3;
    f.len = 21;
    end.incoming(f); // index 0

    SUBCASE("a skipped index")
    {
        f.fseq = 2;
        f.index = 2;
        end.incoming(f);
    }
    SUBCASE("another message's fragment")
    {
        f.fseq = 2;
        f.index = 1;
        f.msg_id = 4;
        end.incoming(f);
    }
    CHECK(end.counters().dropped == 1);
    CHECK(end.outgoing().ack == 2); // acked, so the peer moves on
    f.fseq = 3;
    f.index = 2;
    f.msg_id = 3;
    f.last = true;
    f.len = 0;
    end.incoming(f); // the rest of the lost message is dropped too
    CHECK_FALSE(end.hasMessage());

    f.fseq = 4; // the next message starts clean
    f.index = 0;
    f.msg_id = 5;
    f.len = 2;
    f.data[0] = 1;
    f.data[1] = 2;
    end.incoming(f);
    REQUIRE(end.hasMessage());
    CHECK(end.messageId() == 5);
}

TEST_CASE("Aux mailbox: a reset peer costs at most the message in flight")
{
    Link link;
    const auto first = pattern(100, 1);
    REQUIRE(link.node.send(0x02, first.data(), first.size()));
    for (int i = 0; i < 4; ++i) {
        link.exchange(); // part of the message arrives
    }
    link.aux.reset(); // the aux reboots
    link.prepared = al::Fragment{};
    link.settle();
    CHECK_FALSE(link.aux.hasMessage());
    CHECK(link.aux.counters().dropped == 0); // a fresh receiver had no partial to drop
    CHECK_FALSE(link.node.sending());

    const auto second = pattern(60, 2);
    REQUIRE(link.node.send(0x01, second.data(), second.size()));
    link.settle();
    checkMessage(link.aux, 0x01, second);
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

TEST_CASE("Aux mailbox: reset forgets both directions")
{
    al::MailboxEndpoint end;
    const auto body = pattern(40, 0);
    REQUIRE(end.send(0x01, body.data(), body.size()));
    al::Fragment f;
    f.fseq = 9;
    f.msg_id = 2;
    f.last = true;
    end.incoming(f);
    REQUIRE(end.hasMessage());
    end.reset();
    CHECK_FALSE(end.sending());
    CHECK_FALSE(end.hasMessage());
    CHECK_FALSE(end.wantsExchange());
    CHECK(end.outgoing().ack == 0);
    end.incoming(f); // FSEQ 9 is new again after a reset
    CHECK(end.hasMessage());
}

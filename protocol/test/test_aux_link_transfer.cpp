#include "doctest.h"

#include <array>
#include <cstdint>

#include "drivelink/protocol/aux_link/transfer.hpp"

using namespace drivelink::protocol::aux_link;
namespace link = drivelink::protocol::aux_link;

namespace {

link::Layout rawLayout()
{
    link::Layout l;
    for (int i = 0; i < 4; ++i) {
        l.add(link::ChannelClass::Motor);
    }
    for (int i = 0; i < 4; ++i) {
        l.add(link::ChannelClass::Encoder);
    }
    return l; // cmd 21, state 45
}

link::Layout servoLayout()
{
    link::Layout l;
    for (int i = 0; i < 4; ++i) {
        l.add(link::ChannelClass::Servo);
    }
    return l; // cmd 29, state 13
}

link::Layout maxEncoderLayout()
{
    link::Layout l;
    for (size_t i = 0; i < link::kMaxChannels; ++i) {
        l.add(link::ChannelClass::Encoder);
    }
    return l; // cmd 13, state 141
}

} // namespace

TEST_CASE("roundUp4 and max transfer constants")
{
    CHECK(roundUp4(0) == 0);
    CHECK(roundUp4(1) == 4);
    CHECK(roundUp4(4) == 4);
    CHECK(roundUp4(13) == 16);
    CHECK(roundUp4(45) == 48);
    CHECK(roundUp4(141) == 144);
    CHECK(kMaxCyclicTransferBytes == 244);
    CHECK(kMaxTransferBytes == 276);
}

TEST_CASE("Closed-loop transfer limits preserve packed SPI and I2C offsets")
{
    Layout four_full;
    for (size_t i = 0; i < 4; ++i) {
        REQUIRE(four_full.add(ChannelClass::ClosedLoop, Telemetry::Full));
    }
    CHECK(four_full.stateFrameBytes() == kMaxStateFrameBytes);
    const auto spi = transferGeometry(Transport::Spi, four_full);
    CHECK(spi.rx_mailbox_offset == 244);
    CHECK(spi.txBytes(true) == kMaxTransferBytes);
    const auto i2c = transferGeometry(Transport::I2c, four_full);
    CHECK(i2c.rx_mailbox_offset == 49);
    CHECK(i2c.tx_mailbox_offset == 241);
    std::array<uint8_t, kMaxTransferBytes> out{};
    const std::array<uint8_t, kMaxStateFrameBytes> cyclic{};
    std::array<uint8_t, kMailboxFrameBytes> mailbox{};
    mailbox.front() = 0xA5;
    CHECK(packReply(Transport::Spi, four_full, cyclic, mailbox, out.data(), out.size()) == 276);
    CHECK(out[241] == 0);
    CHECK(out[244] == 0xA5);
    CHECK(packReply(Transport::I2c, four_full, cyclic, mailbox, out.data(), out.size()) == 273);
    CHECK(out[241] == 0xA5);

    REQUIRE(four_full.add(ChannelClass::ClosedLoop));
    CHECK(transferGeometry(Transport::Spi, four_full).rxBytes(false) == 0);
    CHECK(transferGeometry(Transport::I2c, four_full).txBytes(false) == 0);
    CHECK(packReply(Transport::Spi, four_full, cyclic, mailbox, out.data(), out.size()) == 0);
}

TEST_CASE("transferGeometry matches SPI padding and I2C concatenation")
{
    const link::Layout empty;
    const link::Layout raw = rawLayout();
    const link::Layout servo = servoLayout();
    const link::Layout max_enc = maxEncoderLayout();

    // Empty: cmd 13, state 13.
    {
        const auto spi = transferGeometry(link::Transport::Spi, empty);
        CHECK(spi.rx_cyclic_bytes == 16);
        CHECK(spi.tx_cyclic_bytes == 16);
        CHECK(spi.rx_mailbox_offset == 16);
        CHECK(spi.tx_mailbox_offset == 16);
        CHECK(spi.rxBytes(false) == 16);
        CHECK(spi.rxBytes(true) == 48);
        CHECK(spi.txBytes(false) == 16);
        CHECK(spi.txBytes(true) == 48);

        const auto i2c = transferGeometry(link::Transport::I2c, empty);
        CHECK(i2c.rx_cyclic_bytes == 13);
        CHECK(i2c.tx_cyclic_bytes == 13);
        CHECK(i2c.rxBytes(true) == 45);
        CHECK(i2c.txBytes(true) == 45);
    }

    // Raw (4 motors + 4 encoders): cmd 21, state 45 -> SPI L = 48.
    {
        const auto spi = transferGeometry(link::Transport::Spi, raw);
        CHECK(spi.rx_cyclic_bytes == 48);
        CHECK(spi.tx_cyclic_bytes == 48);
        CHECK(spi.rxBytes(true) == 80);
        CHECK(spi.txBytes(true) == 80);

        const auto i2c = transferGeometry(link::Transport::I2c, raw);
        CHECK(i2c.rx_cyclic_bytes == 21);
        CHECK(i2c.tx_cyclic_bytes == 45);
        CHECK(i2c.rx_mailbox_offset == 21);
        CHECK(i2c.tx_mailbox_offset == 45);
        CHECK(i2c.rxBytes(true) == 53);
        CHECK(i2c.txBytes(true) == 77);
    }

    // Servo (4 servos): cmd 29, state 13 -> SPI L = 32.
    {
        const auto spi = transferGeometry(link::Transport::Spi, servo);
        CHECK(spi.rx_cyclic_bytes == 32);
        CHECK(spi.tx_cyclic_bytes == 32);
        CHECK(spi.txBytes(true) == 64);

        const auto i2c = transferGeometry(link::Transport::I2c, servo);
        CHECK(i2c.rx_cyclic_bytes == 29);
        CHECK(i2c.tx_cyclic_bytes == 13);
        CHECK(i2c.rxBytes(true) == 61);
        CHECK(i2c.txBytes(true) == 45);
    }

    // Max encoders (16): cmd 13, state 141 -> SPI L = 144, packed = 176.
    {
        const auto spi = transferGeometry(link::Transport::Spi, max_enc);
        CHECK(spi.tx_cyclic_bytes == 144);
        CHECK(spi.txBytes(true) == 176);

        const auto i2c = transferGeometry(link::Transport::I2c, max_enc);
        CHECK(i2c.rx_cyclic_bytes == 13);
        CHECK(i2c.tx_cyclic_bytes == 141);
        CHECK(i2c.txBytes(true) == 173);
    }
}

TEST_CASE("packReply and packRequest pad SPI with zeros and concatenate I2C")
{
    const link::Layout raw = rawLayout();
    std::array<uint8_t, 45> state{};
    for (size_t i = 0; i < state.size(); ++i) {
        state[i] = static_cast<uint8_t>(0xA0U + i);
    }
    std::array<uint8_t, 21> cmd{};
    for (size_t i = 0; i < cmd.size(); ++i) {
        cmd[i] = static_cast<uint8_t>(0x10U + i);
    }
    std::array<uint8_t, link::kMailboxFrameBytes> mbx{};
    for (size_t i = 0; i < mbx.size(); ++i) {
        mbx[i] = static_cast<uint8_t>(0x50U + i);
    }

    std::array<uint8_t, kMaxTransferBytes> out{};
    out.fill(0xEE);

    // SPI packed reply: 45 B state, 3 B zero pad, 32 B mailbox = 80 B.
    CHECK(packReply(link::Transport::Spi, raw, state, mbx, out.data(), out.size()) == 80);
    for (size_t i = 0; i < 45; ++i) {
        CHECK(out[i] == state[i]);
    }
    CHECK(out[45] == 0);
    CHECK(out[46] == 0);
    CHECK(out[47] == 0);
    for (size_t i = 0; i < mbx.size(); ++i) {
        CHECK(out[48 + i] == mbx[i]);
    }

    // SPI unpacked request: 21 B cmd, 27 B zero pad = 48 B.
    out.fill(0xEE);
    CHECK(packRequest(link::Transport::Spi, raw, cmd, {}, out.data(), out.size()) == 48);
    for (size_t i = 0; i < 21; ++i) {
        CHECK(out[i] == cmd[i]);
    }
    for (size_t i = 21; i < 48; ++i) {
        CHECK(out[i] == 0);
    }

    // I2C packed reply: 45 B state + 32 B mailbox = 77 B (no padding).
    out.fill(0xEE);
    CHECK(packReply(link::Transport::I2c, raw, state, mbx, out.data(), out.size()) == 77);
    for (size_t i = 0; i < 45; ++i) {
        CHECK(out[i] == state[i]);
    }
    for (size_t i = 0; i < mbx.size(); ++i) {
        CHECK(out[45 + i] == mbx[i]);
    }

    // I2C packed request: 21 B cmd + 32 B mailbox = 53 B.
    out.fill(0xEE);
    CHECK(packRequest(link::Transport::I2c, raw, cmd, mbx, out.data(), out.size()) == 53);
    for (size_t i = 0; i < 21; ++i) {
        CHECK(out[i] == cmd[i]);
    }
    for (size_t i = 0; i < mbx.size(); ++i) {
        CHECK(out[21 + i] == mbx[i]);
    }

    // Bad inputs return 0.
    CHECK(packReply(link::Transport::Spi, raw, state, mbx, nullptr, out.size()) == 0);
    CHECK(packReply(link::Transport::Spi, raw, state, mbx, out.data(), 79) == 0);
    CHECK(packReply(link::Transport::Spi, raw, cmd, {}, out.data(), out.size()) == 0); // wrong cyclic length
    std::array<uint8_t, 10> bad_mbx{};
    CHECK(packReply(link::Transport::Spi, raw, state, bad_mbx, out.data(), out.size()) == 0);
}

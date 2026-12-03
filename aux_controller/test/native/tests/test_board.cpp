#include "doctest.h"
#include "aux_test/test_boards.hpp"

using namespace aux_test;

TEST_CASE("board: the test boards are valid")
{
    CHECK(checkBoard(stmBoard()) == BoardError::None);
    CHECK(checkBoard(espBoard()) == BoardError::None);
}

TEST_CASE("board: node id adds the straps")
{
    const Board esp = espBoard();
    CHECK(nodeId(esp, 0) == 0x20);
    CHECK(nodeId(esp, 0b01) == 0x21);
    CHECK(nodeId(esp, 0b11) == 0x23);
    CHECK(nodeId(esp, 0xFF) == 0x23); // levels past the board's straps are ignored
    const Board stm = stmBoard();
    CHECK(nodeId(stm, 0xFF) == 2); // no straps
}

TEST_CASE("board: I2C node ids stay in 0x08..0x77 for every strap setting")
{
    Board b = espBoard();
    b.node_id_base = 0x07;
    CHECK(checkBoard(b) == BoardError::NodeId);
    b.node_id_base = 0x74; // 0x74 + 3 = 0x77
    CHECK(checkBoard(b) == BoardError::None);
    b.node_id_base = 0x75; // 0x75 + 3 = 0x78
    CHECK(checkBoard(b) == BoardError::NodeId);
}

TEST_CASE("board: SPI node ids fit a byte")
{
    Board b = stmBoard();
    static constexpr std::array<uint8_t, 2> straps{0x30, 0x31};
    b.strap_pins = straps;
    b.node_id_base = 0xFC;
    CHECK(checkBoard(b) == BoardError::None);
    b.node_id_base = 0xFD;
    CHECK(checkBoard(b) == BoardError::NodeId);
}

TEST_CASE("board: channel and strap limits")
{
    Board b = stmBoard();
    b.max_channels = 0;
    CHECK(checkBoard(b) == BoardError::MaxChannels);
    b.max_channels = 17;
    CHECK(checkBoard(b) == BoardError::MaxChannels);
    b = stmBoard();
    static constexpr std::array<uint8_t, 4> straps{0x30, 0x31, 0x32, 0x33};
    b.strap_pins = straps;
    CHECK(checkBoard(b) == BoardError::Straps);
}

TEST_CASE("board: pin table errors")
{
    Board b = stmBoard();
    static constexpr std::array dup{pin(0x08, 0, {cap(kPwm, kTimer, 1, 1)}), pin(0x08, 0, {cap(kPwm, kTimer, 1, 2)})};
    b.pins = dup;
    CHECK(checkBoard(b) == BoardError::DuplicatePin);

    static constexpr std::array flags{pin(0x08, 0x02, {cap(kPwm, kTimer, 1, 1)})};
    b.pins = flags;
    CHECK(checkBoard(b) == BoardError::PinFlags);

    static constexpr std::array none{pin(0x08, 0, {})};
    b.pins = none;
    CHECK(checkBoard(b) == BoardError::Capability);

    static constexpr std::array empty_fn{pin(0x08, 0, {cap(0, kTimer, 1, 1)})};
    b.pins = empty_fn;
    CHECK(checkBoard(b) == BoardError::Capability);

    static constexpr std::array unknown_fn{pin(0x08, 0, {cap(0x20, kTimer, 1, 1)})};
    b.pins = unknown_fn;
    CHECK(checkBoard(b) == BoardError::Capability);

    static constexpr std::array bad_kind{pin(0x08, 0, {cap(kPwm, static_cast<link::PeripheralKind>(9), 1, 1)})};
    b.pins = bad_kind;
    CHECK(checkBoard(b) == BoardError::Capability);

    // DIR only from GPIO, and GPIO only for DIR.
    static constexpr std::array gpio_pwm{pin(0x08, 0, {cap(kPwm, kGpio, kAny, kAny)})};
    b.pins = gpio_pwm;
    CHECK(checkBoard(b) == BoardError::Capability);
    static constexpr std::array timer_dir{pin(0x08, 0, {cap(fn::kMotorDir | fn::kMotorPwm, kTimer, 1, 1)})};
    b.pins = timer_dir;
    CHECK(checkBoard(b) == BoardError::Capability);
}

TEST_CASE("board: reserved pins are never listed nor reserved twice")
{
    Board b = stmBoard();
    static constexpr std::array listed{pin(0x1C, 0, {cap(kPwm, kTimer, 1, 1)})};
    b.pins = listed;
    CHECK(checkBoard(b) == BoardError::ReservedPin);

    b = stmBoard();
    static constexpr std::array enable_listed{pin(0x20, 0, {cap(kPwm, kTimer, 1, 1)})};
    b.pins = enable_listed;
    CHECK(checkBoard(b) == BoardError::ReservedPin);

    b = stmBoard();
    b.driver_enable_pin = 0x1D; // also a transport pin
    CHECK(checkBoard(b) == BoardError::ReservedPin);

    b = espBoard();
    static constexpr std::array<uint8_t, 2> straps{40, 40};
    b.strap_pins = straps;
    CHECK(checkBoard(b) == BoardError::ReservedPin);

    b = stmBoard();
    static constexpr std::array<uint8_t, 9> many{0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38};
    b.transport_pins = many;
    CHECK(checkBoard(b) == BoardError::ReservedPin);
}

TEST_CASE("board: pools")
{
    Board b = espBoard();
    static constexpr std::array no_pcnt{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
    };
    b.pools = no_pcnt;
    CHECK(checkBoard(b) == BoardError::MissingPool);

    static constexpr std::array zero{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
        PeripheralPool{link::PeripheralKind::Pcnt, 0, 0},
    };
    b.pools = zero;
    CHECK(checkBoard(b) == BoardError::MissingPool);

    static constexpr std::array dup{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
        PeripheralPool{link::PeripheralKind::Pcnt, 2, 0},
        PeripheralPool{link::PeripheralKind::Mcpwm, 1, 0},
    };
    b.pools = dup;
    CHECK(checkBoard(b) == BoardError::Pools);

    static constexpr std::array gpio{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
        PeripheralPool{link::PeripheralKind::Pcnt, 2, 0},
        PeripheralPool{link::PeripheralKind::Gpio, 8, 0},
    };
    b.pools = gpio;
    CHECK(checkBoard(b) == BoardError::Pools);

    static constexpr std::array unknown{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0},
        PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
        PeripheralPool{link::PeripheralKind::Pcnt, 2, 0},
        PeripheralPool{static_cast<link::PeripheralKind>(6), 1, 0},
    };
    b.pools = unknown;
    CHECK(checkBoard(b) == BoardError::Pools);

    // More pools than kinds: refused before any could be indexed.
    static constexpr std::array six{
        PeripheralPool{link::PeripheralKind::Mcpwm, 3, 0}, PeripheralPool{link::PeripheralKind::Ledc, 4, 2},
        PeripheralPool{link::PeripheralKind::Pcnt, 2, 0},  PeripheralPool{link::PeripheralKind::Timer, 1, 0},
        PeripheralPool{static_cast<link::PeripheralKind>(6), 1, 0},
        PeripheralPool{static_cast<link::PeripheralKind>(7), 1, 0},
    };
    b.pools = six;
    CHECK(checkBoard(b) == BoardError::Pools);
}

TEST_CASE("board: a kind is either pooled or fixed")
{
    Board b = espBoard();
    static constexpr std::array mixed{espPin(1), pin(2, 0, {cap(fn::kMotorPwm, link::PeripheralKind::Mcpwm, 0, 0)})};
    b.pins = mixed;
    CHECK(checkBoard(b) == BoardError::MixedUnits);
}

TEST_CASE("board: a capability's functions fit its peripheral kind")
{
    Board b = espBoard();
    static constexpr std::array pcnt_pwm{
        pin(1, 0, {cap(fn::kMotorPwm, link::PeripheralKind::Pcnt, kAny, kAny)})};
    b.pins = pcnt_pwm;
    CHECK(checkBoard(b) == BoardError::Capability);
    static constexpr std::array ledc_enc{
        pin(1, 0, {cap(fn::kEncoderA, link::PeripheralKind::Ledc, kAny, kAny)})};
    b.pins = ledc_enc;
    CHECK(checkBoard(b) == BoardError::Capability);
    static constexpr std::array ledc_motor{
        pin(1, 0, {cap(fn::kMotorPwm | fn::kServoPwm, link::PeripheralKind::Ledc, kAny, kAny)})};
    b.pins = ledc_motor;
    CHECK(checkBoard(b) == BoardError::None);
}

TEST_CASE("board: a fixed unit names its channel")
{
    Board b = stmBoard();
    static constexpr std::array any_channel{pin(0x08, 0, {cap(kPwm, kTimer, 1, kAny)})};
    b.pins = any_channel;
    CHECK(checkBoard(b) == BoardError::Capability);
}

TEST_CASE("board: limits")
{
    Board b = stmBoard();
    b.limits.motor_freq_min_hz = 50000;
    CHECK(checkBoard(b) == BoardError::Limits);
    b = stmBoard();
    b.limits.servo_freq_min_hz = 500;
    CHECK(checkBoard(b) == BoardError::Limits);
}

TEST_CASE("board: lookups")
{
    const Board b = espBoard();
    CHECK(isReservedPin(b, 8));
    CHECK(isReservedPin(b, 41));
    CHECK(isReservedPin(b, 10));
    CHECK_FALSE(isReservedPin(b, 1));
    REQUIRE(findPin(b, 3) != nullptr);
    CHECK(findPin(b, 3)->code == 3);
    CHECK(findPin(b, 30) == nullptr);
    REQUIRE(findPool(b, link::PeripheralKind::Ledc) != nullptr);
    CHECK(findPool(b, link::PeripheralKind::Ledc)->units == 4);
    CHECK(findPool(b, link::PeripheralKind::Timer) == nullptr);
}

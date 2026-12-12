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

TEST_CASE("board: generated table and electrical reservations must agree")
{
    Board b = espBoard();
    b.hardware = nullptr;
    CHECK(checkBoard(b) == BoardError::Hardware);
    b = espBoard();
    b.hardware = &kStmBoard;
    CHECK(checkBoard(b) == BoardError::Hardware);

    b = espBoard();
    b.driver_enable_pin = b.transport_pins.front();
    CHECK(checkBoard(b) == BoardError::ReservedPin);
    b.driver_enable_pin = 1;
    CHECK(checkBoard(b) == BoardError::ReservedPin);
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

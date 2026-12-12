#include "drivelink/hwcaps/board.hpp"

namespace drivelink::hwcaps {

const PinDesc *findPin(const Mcu &mcu, uint8_t code) noexcept
{
    size_t lo = 0;
    size_t hi = mcu.pins.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const uint8_t c = mcu.pins[mid].code;
        if (c == code) {
            return &mcu.pins[mid];
        }
        if (c < code) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return nullptr;
}

const PeripheralPool *findPool(const Mcu &mcu, PeripheralKind peripheral) noexcept
{
    for (const PeripheralPool &pool : mcu.pools) {
        if (pool.peripheral == peripheral) {
            return &pool;
        }
    }
    return nullptr;
}

PeripheralKind defaultPeripheralFor(const Mcu &mcu, PinFunction fn) noexcept
{
    switch (fn) {
        case PinFunction::None:
            return PeripheralKind::None;
        case PinFunction::GpioIn:
        case PinFunction::GpioOut:
        case PinFunction::GpioOpenDrain:
            return PeripheralKind::Gpio;
        case PinFunction::MotorPwm:
            return mcu.gpio_matrix ? PeripheralKind::Mcpwm : PeripheralKind::Timer;
        case PinFunction::ServoPwm:
            return mcu.gpio_matrix ? PeripheralKind::Ledc : PeripheralKind::Timer;
        case PinFunction::EncoderA:
        case PinFunction::EncoderB:
            return mcu.gpio_matrix ? PeripheralKind::Pcnt : PeripheralKind::Timer;
        case PinFunction::I2cSda:
        case PinFunction::I2cScl:
            return PeripheralKind::I2c;
        case PinFunction::SpiSclk:
        case PinFunction::SpiMosi:
        case PinFunction::SpiMiso:
        case PinFunction::SpiNss:
        case PinFunction::SpiCs:
            return PeripheralKind::Spi;
        case PinFunction::UartTx:
        case PinFunction::UartRx:
            return PeripheralKind::Uart;
    }
    return PeripheralKind::None;
}

const PinAltFunc *findAltFunc(const PinDesc &pin, PinFunction fn, uint8_t unit, PeripheralKind peripheral) noexcept
{
    for (const PinAltFunc &af : pin.alt_funcs) {
        if (af.fn != fn) {
            continue;
        }
        if (peripheral != PeripheralKind::None && af.peripheral != peripheral) {
            continue;
        }
        if (unit != kNoUnit && af.unit != unit) {
            continue;
        }
        return &af;
    }
    return nullptr;
}

bool pinSupportsFunction(const Mcu &mcu, const PinDesc &pin, PinFunction fn) noexcept
{
    if (fn == PinFunction::None) {
        return false;
    }
    if (!isPeripheralFunction(fn)) {
        return true;
    }
    if (mcu.gpio_matrix) {
        return findPool(mcu, defaultPeripheralFor(mcu, fn)) != nullptr;
    }
    if (fn == PinFunction::SpiCs) {
        return true;
    }
    return findAltFunc(pin, fn) != nullptr;
}

const PinOverlay *findOverlay(const Board &board, uint8_t code) noexcept
{
    for (const PinOverlay &ov : board.overlays) {
        if (ov.code == code) {
            return &ov;
        }
    }
    return nullptr;
}

uint8_t pinFlags(const Board &board, uint8_t code) noexcept
{
    if (board.mcu == nullptr) {
        return pin_flag::kNone;
    }
    const PinDesc *pin = findPin(*board.mcu, code);
    if (pin == nullptr) {
        return pin_flag::kNone;
    }
    uint8_t flags = pin->flags;
    if (const PinOverlay *ov = findOverlay(board, code)) {
        flags |= ov->flags;
    }
    return flags;
}

const char *pinLabel(const Board &board, uint8_t code) noexcept
{
    if (const PinOverlay *ov = findOverlay(board, code)) {
        return ov->label != nullptr ? ov->label : "";
    }
    return "";
}

bool isModulePinAllowed(const Board &board, uint8_t code) noexcept
{
    if (board.mcu == nullptr || findPin(*board.mcu, code) == nullptr) {
        return false;
    }
    const uint8_t flags = pinFlags(board, code);
    return (flags & (pin_flag::kReserved | pin_flag::kLinkOnly)) == 0U;
}

bool isLinkPinAllowed(const Board &board, uint8_t code) noexcept
{
    if (!usesUartLink(board) || board.mcu == nullptr || findPin(*board.mcu, code) == nullptr) {
        return false;
    }
    return (pinFlags(board, code) & pin_flag::kReserved) == 0U;
}

} // namespace drivelink::hwcaps

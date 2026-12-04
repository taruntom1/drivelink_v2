// The NRST seam for native builds: no pin, only its recorded state.

#include <array>
#include <atomic>

#include "mod_aux_link/reset_line.hpp"
#include "native_reset_line.hpp"

namespace mod_aux_link {
namespace {

std::array<std::atomic<native::ResetLineState>, 256> s_lines{};
std::atomic<bool> s_fail_next{false};

class NativeResetLine final : public hw::ResetLine {
public:
    explicit NativeResetLine(uint8_t pin) : m_pin(pin) { s_lines[m_pin].store(native::ResetLineState::Released); }
    ~NativeResetLine() override { s_lines[m_pin].store(native::ResetLineState::Closed); }

    NativeResetLine(const NativeResetLine &) = delete;
    NativeResetLine &operator=(const NativeResetLine &) = delete;

    core_os::Err hold(bool in_reset) override
    {
        s_lines[m_pin].store(in_reset ? native::ResetLineState::Held : native::ResetLineState::Released);
        return core_os::kOk;
    }

private:
    uint8_t m_pin;
};

} // namespace

namespace native {

ResetLineState resetLine(uint8_t pin) { return s_lines[pin].load(); }

void failNextResetLine() { s_fail_next.store(true); }

} // namespace native

std::unique_ptr<hw::ResetLine> hw::openResetLine(uint8_t pin, core_os::Err &err)
{
    if (s_fail_next.exchange(false)) {
        err = -1;
        return nullptr;
    }
    err = core_os::kOk;
    return std::make_unique<NativeResetLine>(pin);
}

} // namespace mod_aux_link

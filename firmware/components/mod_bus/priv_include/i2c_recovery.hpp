#pragma once

#include <algorithm>
#include <cstdint>

#include "bus_master/i2c_clear.hpp"

namespace mod_bus {

using bus_master::I2cClearResult;

struct I2cRecoveryAttempt {
    bool clocked = false; // ran the GPIO clear procedure
    bool reopened = false;
    uint8_t before = 0;
    I2cClearResult clear;
    int32_t driver_error = 0;
};

/// Policy and driver sequencing live on the non-real-time owning loop.
/// Driver supplies close(), reopen(), clearLines(), and lowLines().
class I2cRecovery {
public:
    uint32_t round() const { return m_round; }
    bool blocked() const { return m_action != Action::None; }

    void aborted(int64_t now_us, uint32_t period_us)
    {
        if (!blocked() && m_deadline_us == 0) {
            ++m_round;
            m_invalid = false;
            m_deadline_us = now_us + std::max<int64_t>(250'000, 3LL * period_us);
        }
    }

    void observed(uint32_t round, bool valid)
    {
        if (m_deadline_us != 0 && round == m_round) {
            if (valid) {
                m_deadline_us = 0; // one working target cancels the window
            } else {
                m_invalid = true;
            }
        }
    }

    /// Evaluate after all node ticks have polled their completed exchanges.
    void finishTick(int64_t now_us)
    {
        if (m_deadline_us != 0 && now_us >= m_deadline_us) {
            m_deadline_us = 0;
            if (m_invalid) {
                requestReopen();
            }
        }
    }

    void requestClear(uint8_t low)
    {
        m_action = Action::Clear;
        m_stuck_lines = low;
        m_deadline_us = 0;
    }

    void requestReopen()
    {
        if (m_action != Action::Clear) {
            m_action = Action::Reopen;
        }
        m_deadline_us = 0;
    }

    template <typename Driver>
    I2cRecoveryAttempt service(int64_t now_us, uint32_t period_us, Driver &driver)
    {
        I2cRecoveryAttempt result{};
        if (m_action == Action::Clear) {
            if (now_us < m_clear_at_us) {
                return result;
            }
            m_clear_at_us = now_us + kClearRetryUs;
            result.driver_error = driver.close();
            if (result.driver_error != 0) {
                return result;
            }
            result.before = m_stuck_lines;
            result.clear = driver.clearLines();
            result.clocked = true;
            if (result.clear.error != 0 || result.clear.low != 0) {
                m_stuck_lines = result.clear.low;
                return result;
            }
            m_action = Action::Reopen;
            m_check_released = true;
        }

        if (m_action != Action::Reopen || now_us < m_reopen_at_us) {
            return result;
        }
        if (m_check_released) {
            const uint8_t low = driver.lowLines();
            if (low != 0) {
                requestClear(low);
                return result;
            }
        }
        m_reopen_at_us = now_us + kReopenRetryUs;
        result.driver_error = driver.close(); // also cleans a partial re-open
        if (result.driver_error == 0) {
            result.driver_error = driver.reopen();
        }
        if (result.driver_error == 0) {
            result.reopened = true;
            m_check_released = false;
            const uint8_t low = driver.lowLines();
            if (low != 0) {
                requestClear(low);
            } else {
                m_action = Action::None;
                aborted(now_us, period_us);
            }
        }
        return result;
    }

private:
    enum class Action : uint8_t { None, Clear, Reopen };
    static constexpr int64_t kClearRetryUs = 20'000;
    static constexpr int64_t kReopenRetryUs = 1'000'000;
    Action m_action = Action::None;
    uint8_t m_stuck_lines = 0;
    bool m_invalid = false;
    bool m_check_released = false;
    uint32_t m_round = 0;
    int64_t m_deadline_us = 0;
    int64_t m_clear_at_us = 0;
    int64_t m_reopen_at_us = 0;
};

} // namespace mod_bus

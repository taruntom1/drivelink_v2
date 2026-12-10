#pragma once

#include <algorithm>
#include <optional>

#include "drivelink/aux_common/time.hpp"

namespace aux_s3 {

/// Keep the one-shot timer aligned to the earliest channel deadline.
/// program(0) stops the timer. A failed operation leaves it untrusted, so
/// the independent poll wake retries even if there is no next deadline.
class ControlTimer {
public:
    using TimeUs = drivelink::aux_common::TimeUs;

    template<class Program>
    bool update(std::optional<TimeUs> deadline, TimeUs now, Program program)
    {
        if (m_programmed && deadline == m_deadline) {
            return true;
        }
        const uint32_t delay = deadline ? std::max<uint32_t>(1U, drivelink::aux_common::sinceUs(*deadline, now)) : 0U;
        m_programmed = program(delay);
        m_deadline = deadline;
        return m_programmed;
    }

private:
    std::optional<TimeUs> m_deadline;
    bool m_programmed = true; // starts stopped
};

} // namespace aux_s3

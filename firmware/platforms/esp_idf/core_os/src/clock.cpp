#include "core_os/clock.hpp"

#include "esp_timer.h"

namespace core_os {

int64_t nowUs()
{
    return esp_timer_get_time();
}

} // namespace core_os

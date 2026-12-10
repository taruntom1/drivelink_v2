#pragma once

#include "diag.hpp"
#include "esp_log.h"
#include "sdkconfig.h"

namespace diag {

namespace detail {

/// Type-checks a log format string and its arguments; never called.
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
inline void checkLogFormat(const char *fmt, ...)
{
    (void)fmt;
}

} // namespace detail

} // namespace diag

#if CONFIG_DIAG_CONSOLE_LOG
#define DIAG_DETAIL_LOG_ERROR(fmt, ...) ESP_LOGE(TAG, fmt, ##__VA_ARGS__)
#define DIAG_DETAIL_LOG_WARN(fmt, ...) ESP_LOGW(TAG, fmt, ##__VA_ARGS__)
#else
// `if (false)`: the format is still checked and the arguments still count as
// used (no unused-variable warnings), but nothing is evaluated or emitted.
#define DIAG_DETAIL_LOG_OFF(fmt, ...)                                                                \
    do {                                                                                             \
        if (false) {                                                                                 \
            (void)TAG;                                                                               \
            ::diag::detail::checkLogFormat(fmt, ##__VA_ARGS__);                                      \
        }                                                                                            \
    } while (0)
#define DIAG_DETAIL_LOG_ERROR(fmt, ...) DIAG_DETAIL_LOG_OFF(fmt, ##__VA_ARGS__)
#define DIAG_DETAIL_LOG_WARN(fmt, ...) DIAG_DETAIL_LOG_OFF(fmt, ##__VA_ARGS__)
#endif

/// Report an error-severity record code: console line + queued record.
#define DIAG_ERROR(code, err, arg0, arg1, fmt, ...)                                                  \
    do {                                                                                             \
        static_assert((code).kind == ::diag::CodeKind::Record &&                                    \
                          (code).severity == ::diag::Severity::Error,                               \
                      "DIAG_ERROR needs an error-severity record code");                             \
        DIAG_DETAIL_LOG_ERROR(fmt, ##__VA_ARGS__);                                                   \
        ::diag::report((code), (err), static_cast<uint32_t>(arg0), static_cast<uint32_t>(arg1));    \
    } while (0)

/// Report a warning-severity record code: console line + queued record.
#define DIAG_WARN(code, err, arg0, arg1, fmt, ...)                                                   \
    do {                                                                                             \
        static_assert((code).kind == ::diag::CodeKind::Record &&                                    \
                          (code).severity == ::diag::Severity::Warning,                             \
                      "DIAG_WARN needs a warning-severity record code");                             \
        DIAG_DETAIL_LOG_WARN(fmt, ##__VA_ARGS__);                                                    \
        ::diag::report((code), (err), static_cast<uint32_t>(arg0), static_cast<uint32_t>(arg1));    \
    } while (0)

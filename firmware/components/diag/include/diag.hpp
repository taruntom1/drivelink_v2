#pragma once

/// diag: report errors and warnings to the host as codes over the control
/// link.
///
/// Codes are defined in diag_codes.yaml and generated into diag_codes.hpp
/// (`diag::codes::<source>::k<Name>`). Use them only through the macros:
///
///   DIAG_ERROR(code, err, arg0, arg1)             task context only
///   DIAG_WARN (code, err, arg0, arg1)             task context only
///   DIAG_COUNT(code) / DIAG_COUNT_N(code, n)      any context, real-time safe
///   DIAG_RAISE(code)                              latched, real-time safe
///   DIAG_CLEAR(code)                              latched: real-time safe; records: task only
///
/// The macros check the code's kind and severity at compile time, so the
/// code must be a constant.
///
/// Sending happens on the diag::Reporter task (diag_reporter.hpp). Until it
/// runs, records wait in the record queue.

#include <cstdint>

#include "diag_codes.hpp"

namespace diag {

/// Set up the record queue (static storage, cannot fail). Call it first in
/// app_main, before anything can report. Idempotent and thread-safe.
/// A record reported before init() is counted as RecordDropped.
void init();

/// Latch a record and queue it for the host. Use DIAG_ERROR / DIAG_WARN.
/// Task context only: it reads the wall clock and posts to a queue (no
/// waiting). Not for ISRs, critical sections, or while holding m_mutex.
void report(Code code, int32_t err, uint32_t arg0, uint32_t arg1, uint8_t instance = 255);

/// Add `n` to a counter code. Use DIAG_COUNT / DIAG_COUNT_N.
/// Real-time safe: two relaxed atomic operations, from any context.
void count(Code code, uint32_t n, uint8_t instance = 255);
void raise(Code code, uint8_t instance = 255);
bool blocksArm();
bool disarmsActive();
using DisarmFn = void (*)(void *, Code);
void setDisarmHandler(void *ctx, DisarmFn fn);

/// Clear a code's active bit and, if it was set, queue a Cleared event.
/// Use DIAG_CLEAR. Latched codes use atomic dirty bits; record codes are task-only.
void clear(Code code, uint8_t instance = 255);
uint8_t activeErrorCount();

/// The live timing settings (`diag.*` system params). The core sets them
/// through core_os; the reporter reads them. Any task: word-sized atomics.
/// Until the core boots they are the params' defaults.
void setCounterPeriodMs(uint32_t ms);
void setPollMs(uint32_t ms);
uint32_t counterPeriodMs();
uint32_t pollMs();

} // namespace diag

#define DIAG_ERROR(code, err, arg0, arg1)                                                            \
    do {                                                                                             \
        static_assert((code).kind == ::diag::CodeKind::Record &&                                    \
                          (code).severity == ::diag::Severity::Error,                               \
                      "DIAG_ERROR needs an error-severity record code");                             \
        ::diag::report((code), (err), static_cast<uint32_t>(arg0), static_cast<uint32_t>(arg1));    \
    } while (0)

#define DIAG_WARN(code, err, arg0, arg1)                                                             \
    do {                                                                                             \
        static_assert((code).kind == ::diag::CodeKind::Record &&                                    \
                          (code).severity == ::diag::Severity::Warning,                             \
                      "DIAG_WARN needs a warning-severity record code");                             \
        ::diag::report((code), (err), static_cast<uint32_t>(arg0), static_cast<uint32_t>(arg1));    \
    } while (0)

#define DIAG_RAISE(code) do { static_assert((code).kind == ::diag::CodeKind::Latched); ::diag::raise(code); } while (false)
#define DIAG_RAISE_INSTANCE(code, instance) do { static_assert((code).kind == ::diag::CodeKind::Latched); ::diag::raise(code, instance); } while (false)

/// Count one occurrence of a counter code. Real-time safe; no log.
#define DIAG_COUNT(code) DIAG_COUNT_N(code, 1U)

/// Count `n` occurrences of a counter code. Real-time safe; no log.
#define DIAG_COUNT_N(code, n)                                                                        \
    do {                                                                                             \
        static_assert((code).kind == ::diag::CodeKind::Counter, "DIAG_COUNT needs a counter code"); \
        ::diag::count((code), static_cast<uint32_t>(n));                                             \
    } while (0)

/// The condition behind a `clears: true` code is gone.
#define DIAG_CLEAR(code)                                                                             \
    do {                                                                                             \
        static_assert((code).kind != ::diag::CodeKind::Counter && (code).clears,                     \
                      "DIAG_CLEAR needs a record code with clears: true");                           \
        ::diag::clear((code));                                                                       \
    } while (0)

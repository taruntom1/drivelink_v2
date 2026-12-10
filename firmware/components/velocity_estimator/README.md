# Velocity estimator

[`velocity_estimator.hpp`](include/velocity_estimator.hpp) turns successive quadrature encoder counts into an output-shaft velocity in rad/s: the count delta over dt, through the gear ratio, then a first-order low-pass filter. It also has the count-to-angle conversions. `feedback.quadrature` ([mod_motor](../mod_motor/README.md)) and the mock feedback use it, and the aux controller's closed-loop channels build the same source, so both sides estimate alike.

It is pure C++20 (no IDF, RTOS, logging or allocation) and depends on nothing else in the firmware, so the aux targets can build it alone. Namespace `velocity_estimator`.

## Interface

- `update(count, dt_s, counts_per_rev, gear_ratio, cutoff_hz)` feeds one sample taken `dt_s` after the previous one and returns the estimate. The first sample after construction or `reset()` only primes (estimate 0). A non-positive or non-finite dt changes nothing, whatever `skip()` added. The delta is taken in unsigned arithmetic, so an int32 wrap between samples gives the right delta. A cutoff of 0 or less turns the filter off.
- `skip(dt_s)`: a tick that brought no new sample. The estimate stays, and `dt_s` joins the interval of the next `update()`. It is for callers that pass a nominal dt (the period times the elapsed ticks); a caller whose samples carry their own times passes the measured interval to `update()` and never skips. Before the first sample it does nothing.
- `rebase(count)` takes `count` as the previous sample and keeps the estimate. A caller with measured sample times uses it for a sample that is not after the previous one (a reset or reordered time base): the next `update()` measures from that sample, so no interval pairs one sample's time with another's count.
- `reset()` forgets the previous count, so a count jump (an invert change, an arm transition) is never read as a speed.

The caller owns dt. DriveLink's local encoder passes the nominal period times the elapsed ticks, as before this library existed: with nothing skipped the results are bit for bit the same. The aux backend (Phase 5) passes the time between the aux's samples.

## Rules

- One task owns an estimator (the loop that ticks its feedback); it is not thread-safe.
- Keep it free of firmware dependencies: the aux controller builds it from this directory.

Native tests: [`test_velocity_estimator.cpp`](../../test/native/tests/test_velocity_estimator.cpp).

#pragma once

#include <cstdint>

/// The quadrature velocity estimator, shared by `feedback.quadrature`
/// (mod_motor) and, later, the aux controller's closed-loop channels. Pure
/// C++20: no hardware, RTOS, logging or allocation.
namespace velocity_estimator {

/// Output-shaft angle in radians for an encoder count.
/// counts_per_rev and gear_ratio must be > 0.
float countsToRadians(int32_t counts, float counts_per_rev, float gear_ratio);

/// Output-shaft angular velocity in rad/s for an encoder rate in counts/s.
/// counts_per_rev and gear_ratio must be > 0.
float countsPerSecToRadPerSec(float counts_per_sec, float counts_per_rev, float gear_ratio);

/// Smoothing factor of a first-order low-pass filter with cutoff `cutoff_hz`,
/// sampled `dt_s` seconds after the previous sample. A cutoff <= 0 returns 1,
/// which means "no filtering".
float lowPassAlpha(float cutoff_hz, float dt_s);

/// Velocity estimate from successive encoder counts: the count delta over
/// dt, converted to rad/s at the output shaft, then low-pass filtered.
///
/// The caller gives dt: the nominal period on DriveLink, or the measured time
/// between samples where the samples carry their own time. Not thread-safe:
/// one task (the control loop) owns it.
class VelocityEstimator {
public:
    /// Feed one encoder count, sampled dt_s seconds after the previous update
    /// (plus whatever skip() added since).
    ///
    /// - The first sample after construction or reset() only records the
    ///   count, and the estimate is 0.
    /// - A dt that is not > 0 (or not finite) changes nothing and returns
    ///   the previous estimate, whatever skip() added.
    /// - The count delta is taken in unsigned arithmetic, so an int32 wrap
    ///   between samples still gives the right delta.
    /// - cutoff_hz <= 0 disables the filter.
    ///
    /// @return The new estimate in rad/s.
    float update(int32_t count, float dt_s, float counts_per_rev, float gear_ratio, float cutoff_hz);

    /// A tick without a new sample: keep the estimate, and add dt_s to the
    /// interval of the next update(). For callers that pass a nominal dt; a
    /// caller with measured sample times passes the whole interval to
    /// update() instead. Ignored before the first sample and for a dt_s that
    /// is not > 0 or not finite.
    void skip(float dt_s);

    /// Take `count` as the previous sample and keep the estimate: the next
    /// update() measures from here. For a sample whose interval can't be
    /// trusted (a measured sample time that is not after the previous one),
    /// so a broken time base neither sets a speed nor pairs one sample's
    /// time with another's count. Primes if nothing was recorded yet.
    void rebase(int32_t count);

    /// Forget the previous count, so the next update() re-primes. Use it when
    /// the encoder count jumps (for example after the count is cleared).
    void reset();

    /// @return The current estimate in rad/s (0 until the second sample).
    float estimate() const { return m_estimate; }

    /// @return true once a first count has been recorded.
    bool isPrimed() const { return m_primed; }

private:
    bool m_primed = false;
    int32_t m_prev_count = 0;
    float m_estimate = 0.0f;
    float m_skipped_s = 0.0f; ///< dt of the skipped ticks since the last update
};

} // namespace velocity_estimator

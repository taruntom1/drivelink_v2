# rotary_encoder_hal

A move-only quadrature encoder counter on the ESP32-S3 PCNT. It only counts; `feedback.quadrature` ([mod_motor](../../../components/mod_motor/README.md)) turns counts into position and velocity with the [velocity estimator](../../../components/velocity_estimator/README.md), sampled at the loop rate.

## API ([`encoder.hpp`](include/encoder.hpp))

| Call | Contract |
|---|---|
| `Encoder(unit, pin_a, pin_b, glitch_ns[, {.pullup}])` | Takes PCNT unit `unit` (0..3; both channels, 4x decoding) and applies the glitch filter: pulses shorter than `glitch_ns` are ignored, 0 turns it off. The filter counts APB clock cycles (12.5 ns at 80 MHz), rounded down but at least one; more than 1023 cycles fails with `ESP_ERR_INVALID_ARG`. `pullup` (default true) keeps the driver's internal pull-ups on A and B; false disables them for push-pull encoders or external pull-ups. Setup only: the pool is mutex-guarded. |
| `isValid()`, `initError()` | `initError()` returns `ESP_OK` when valid, `ESP_ERR_INVALID_ARG` for bad pins or a unit out of range, `ESP_ERR_INVALID_STATE` when the unit is taken or for a moved-from object, or the driver error. |
| `readCount(count)` | The signed PCNT accumulator, extended past the 16-bit hardware counter by overflow watch points; it is reported as int32, so difference counts in unsigned arithmetic to keep a wrap well-defined. An ISR-safe driver call under the unit's spinlock with no allocation or log. Returns `ESP_ERR_INVALID_STATE` when not valid, or the driver error. IDF 5.5 compensates an overflow interrupt still pending at a read. |
| Destructor | Returns the unit to the pool. |

## Resources

The ESP32-S3 has four PCNT units, so at most four encoders run at once. The caller names the unit (D-87): units 0..3 are owned slots, and the pool never picks one. IDF picks the hardware unit, so its index may differ from the slot; with as many slots as units it always has one free. A FreeRTOS mutex guards the pool, and limits are enforced in the allocation path.

## Kconfig

"Rotary Encoder HAL Configuration" in [Kconfig](Kconfig) sets the PCNT high and low limits (default the full 16-bit range, so overflow interrupts are rare). The glitch filter is a setting of each encoder: `glitch_ns` of [`feedback.quadrature`](../../../../docs/protocol/types/feedback.quadrature.md).

## Rules

- It returns `esp_err_t` or `bool` and never reports through `diag`; the calling module reports.
- It has not run on a real encoder yet; see [Deferred hardware checks](../../../../plans/hardware-checklist.md).

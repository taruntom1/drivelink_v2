#include "doctest.h"

#include "drivelink/hwcaps/gen/type_needs.hpp"
#include "drivelink/protocol/gen/types.hpp"

using namespace drivelink::hwcaps;
namespace defs = drivelink::protocol::defs;

namespace {

const PinNeed *findPin(const TypeNeeds &t, uint16_t param_id)
{
    for (const PinNeed &p : t.pins) {
        if (p.param_id == param_id) {
            return &p;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("hwcaps type needs: generated from protocol/defs")
{
    const TypeNeeds *pwm = findTypeNeeds(defs::actuator_pwm_dir::kTypeId);
    REQUIRE(pwm != nullptr);
    REQUIRE(findPin(*pwm, defs::actuator_pwm_dir::kPwmPin) != nullptr);
    CHECK(findPin(*pwm, defs::actuator_pwm_dir::kPwmPin)->fn == PinFunction::MotorPwm);
    CHECK(findPin(*pwm, defs::actuator_pwm_dir::kDirPin)->fn == PinFunction::GpioOut);
    CHECK(pwm->frequency_param_id == defs::actuator_pwm_dir::kPwmFreqHz);

    const TypeNeeds *servo = findTypeNeeds(defs::actuator_servo_pwm::kTypeId);
    REQUIRE(servo != nullptr);
    CHECK(findPin(*servo, defs::actuator_servo_pwm::kPwmPin)->fn == PinFunction::ServoPwm);
    CHECK(servo->frequency_param_id == defs::actuator_servo_pwm::kPwmFreqHz);

    const TypeNeeds *quad = findTypeNeeds(defs::feedback_quadrature::kTypeId);
    REQUIRE(quad != nullptr);
    const PinNeed *a = findPin(*quad, defs::feedback_quadrature::kPinA);
    const PinNeed *b = findPin(*quad, defs::feedback_quadrature::kPinB);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a->fn == PinFunction::EncoderA);
    CHECK(b->fn == PinFunction::EncoderB);
    CHECK(a->group != kNoGroup);
    CHECK(a->group == b->group);
    CHECK(quad->frequency_param_id == kNoParam);

    const TypeNeeds *imu = findTypeNeeds(defs::imu_bno055::kTypeId);
    REQUIRE(imu != nullptr);
    CHECK(findPin(*imu, defs::imu_bno055::kSdaPin)->fn == PinFunction::I2cSda);
    CHECK(findPin(*imu, defs::imu_bno055::kSclPin)->fn == PinFunction::I2cScl);

    const TypeNeeds *aux = findTypeNeeds(defs::link_aux::kTypeId);
    REQUIRE(aux != nullptr);
    CHECK(findPin(*aux, defs::link_aux::kNrst)->fn == PinFunction::GpioOpenDrain);

    const TypeNeeds *spi = findTypeNeeds(defs::bus_spi::kTypeId);
    REQUIRE(spi != nullptr);
    CHECK(spi->pins.size() == 8U);
    CHECK(findPin(*spi, defs::bus_spi::kCs0)->fn == PinFunction::GpioOut);

    // Every type whose descriptor has a gpio param has its needs, and only those.
    for (const defs::TypeDesc *t : defs::kTypeTable) {
        bool has_gpio = false;
        for (const defs::ItemDesc &item : t->items) {
            if ((item.flags & defs::flagBits(defs::ItemFlag::Gpio)) != 0U) {
                has_gpio = true;
                CAPTURE(t->type_id);
                CAPTURE(item.id);
                const TypeNeeds *needs = findTypeNeeds(t->type_id);
                REQUIRE(needs != nullptr);
                CHECK(findPin(*needs, item.id) != nullptr);
            }
        }
        CHECK(has_gpio == (findTypeNeeds(t->type_id) != nullptr));
    }
}

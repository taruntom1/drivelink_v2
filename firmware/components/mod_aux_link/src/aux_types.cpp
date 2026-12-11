// The aux raw-I/O types: the shared motor and servo logic with traits that
// bind the aux pin params and the node ref, add the channel to the node and
// open an aux backend (types.hpp, backends.hpp).

#include <memory>

#include "core/instance.hpp"
#include "drivelink/protocol/defs.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_actuator_aux_pwm_dir.hpp"
#include "drivelink/protocol/gen/type_actuator_aux_servo_pwm.hpp"
#include "drivelink/protocol/gen/type_feedback_aux_quadrature.hpp"
#include "mod_aux_link/backends.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_aux_link/types.hpp"
#include "mod_motor/shared_logic.hpp"
#include "mod_servo/shared_logic.hpp"

namespace mod_aux_link {
namespace {

namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes;
namespace pwm = defs::actuator_aux_pwm_dir;
namespace quad = defs::feedback_aux_quadrature;
namespace srv = defs::actuator_aux_servo_pwm;

// InitFailed arg0 stages, shared by the three types (diag_codes.yaml).
constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStageNode = 2;
constexpr uint32_t kStageChannel = 3;

/// The node through the `node` ref, or nullptr (stage 2 reported).
Node *nodeOf(core::InstanceContext &ctx, uint16_t node_item)
{
    core::Instance *ref = ctx.ref(node_item);
    auto *node = ref != nullptr ? static_cast<Node *>(ref->queryInterface(kNodeInterface)) : nullptr;
    if (node == nullptr) {
        ctx.fail(kStageNode, -1);
    }
    return node;
}

/// Add the channel; its index, or -1 (stage 3 reported).
int addChannel(core::InstanceContext &ctx, AuxLinkEngine &engine, const link::ChannelConfig &config)
{
    const auto owner = static_cast<uint16_t>((static_cast<uint32_t>(ctx.typeId()) << 8U) | ctx.instanceId());
    const int channel = engine.addChannel(config, owner);
    if (channel < 0) {
        ctx.fail(kStageChannel, -1);
    }
    return channel;
}

// ---- actuator.aux_pwm_dir ---------------------------------------------------

std::unique_ptr<mod_motor::hw::PwmDirOutput> openMotor(core::InstanceContext &ctx, mod_motor::PwmDirHw &hw)
{
    const bool bound = ctx.bindParam(pwm::kPwmPin, &hw.pwm_pin) && ctx.bindParam(pwm::kDirPin, &hw.dir_pin) &&
                       ctx.bindParam(pwm::kPwmFreqHz, &hw.pwm_freq_hz) && ctx.bindParam(pwm::kNode, &hw.node) &&
                       ctx.bindParam(pwm::kUnit, &hw.unit);
    if (!bound) {
        return nullptr;
    }
    if (hw.pwm_pin == defs::kNoGpio || hw.dir_pin == defs::kNoGpio) {
        ctx.fail(kStagePins, -1);
        return nullptr;
    }
    Node *node = nodeOf(ctx, pwm::kNode);
    if (node == nullptr) {
        return nullptr;
    }
    link::ChannelConfig config;
    config.cls = link::ChannelClass::Motor;
    config.motor = {hw.pwm_pin, hw.dir_pin, hw.pwm_freq_hz, hw.unit};
    const int channel = addChannel(ctx, node->engine(), config);
    if (channel < 0) {
        return nullptr;
    }
    return std::make_unique<AuxPwmDirOutput>(node->engine(), node->lifetime(), static_cast<size_t>(channel),
                                             codes::actuator_aux_pwm_dir::kConfigRejected, ctx.instanceId());
}

const mod_motor::PwmDirTraits kMotorTraits{
    .invert = pwm::kInvert,
    .duty_limit = pwm::kDutyLimit,
    .applied_duty = pwm::kAppliedDuty,
    .forced = pwm::kForced,
    .driver_fault = codes::actuator_aux_pwm_dir::kDriverFault,
    .open = openMotor,
};

core::Instance *makeMotor(const core::InstanceConfig &) { return mod_motor::createPwmDir(kMotorTraits); }

// ---- feedback.aux_quadrature ------------------------------------------------

std::unique_ptr<mod_motor::hw::QuadratureCounter> openEncoder(core::InstanceContext &ctx, mod_motor::QuadratureHw &hw)
{
    const bool bound = ctx.bindParam(quad::kPinA, &hw.pin_a) && ctx.bindParam(quad::kPinB, &hw.pin_b) &&
                       ctx.bindParam(quad::kPullup, &hw.pullup) && ctx.bindParam(quad::kGlitchNs, &hw.glitch_ns) &&
                       ctx.bindParam(quad::kNode, &hw.node) && ctx.bindParam(quad::kUnit, &hw.unit);
    if (!bound) {
        return nullptr;
    }
    if (hw.pin_a == defs::kNoGpio || hw.pin_b == defs::kNoGpio) {
        ctx.fail(kStagePins, -1);
        return nullptr;
    }
    Node *node = nodeOf(ctx, quad::kNode);
    if (node == nullptr) {
        return nullptr;
    }
    link::ChannelConfig config;
    config.cls = link::ChannelClass::Encoder;
    config.encoder = {hw.pin_a, hw.pin_b, hw.pullup, hw.glitch_ns, hw.unit};
    const int channel = addChannel(ctx, node->engine(), config);
    if (channel < 0) {
        return nullptr;
    }
    return std::make_unique<AuxQuadratureCounter>(node->engine(), node->lifetime(), static_cast<size_t>(channel),
                                                  codes::feedback_aux_quadrature::kConfigRejected, ctx.instanceId());
}

const mod_motor::QuadratureTraits kEncoderTraits{
    .counts_per_rev = quad::kCountsPerRev,
    .gear_ratio = quad::kGearRatio,
    .velocity_cutoff = quad::kVelocityCutoff,
    .invert = quad::kInvert,
    .count = quad::kCount,
    .velocity = quad::kVelocity,
    .position = quad::kPosition,
    .read_failed = codes::feedback_aux_quadrature::kReadFailed,
    .open = openEncoder,
};

core::Instance *makeEncoder(const core::InstanceConfig &) { return mod_motor::createQuadrature(kEncoderTraits); }

// ---- actuator.aux_servo_pwm -------------------------------------------------

std::unique_ptr<mod_servo::hw::ServoOutput> openServo(core::InstanceContext &ctx, mod_servo::ServoHw &hw,
                                                      uint16_t pwm_freq_hz)
{
    const bool bound = ctx.bindParam(srv::kPwmPin, &hw.pwm_pin) && ctx.bindParam(srv::kNode, &hw.node) &&
                       ctx.bindParam(srv::kUnit, &hw.unit) && ctx.bindParam(srv::kLedcTimer, &hw.ledc_timer);
    if (!bound) {
        return nullptr;
    }
    if (hw.pwm_pin == defs::kNoGpio) {
        ctx.fail(kStagePins, -1);
        return nullptr;
    }
    Node *node = nodeOf(ctx, srv::kNode);
    if (node == nullptr) {
        return nullptr;
    }
    link::ChannelConfig config;
    config.cls = link::ChannelClass::Servo;
    config.servo = {hw.pwm_pin, pwm_freq_hz, hw.unit, hw.ledc_timer};
    const int channel = addChannel(ctx, node->engine(), config);
    if (channel < 0) {
        return nullptr;
    }
    return std::make_unique<AuxServoOutput>(node->engine(), node->lifetime(), static_cast<size_t>(channel), pwm_freq_hz,
                                            codes::actuator_aux_servo_pwm::kConfigRejected, ctx.instanceId());
}

const mod_servo::ServoTraits kServoTraits{
    .pwm_freq_hz = srv::kPwmFreqHz,
    .min_pulse_us = srv::kMinPulseUs,
    .max_pulse_us = srv::kMaxPulseUs,
    .min_angle = srv::kMinAngle,
    .max_angle = srv::kMaxAngle,
    .limit_min = srv::kLimitMin,
    .limit_max = srv::kLimitMax,
    .invert = srv::kInvert,
    .disarm_mode = srv::kDisarmMode,
    .park_position = srv::kParkPosition,
    .trim = srv::kTrim,
    .max_speed = srv::kMaxSpeed,
    .target_position = srv::kTargetPosition,
    .applied_position = srv::kAppliedPosition,
    .applied_pulse_us = srv::kAppliedPulseUs,
    .output_active = srv::kOutputActive,
    .waiting_for_command = srv::kWaitingForCommand,
    .position_sp = srv::kPositionSp,
    .release = srv::kRelease,
    .park = srv::kPark,
    .driver_fault = codes::actuator_aux_servo_pwm::kDriverFault,
    .config_invalid = codes::actuator_aux_servo_pwm::kConfigInvalid,
    .open = openServo,
};

core::Instance *makeServo(const core::InstanceConfig &) { return mod_servo::createServoPwm(kServoTraits); }

} // namespace

const core::ModuleType kAuxPwmDirType{pwm::kDesc, makeMotor};
const core::ModuleType kAuxQuadratureType{quad::kDesc, makeEncoder};
const core::ModuleType kAuxServoPwmType{srv::kDesc, makeServo};
const std::array<const core::ModuleType *, 3> kAuxTypes{&kAuxPwmDirType, &kAuxQuadratureType, &kAuxServoPwmType};

} // namespace mod_aux_link

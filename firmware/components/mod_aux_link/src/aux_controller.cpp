#include <algorithm>
#include <array>
#include <atomic>

#include "core/instance.hpp"
#include "core_os/clock.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/type_controller_aux_cascade_pid.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_aux_link/types.hpp"

namespace mod_aux_link {
namespace {
namespace d = drivelink::protocol::defs::controller_aux_cascade_pid;
namespace defs = drivelink::protocol::defs;
namespace codes = defs::diag::codes::controller_aux_cascade_pid;

constexpr uint32_t kStagePins = 1;
constexpr uint32_t kStageNode = 2;
constexpr uint32_t kStageChannel = 3;

class AuxController final : public core::Instance {
public:
    ~AuxController() override
    {
        updateDiagnostic(m_faulted, false, codes::kDriverFault);
        updateDiagnostic(m_rejected, false, codes::kConfigRejected);
    }

    bool start(core::InstanceContext &ctx) override
    {
        m_instance = ctx.instanceId();
        m_config.cls = link::ChannelClass::ClosedLoop;
        m_state.waiting_for_command = true;
        if (!bind(ctx)) {
            return false;
        }
        m_observed_mode = m_mode;
        if (m_config.motor.pwm_pin == defs::kNoGpio || m_config.motor.dir_pin == defs::kNoGpio ||
            m_config.encoder.pin_a == defs::kNoGpio || m_config.encoder.pin_b == defs::kNoGpio) {
            ctx.fail(kStagePins, -1);
            return false;
        }
        auto *ref = ctx.ref(d::kNode);
        auto *node = ref ? static_cast<Node *>(ref->queryInterface(kNodeInterface)) : nullptr;
        if (!node) {
            ctx.fail(kStageNode, -1);
            return false;
        }
        const auto owner = static_cast<uint16_t>((static_cast<uint32_t>(ctx.typeId()) << 8U) | m_instance);
        const int index = node->engine().addChannel(m_config, owner);
        if (index < 0) {
            ctx.fail(kStageChannel, -1);
            return false;
        }
        m_channel = static_cast<size_t>(index);
        m_engine = &node->engine();
        queueSettings();
        m_engine->setClosedLoopCommand(m_channel, {m_mode, 0.0F, 0});
        return true;
    }

    void tick(const core::TickContext &t) override
    {
        queueSettings();
        const auto index = static_cast<size_t>(m_mode);
        const int64_t receipt = m_receipts[index];
        if (receipt > m_boundary_us && receipt != m_last_receipt) {
            m_last_receipt = receipt;
            ++m_counter;
            m_setpoint = m_inputs[index];
        }
        m_engine->setClosedLoopCommand(m_channel, {m_mode, m_setpoint, m_counter});

        const auto &reading = m_engine->reading(m_channel);
        const bool cyclic = m_engine->state() == LinkState::Cyclic;
        if (cyclic && reading.fresh) {
            m_have_state = true;
            m_state = reading.closed_loop;
            m_sample_us = reading.sample_us;
        } else if (!cyclic) {
            m_have_state = false;
            m_state.waiting_for_command = true;
        }
        m_age_us = m_have_state ? static_cast<uint32_t>(std::clamp<int64_t>(t.now_us - m_sample_us, 0, UINT32_MAX))
                                : UINT32_MAX;
        m_pending = !paramsReady();
        const bool config_rejected = m_engine->channelResult(m_channel) != link::ConfigResult::Ok;
        updateDiagnostic(m_rejected, config_rejected, codes::kConfigRejected);
        updateDiagnostic(m_faulted, reading.fault, codes::kDriverFault);
    }

    void onArmTransition(bool armed) override
    {
        m_boundary_us = 0;
        m_last_receipt = 0;
        m_setpoint = 0;
        if (!armed) {
            emergencyStop();
            return;
        }
        const uint32_t stop_epoch = m_stop_epoch.load();
        m_engine->setForced(m_channel, false);
        if (m_stop_epoch.load() != stop_epoch) {
            emergencyStop();
        }
    }

    void emergencyStop() override
    {
        m_stop_epoch.fetch_add(1);
        m_engine->setForced(m_channel, true);
    }

    core::Status runAction(uint16_t id, const core::ActionArgs &, core::ActionOut &out) override
    {
        if (id == d::kParamsReady) {
            out.values[0] = paramsReady() ? 1U : 0U;
            return {};
        }
        if (id == d::kResetIntegrators) {
            return m_engine->requestResetIntegrators(m_channel) ? core::Status{}
                : core::Status::fail(core::Result::Busy, core::Detail::WrongState);
        }
        return core::Status::fail(core::Result::InvalidArgument, core::Detail::UnknownRef);
    }

private:
    bool bind(core::InstanceContext &ctx)
    {
        return ctx.bindParam(d::kNode, &m_ref) &&
            ctx.bindParam(d::kPwmPin, &m_config.motor.pwm_pin) &&
            ctx.bindParam(d::kDirPin, &m_config.motor.dir_pin) &&
            ctx.bindParam(d::kMotorUnit, &m_config.motor.unit) &&
            ctx.bindParam(d::kPwmFreqHz, &m_config.motor.pwm_freq_hz) &&
            ctx.bindParam(d::kPinA, &m_config.encoder.pin_a) &&
            ctx.bindParam(d::kPinB, &m_config.encoder.pin_b) &&
            ctx.bindParam(d::kPullup, &m_config.encoder.pullup) &&
            ctx.bindParam(d::kEncoderUnit, &m_config.encoder.unit) &&
            ctx.bindParam(d::kGlitchNs, &m_config.encoder.glitch_ns) &&
            ctx.bindParam(d::kControlHz, &m_config.control_hz) &&
            ctx.bindParam(d::kTelemetry, &m_config.telemetry) &&
            ctx.bindParam(d::kMode, &m_mode, &modeChanged) &&
            ctx.bindParam(d::kDutyLimit, &m_params.duty_limit) &&
            ctx.bindParam(d::kVelocityLimit, &m_params.velocity_limit) &&
            ctx.bindParam(d::kMotorInvert, &m_params.motor_invert) &&
            ctx.bindParam(d::kMotorDutyCap, &m_params.motor_duty_cap) &&
            ctx.bindParam(d::kCountsPerRev, &m_params.counts_per_rev) &&
            ctx.bindParam(d::kGearRatio, &m_params.gear_ratio) &&
            ctx.bindParam(d::kVelocityCutoff, &m_params.velocity_cutoff) &&
            ctx.bindParam(d::kEncoderInvert, &m_params.encoder_invert) &&
            bindPid(ctx, m_params.vel, m_state.vel, d::kVelKp, d::kVelError) &&
            bindPid(ctx, m_params.pos, m_state.pos, d::kPosKp, d::kPosError) &&
            ctx.bindInput(d::kDutySp, &m_inputs[0], &m_receipts[0]) &&
            ctx.bindInput(d::kVelocitySp, &m_inputs[1], &m_receipts[1]) &&
            ctx.bindInput(d::kPositionSp, &m_inputs[2], &m_receipts[2]) &&
            ctx.bindSignal(d::kPosition, &m_state.position) &&
            ctx.bindSignal(d::kVelocity, &m_state.velocity) &&
            ctx.bindSignal(d::kDuty, &m_state.duty) &&
            ctx.bindSignal(d::kVelocityTarget, &m_state.velocity_target) &&
            ctx.bindSignal(d::kWaitingForCommand, &m_state.waiting_for_command) &&
            ctx.bindSignal(d::kParamsPending, &m_pending) &&
            ctx.bindSignal(d::kStateAgeUs, &m_age_us);
    }

    static bool bindPid(core::InstanceContext &ctx, link::ClosedLoopGains &g, link::PidTelemetry &p,
                        uint16_t param, uint16_t signal)
    {
        return ctx.bindParam(param, &g.kp) && ctx.bindParam(param + 1, &g.ki) &&
            ctx.bindParam(param + 2, &g.kd) && ctx.bindParam(param + 3, &g.d_cutoff) &&
            ctx.bindSignal(signal, &p.error) && ctx.bindSignal(signal + 1, &p.p_term) &&
            ctx.bindSignal(signal + 2, &p.i_term) && ctx.bindSignal(signal + 3, &p.d_term) &&
            ctx.bindSignal(signal + 4, &p.integrator);
    }

    static void modeChanged(void *self, uint16_t)
    {
        auto &controller = *static_cast<AuxController *>(self);
        if (controller.m_mode == controller.m_observed_mode) {
            return;
        }
        controller.m_observed_mode = controller.m_mode;
        controller.m_boundary_us = core_os::nowUs();
        controller.m_setpoint = 0;
    }

    void queueSettings()
    {
        if ((m_queued_rate != m_config.control_hz || m_queued_telemetry != m_config.telemetry) &&
            m_engine->setClosedLoopConfig(m_channel, m_config.control_hz, m_config.telemetry)) {
            m_queued_rate = m_config.control_hz;
            m_queued_telemetry = m_config.telemetry;
        }
        if (m_queued_params != m_params && m_engine->setClosedLoopParams(m_channel, m_params)) {
            m_queued_params = m_params;
        }
    }

    bool paramsReady() const
    {
        return m_queued_rate == m_config.control_hz && m_queued_telemetry == m_config.telemetry &&
            m_queued_params == m_params && m_engine->state() == LinkState::Cyclic &&
            !m_engine->closedLoopParamsPending(m_channel);
    }

    void updateDiagnostic(bool &active, bool condition, const core_os::DiagCode &code)
    {
        if (active == condition) {
            return;
        }
        active = condition;
        if (active) {
            core_os::raiseDiag(code, m_instance);
        } else {
            core_os::clearDiag(code, m_instance);
        }
    }

    AuxLinkEngine *m_engine = nullptr;
    size_t m_channel = 0;
    uint16_t m_instance = 0;
    uint32_t m_ref = 0;
    link::ChannelConfig m_config;
    uint16_t m_queued_rate = 0;
    link::Telemetry m_queued_telemetry = link::Telemetry::Basic;
    link::ClosedLoopParams m_params;
    link::ClosedLoopParams m_queued_params;
    link::ControlMode m_mode = link::ControlMode::OpenLoop;
    link::ControlMode m_observed_mode = link::ControlMode::OpenLoop;
    std::array<float, 3> m_inputs{};
    std::array<int64_t, 3> m_receipts{};
    int64_t m_boundary_us = 0;
    int64_t m_last_receipt = 0;
    uint32_t m_counter = 0;
    float m_setpoint = 0.0F;
    std::atomic<uint32_t> m_stop_epoch{0};
    link::ClosedLoopState m_state;
    int64_t m_sample_us = 0;
    uint32_t m_age_us = UINT32_MAX;
    bool m_have_state = false;
    bool m_pending = true;
    bool m_faulted = false;
    bool m_rejected = false;
};

core::Instance *make(const core::InstanceConfig &) { return new AuxController; }
} // namespace

const core::ModuleType kAuxCascadePidType{d::kDesc, make};
} // namespace mod_aux_link

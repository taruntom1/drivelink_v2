#include "mod_motor/modules.hpp"
#include "mod_motor/interfaces.hpp"
#include "cascade.hpp"
#include "core_os/clock.hpp"
#include "drivelink/protocol/gen/type_controller_cascade_pid.hpp"

namespace mod_motor {
namespace {
namespace d = drivelink::protocol::defs::controller_cascade_pid;
constexpr uint32_t kStartStageReferences = 1;
constexpr uint32_t kStartStageClaim = 2;

/// controller.cascade_pid: core bindings around the `cascade` library. The
/// wrapper owns the refs, the actuator claim and the freshness boundary (an
/// input receipt newer than the last mode change or arm transition is a
/// fresh command); the cascade does the control.
class Controller final : public core::Instance {
public:
    ~Controller() override {
        if (m_port) { m_port->duty = 0; m_port->claimed = false; }
    }
    bool start(core::InstanceContext &ctx) override {
        auto *a = ctx.ref(d::kActuator), *f = ctx.ref(d::kFeedback);
        auto *actuator = a ? static_cast<Actuator *>(a->queryInterface(kActuatorInterface)) : nullptr;
        m_feedback = f ? static_cast<Feedback *>(f->queryInterface(kFeedbackInterface)) : nullptr;
        if (!actuator || !m_feedback) { ctx.fail(kStartStageReferences, -1); return false; }
        m_port = actuator->claim();
        if (!m_port) { ctx.fail(kStartStageClaim, -1); return false; }
        bool ok = ctx.bindParam(d::kActuator, &m_actuator_ref) && ctx.bindParam(d::kFeedback, &m_feedback_ref) &&
            ctx.bindParam(d::kMode, &m_mode, &modeChanged) && ctx.bindParam(d::kDutyLimit, &m_duty_limit) &&
            ctx.bindParam(d::kVelocityLimit, &m_velocity_limit) &&
            ctx.bindSignal(d::kPosition, &m_position) && ctx.bindSignal(d::kVelocity, &m_velocity) &&
            ctx.bindSignal(d::kDuty, &m_cascade.duty) && ctx.bindSignal(d::kVelocityTarget, &m_cascade.velocity_target) &&
            ctx.bindSignal(d::kWaitingForCommand, &m_cascade.waiting) &&
            ctx.bindInput(d::kVelocitySp, &m_inputs[1], &m_receipts[1]) &&
            ctx.bindInput(d::kPositionSp, &m_inputs[2], &m_receipts[2]) &&
            ctx.bindInput(d::kDutySp, &m_inputs[0], &m_receipts[0]);
        ok = bindPid(ctx, m_cascade.vel, d::kVelKp, d::kVelError) && ok;
        ok = bindPid(ctx, m_cascade.pos, d::kPosKp, d::kPosError) && ok;
        m_requested = m_mode;
        return ok;
    }
    void tick(const core::TickContext &t) override {
        const auto &measurement = m_feedback->measurement();
        m_position = measurement.position; m_velocity = measurement.velocity;
        const auto index = static_cast<size_t>(m_mode);
        m_port->duty = m_cascade.step({
            .mode = static_cast<cascade::Mode>(m_mode),
            .position = m_position,
            .velocity = m_velocity,
            .input = m_inputs[index],
            .fresh = m_receipts[index] > m_boundary_us,
            .dt_s = t.dt_s,
            .duty_limit = m_duty_limit,
            .velocity_limit = m_velocity_limit,
        });
    }
    void onArmTransition(bool armed) override {
        m_cascade.armTransition(armed);
        m_port->duty = 0; m_boundary_us = 0;
    }
    core::Status runAction(uint16_t id, const core::ActionArgs &, core::ActionOut &) override {
        if (id != d::kResetIntegrators) { return core::Status::fail(core::Result::InvalidArgument, core::Detail::UnknownRef); }
        m_cascade.resetIntegrators(); return {};
    }
private:
    // The generated `mode` enum, bound as the u8 it is on the wire.
    enum class Mode : uint8_t { OpenLoop, Velocity, Position };
    static_assert(static_cast<uint8_t>(Mode::Position) == static_cast<uint8_t>(cascade::Mode::Position));

    static bool bindPid(core::InstanceContext &ctx, pid::Kernel &p, uint16_t param, uint16_t signal) {
        return ctx.bindParam(param, &p.kp) && ctx.bindParam(param+1, &p.ki) &&
            ctx.bindParam(param+2, &p.kd) && ctx.bindParam(param+3, &p.cutoff) &&
            ctx.bindSignal(signal, &p.error) && ctx.bindSignal(signal+1, &p.p) &&
            ctx.bindSignal(signal+2, &p.i) && ctx.bindSignal(signal+3, &p.d) && ctx.bindSignal(signal+4, &p.i);
    }
    static void modeChanged(void *self, uint16_t) {
        auto &c = *static_cast<Controller *>(self);
        if (c.m_mode == c.m_requested) { return; }
        c.m_requested = c.m_mode;
        c.m_boundary_us = core_os::nowUs();
        c.m_cascade.modeChanged();
    }
    std::shared_ptr<ControlPort> m_port;
    Feedback *m_feedback = nullptr;
    cascade::Cascade m_cascade;
    uint32_t m_actuator_ref = 0, m_feedback_ref = 0;
    Mode m_mode = Mode::OpenLoop, m_requested = Mode::OpenLoop;
    float m_duty_limit = 1, m_velocity_limit = 100;
    float m_position = 0, m_velocity = 0;
    std::array<float, 3> m_inputs{};
    std::array<int64_t, 3> m_receipts{};
    int64_t m_boundary_us = 0;
};
core::Instance *make(const core::InstanceConfig &) { return new Controller; }
const core::ModuleType controller{d::kDesc, make};
}
const std::array<const core::ModuleType *, 1> kTypes{&controller};
} // namespace mod_motor

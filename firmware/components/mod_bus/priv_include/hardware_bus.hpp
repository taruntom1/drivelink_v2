#pragma once

#include "core/instance.hpp"
#include "core_os/diag_sink.hpp"
#include "hardware_bus_logic.hpp"

namespace mod_bus {

class HardwareBus : public core::Instance, public Bus {
public:
    HardwareBus(const core_os::DiagCode &over, const core_os::DiagCode &fault)
        : m_over_code(over), m_fault_code(fault) {}

    ~HardwareBus() override
    {
        setLatched(m_over, false, m_over_code);
        setFault(false);
    }

    void *queryInterface(uint32_t id) final
    {
        return id == kBusInterface ? static_cast<Bus *>(this) : nullptr;
    }

    void endTick(const core::TickContext &t) final
    {
        const bool over = m_budget.overloaded(t.period_us, t.before_end_us);
        setLatched(m_over, m_overload.update(over, t.period_us, t.elapsed), m_over_code);
        afterModuleTicks(t);
    }

    void setBudget(uint8_t node, size_t tx, size_t rx) final
    {
        m_budget.set(node, exchangeTimeUs(tx, rx));
    }

protected:
    virtual void afterModuleTicks(const core::TickContext &) {}

    void bindContext(core::InstanceContext &ctx)
    {
        m_instance = ctx.instanceId();
        ctx.wantEndTick();
    }

    void releaseBudget(uint8_t node) { m_budget.set(node, 0U); }
    void setFault(bool active) { setLatched(m_fault, active, m_fault_code); }
    uint8_t instanceId() const { return m_instance; }

private:
    void setLatched(bool &active, bool want, const core_os::DiagCode &code)
    {
        if (want && !active) {
            core_os::raiseDiag(code, m_instance);
        } else if (!want && active) {
            core_os::clearDiag(code, m_instance);
        }
        active = want;
    }

    const core_os::DiagCode &m_over_code;
    const core_os::DiagCode &m_fault_code;
    BusBudget m_budget;
    OverloadLatch m_overload;
    uint8_t m_instance = 0;
    bool m_over = false;
    bool m_fault = false;
};

} // namespace mod_bus

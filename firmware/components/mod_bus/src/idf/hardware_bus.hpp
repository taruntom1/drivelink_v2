#pragma once

#include "core/instance.hpp"
#include "core_os/diag_sink.hpp"
#include "driver/gpio.h"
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

class Boot0 {
public:
    Boot0() = default;
    ~Boot0() { reset(); }
    Boot0(const Boot0 &) = delete;
    Boot0 &operator=(const Boot0 &) = delete;

    void reset()
    {
        if (m_pin != GPIO_NUM_NC) {
            (void)gpio_reset_pin(m_pin);
            m_pin = GPIO_NUM_NC;
        }
    }

    esp_err_t holdLow(uint8_t pin)
    {
        if (pin == core::defs::kNoGpio) {
            return ESP_OK;
        }
        if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
            return ESP_ERR_INVALID_ARG;
        }
        // Load the output latch before enabling the output.
        m_pin = static_cast<gpio_num_t>(pin);
        esp_err_t err = gpio_set_level(m_pin, 0);
        if (err == ESP_OK) {
            const gpio_config_t config{
                .pin_bit_mask = uint64_t{1} << pin,
                .mode = GPIO_MODE_OUTPUT,
                .pull_up_en = GPIO_PULLUP_DISABLE,
                .pull_down_en = GPIO_PULLDOWN_DISABLE,
                .intr_type = GPIO_INTR_DISABLE,
            };
            err = gpio_config(&config);
        }
        return err;
    }

private:
    gpio_num_t m_pin = GPIO_NUM_NC;
};

} // namespace mod_bus

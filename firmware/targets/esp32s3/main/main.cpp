// main.cpp - DriveLink v2 entry point.
//
// Startup order: diag, the crash counter (safe mode), NVS and what it holds, the
// UART on the stored link, the core (CoreConfig from the saved settings,
// construct, boot, start) and its CoreLink, then the diag Reporter. A core that fails to start is reported
// (core.InitFailed) and left out; the link and diag keep running, so the host
// can still connect and ask what went wrong. app_main never returns.

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "core/core.hpp"
#include "core/core_link.hpp"
#include "mod_mock/modules.hpp"
#include "mod_aux_link/module.hpp"
#include "mod_aux_link/types.hpp"
#include "mod_bus/modules.hpp"
#include "mod_motor/modules.hpp"
#include "mod_servo/modules.hpp"
#include "core/core_config.hpp"
#include "core/module_type.hpp"
#include "core/registry.hpp"
#include "core_os/boot_info.hpp"
#include "core_os/clock.hpp"
#include "core_os/crash_capture.hpp"
#include "core_os/kv_store.hpp"
#include "diag.hpp"
#include "diag_reporter.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include "drivelink/protocol/gen/types.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mod_imu_bno055/modules.hpp"
#include "uart_transport.hpp"

namespace {

/// The module types the core can instantiate. F3b adds the first ones. Each
/// desc must be its generated kTypeTable entry (checked in startCore()).
const std::array<const core::ModuleType *, 16> kModuleTypes{
    mod_mock::kTypes[0], mod_mock::kTypes[1], mod_mock::kTypes[2], mod_mock::kTypes[3], mod_motor::kTypes[0],
    mod_motor::kHardwareTypes[0], mod_motor::kHardwareTypes[1], &mod_imu_bno055::kType, &mod_servo::kServoPwmType,
    mod_aux_link::kAuxTypes[0], mod_aux_link::kAuxTypes[1], mod_aux_link::kAuxTypes[2], &mod_aux_link::kAuxCascadePidType,
    &mod_bus::kSpiType, &mod_bus::kI2cType, &mod_aux_link::kAuxLinkType};

/// `core.NvsInitFailed` arg0 values. Part of the diag contract
/// (protocol/defs/diag_codes.yaml): never renumber.
constexpr uint32_t kNvsInitErased = 1;
constexpr uint32_t kNvsInitFailed = 2;

/// The core's NVS store. Static: it lives as long as the core, which is
/// never destroyed.
core_os::KvStore &kvStore()
{
    static core_os::KvStore store;
    return store;
}

/// Initialise NVS. A full partition or one from a newer NVS version is
/// erased and initialised again; both that and a failure are reported. The
/// core boots either way (with the defaults when nothing could be read).
void initNvs()
{
    const core_os::NvsInitResult r = core_os::nvsInit();
    if (r.erased) {
        DIAG_ERROR(diag::codes::core::kNvsInitFailed, r.first_err, kNvsInitErased, 0);
    }
    if (r.err != ESP_OK) {
        DIAG_ERROR(diag::codes::core::kNvsInitFailed, r.err, kNvsInitFailed, 0);
    }
}

/// Open the UART on this boot's link: a trial, else the confirmed link, else the
/// factory one (`core.LinkReverted` for each link that failed). nullptr when none
/// opens.
std::unique_ptr<drivelink::link::Link> openLink(core::LinkBoot &link)
{
    do {
        uart_comm::UartCommConfig cfg{};
        cfg.tx_pin = link.running.tx_pin;
        cfg.rx_pin = link.running.rx_pin;
        cfg.baud_rate = static_cast<int>(link.running.rate());
        auto uart = uart_comm::openLink(cfg);
        if (uart) {
            return uart;
        }
    } while (core::fallBackLink(link, ESP_FAIL));
    return nullptr;
}

/// Build, boot and start the core: the registry, the layout and params from
/// the plan (or the defaults), the instances and the configured loops. The Core lives on the heap: app_main's stack is small. On
/// failure it reports core.InitFailed and returns nullptr; the rest of the
/// firmware keeps running.
std::unique_ptr<core::Core> startCore(core::BootPlan plan)
{
    const std::span<const core::ModuleType *const> types(kModuleTypes);
    for (size_t i = 0; i < types.size(); ++i) {
        if (!core::descIsInTable(*types[i], drivelink::protocol::defs::kTypeTable)) {
            DIAG_ERROR(diag::codes::core::kInitFailed, ESP_ERR_INVALID_ARG, core::kInitStageRegistry, i);
            return nullptr;
        }
    }

    core::BringUp up = core::bringUp(std::move(plan), core::coreConfigFromKconfig(), types);
    core::Status st = up.status;
    if (!st.ok() && up.stage == core::kInitStageRegistry) {
        DIAG_ERROR(diag::codes::core::kInitFailed, ESP_ERR_INVALID_ARG, core::kInitStageRegistry, st.index);
        return nullptr;
    }
    if (!st.ok()) {
        DIAG_ERROR(diag::codes::core::kInitFailed, ESP_ERR_INVALID_STATE, core::kInitStageBoot, 0);
        return nullptr;
    }
    std::unique_ptr<core::Core> c = std::move(up.core);
    st = c->start();
    if (!st.ok()) {
        DIAG_ERROR(diag::codes::core::kInitFailed, ESP_ERR_INVALID_STATE, core::kInitStageBoot, 0);
        return nullptr;
    }
    return c;
}

/// A link trial ends in LINK_CONFIRM or in the config task's reboot. This is for
/// a trial where that task never runs (the core or its link did not start, or it
/// hangs): nobody could confirm, so go back to the confirmed link.
void guardLinkTrial(const core::Core *core, bool trial)
{
    constexpr int64_t kMarginUs = 10'000'000;
    static const int64_t deadline_us =
        core_os::nowUs() + (static_cast<int64_t>(core::LinkTrialTimes{}.pins_ms) * 1000) + kMarginUs;
    if (trial && (core == nullptr || core->linkTrialActive()) && core_os::nowUs() >= deadline_us) {
        core_os::reboot();
    }
}

[[noreturn]] void idleForever(const core::Core *core = nullptr, bool trial = false)
{
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        guardLinkTrial(core, trial);
    }
}

} // namespace

extern "C" void app_main(void)
{
    core_os::initializeCrashCapture();
    // First, so that anything below can report.
    diag::init();

    // Before anything a saved setting decides, the link included.
    const core::SafeModeDecision safe = core::countBoot();
    initNvs();
    core::BootPlan plan = core::loadBoot(kvStore(), safe, *core::coreConfigFromKconfig().board);

    std::unique_ptr<drivelink::link::Link> uart_obj = openLink(plan.link);
    if (!uart_obj) {
        // There is no link to report on. Stay alive; the board remains reachable over JTAG or reset.
        idleForever();
    }
    drivelink::link::Link &uart = *uart_obj;
    const bool trial = plan.link.trial;

    // Core owns every protocol-facing service.
    std::unique_ptr<core::Core> core_obj = startCore(std::move(plan));
    std::unique_ptr<core::CoreLink> core_link;
    if (core_obj) {
        core_link = std::make_unique<core::CoreLink>(*core_obj, uart);
    }

    // Last, so Boot carries the final instance counts. Records from above are
    // waiting in the diag queue and go out right after Boot.
    diag::ReporterConfig diag_cfg{};
    diag_cfg.instances_ok=core_obj?static_cast<uint8_t>(core_obj->instanceCount()):0;
    diag_cfg.instances_failed=core_obj?static_cast<uint8_t>(core_obj->instancesFailed()):0;
    diag_cfg.safe_mode=core_obj && core_obj->safeMode();
    diag::Reporter reporter(uart, diag_cfg);
    core_os::cacheFixedTaskHandles();

    idleForever(core_obj.get(), trial);
}

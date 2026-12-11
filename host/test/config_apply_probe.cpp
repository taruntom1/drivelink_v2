#include "drivelink/config.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_actuator_servo_pwm.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include "test_options.hpp"
#include <algorithm>
#include <iostream>
#include <thread>

using namespace drivelink;
namespace defs = protocol::defs;

namespace
{
constexpr ConfigOptions patch{.patch = true};
constexpr ConfigApplyOptions discard{.discard_pending = true};
constexpr uint16_t test_setting = 32512;
constexpr Ref watchdog{0, 0, defs::system::kWatchdogMs};

void check(bool success, std::string_view message)
{
    if (!success) { throw std::runtime_error(std::string(message)); }
}

void checkApplied(const ConfigApplyResult &result)
{
    if (result.ok()) { return; }
    for (const auto &issue : result.issues) { std::cerr << issue.path << " " << issue.message << '\n'; }
    for (const auto &warning : result.warnings) { std::cerr << warning << '\n'; }
    throw std::runtime_error(result.error ? result.error->what() : "configuration validation failed");
}

void checkRefused(const ConfigApplyResult &result, ConfigApplyStage stage, std::string_view fragment)
{
    check(!result.ok() && result.failed_stage == stage && result.error &&
          result.error->kind == ErrorKind::Rejected && std::string_view(result.error->what()).find(fragment) != std::string_view::npos,
          result.error ? result.error->what() : "expected apply refusal");
}

DeviceSnapshot snapshot(Client &client) { return DeviceModel(client).snapshot(); }

DeviceConfig overlay(ConfigParams settings = {})
{
    DeviceConfig config;
    config.version = 1;
    config.system = std::move(settings);
    return config;
}

uint32_t get(Client &client, Ref ref, bool pending = false)
{
    return client.get(std::span{&ref, 1}, pending).values.front();
}

void set(Client &client, Ref ref, uint32_t value)
{
    client.set(std::span{&ref, 1}, std::span{&value, 1});
}

void save(Client &client) { client.system(static_cast<uint8_t>(defs::SystemOp::Save)); }

template<class Operation>
void prepareGuardFixture(Operation operation, bool arming = false)
{
    for (unsigned attempt = 0; ; ++attempt)
    {
        try { operation(); return; }
        catch (const DeviceError &error)
        {
            // Native scheduling can delay a loop past the group handoff. The
            // fixture retries only explicit refusals before application.
            const auto detail = static_cast<defs::Detail>(error.detail);
            const bool retryable = arming ? detail == defs::Detail::DisarmRaced
                : detail == defs::Detail::StagingBusy || detail == defs::Detail::Withdrawn;
            if (attempt == 9 || error.result != static_cast<uint8_t>(defs::Result::Busy) || !retryable) { throw; }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

Instance entry(const ModelLayout &layout, const std::string &label)
{
    const auto found = std::ranges::find_if(layout, [&](const auto &item) { return item.second.instance.label == label; });
    check(found != layout.end(), label);
    return found->second.instance;
}

DeviceConfig layoutConfig(uint64_t first_pin, uint64_t second_pin, uint64_t first_unit = 0, uint64_t second_unit = 1)
{
    // Units are explicit (D-87): each servo names its LEDC channel and timer.
    const auto servo = [](uint64_t pin, uint64_t unit) {
        return InstanceConfig{"actuator.servo_pwm", "sensor",
                              {{"pwm_pin", {pin, {}}}, {"unit", {unit, {}}}, {"ledc_timer", {uint64_t{0}, {}}}}};
    };
    auto config = overlay({{"limits.loops", {uint64_t{5}, {}}}, {"watchdog_ms", {uint64_t{500}, {}}}});
    config.name = "Declarative";
    config.loops = std::map<std::string, LoopConfig>{
        {"control", {}}, {"sensor", {}}, {"extra-a", {}}, {"extra-b", {}},
        {"new-loop", {{{"rate_hz", {uint64_t{250}, {}}}, {"realtime", {true, {}}}}}}};
    config.instances = std::map<std::string, InstanceConfig>{
        {"servo-a", servo(first_pin, first_unit)},
        {"servo-b", servo(second_pin, second_unit)},
        {"new.motor", {"actuator.mock", "new-loop", {{"gain", {35.0, {}}}}}},
        {"new.encoder", {"feedback.mock", "new-loop", {{"actuator", {std::string("new.motor"), {}}}}}},
        {"fusion", {"fusion.mock", "sensor", {{"feedback", {std::string("new.encoder.velocity"), {}}}}}},
    };
    return config;
}

void stageLayout(Client &client)
{
    const auto config = layoutConfig(4, 5);
    const auto result = applyConfig(client, snapshot(client), config);
    checkApplied(result);
    check(result.saved && result.pending_reboot == true && result.completed_operations >= 11, "saved staged layout");
    const auto after = snapshot(client);
    const auto loop = entry(after.pending, "new-loop");
    const auto motor = entry(after.pending, "new.motor");
    const auto encoder = entry(after.pending, "new.encoder");
    const auto fusion = entry(after.pending, "fusion");
    check(motor.loop == loop.instance && encoder.loop == loop.instance, "allocated new loop");
    check(get(client, {encoder.type, encoder.instance, 1}, true) == defs::wiringRef(motor.type, motor.instance),
          "allocated ref");
    check(get(client, {fusion.type, fusion.instance, 1}, true) == defs::sourceRef(encoder.type, encoder.instance, 256),
          "allocated source");
    const auto second = applyConfig(client, after, config);
    checkApplied(second);
    check(!second.saved && second.completed_operations == 0 && second.pending_reboot == true, "idempotent before reboot");
}

void changeLayout(Client &client)
{
    auto config = layoutConfig(4, 5);
    check(verifyConfig(snapshot(client), config, {}, true).ok(), "configured after reboot");
    DeviceConfig tune;
    tune.version = 1;
    tune.instances = std::map<std::string, InstanceConfig>{
        {"servo-a", {"actuator.servo_pwm", "sensor", {{"trim", {0.125, {}}}}}},
        {"new.motor", {"actuator.mock", "new-loop", {{"deadband", {0.25, {}}}}}}};
    const auto updated = applyConfig(client, snapshot(client), tune, patch, {.no_save = true});
    checkApplied(updated);
    check(!updated.saved && updated.pending_reboot == false, "live-only no-save");
    check((client.waitForFreshStatus(std::chrono::seconds(1)).flags & 8) != 0, "no-save dirty");
    const auto tuned = snapshot(client);
    const auto motor = entry(tuned.configured, "new.motor");
    const auto tuned_servo = entry(tuned.configured, "servo-a");
    check(get(client, {tuned_servo.type, tuned_servo.instance, 12}) == valueBits(0.125F), "different live loop updated");
    check(get(client, {motor.type, motor.instance, 2}) == valueBits(35.0F), "patch preserves gain");
    check(get(client, {motor.type, motor.instance, 3}) == valueBits(0.25F), "patch writes deadband");
    save(client);
    tune.instances->erase("servo-a");
    tune.instances->at("new.motor").params.clear();
    checkApplied(applyConfig(client, snapshot(client), tune, {.patch = true, .reset_defaults = true}));
    check(get(client, {motor.type, motor.instance, 2}) == valueBits(10.0F), "reset gain");

    config = layoutConfig(5, 4, 1, 0); // the units move too: cleared first, with the pins
    config.system->at("limits.loops").value = uint64_t{3};
    config.loops->erase("extra-a");
    config.loops->erase("extra-b");
    config.instances->at("new.motor").params.clear();
    checkApplied(applyConfig(client, snapshot(client), config));
    const auto staged = snapshot(client);
    const auto servo_a = entry(staged.pending, "servo-a");
    const auto servo_b = entry(staged.pending, "servo-b");
    check(staged.pending.size() == 8 && get(client, {0, 0, defs::system::kLimitsLoops}, true) == 3, "lowered limit");
    check(get(client, {servo_a.type, servo_a.instance, 1}, true) == 5 &&
          get(client, {servo_b.type, servo_b.instance, 1}, true) == 4, "swapped pins");
    check(get(client, {servo_a.type, servo_a.instance, defs::actuator_servo_pwm::kUnit}, true) == 1 &&
          get(client, {servo_b.type, servo_b.instance, defs::actuator_servo_pwm::kUnit}, true) == 0, "swapped units");
}

void armedGuard(Client &client)
{
    set(client, watchdog, 1000);
    save(client);
    auto config = overlay({{"watchdog_ms", {uint64_t{500}, {}}}});
    prepareGuardFixture([&] { client.cmdConfigure(0, 0, {}); });
    const auto before_arm = snapshot(client);
    prepareGuardFixture([&] { client.arm(); }, true);
    checkRefused(applyConfig(client, before_arm, config, patch), ConfigApplyStage::Preflight, "disarmed");
    client.disarm();
    check(get(client, watchdog) == 1000, "armed refusal sent no SET");
}

void dirtyGuard(Client &client)
{
    save(client);
    auto config = overlay({{"watchdog_ms", {uint64_t{500}, {}}}});
    client.remove(5, 0);
    set(client, watchdog, 777);
    checkRefused(applyConfig(client, snapshot(client), config, patch), ConfigApplyStage::Preflight, "unsaved edits");
    auto invalid = overlay({{"watchdog_ms", {uint64_t{1001}, "system.watchdog_ms"}}});
    const auto rejected = applyConfig(client, snapshot(client), invalid, patch, discard);
    check(!rejected.ok() && !rejected.discarded_pending && rejected.issues.size() == 1, "validate before discard");
    check(client.instances(true).size() == 1 && get(client, watchdog) == 777, "invalid file preserved edits");

    config.instances = std::map<std::string, InstanceConfig>{
        {"restored-motor", {"actuator.mock", "control", {}}}};
    const auto restored = applyConfig(client, snapshot(client), config, patch, discard);
    checkApplied(restored);
    check(restored.discarded_pending && restored.saved && get(client, watchdog) == 500, "discard and re-plan");
    check(entry(snapshot(client).pending, "restored-motor").loop == 0, "resolve against restored control loop");
}

void discardWithoutSaved(Client &client)
{
    set(client, watchdog, 777);
    client.remove(5, 0);
    const auto result = applyConfig(client, snapshot(client), overlay({{"watchdog_ms", {uint64_t{500}, {}}}}),
                                    patch, discard);
    checkRefused(result, ConfigApplyStage::Discard, "rejected");
    check(result.error->detail == static_cast<uint8_t>(defs::Detail::NoSavedConfig) &&
          result.discarded_pending && !result.saved && result.completed_operations == 0, "stop after NoSavedConfig");
    check(client.instances(true).size() == 2 && get(client, watchdog) == 777, "pre-existing live edit preserved");
}

void safeMode(Client &client)
{
    auto config = overlay({{"test.setting", {uint64_t{30}, {}}}});
    checkRefused(applyConfig(client, snapshot(client), config, patch), ConfigApplyStage::Preflight, "safe mode");
    checkApplied(applyConfig(client, snapshot(client), config, patch, {.allow_safe_mode = true}));
    check(get(client, {0, 0, test_setting}, true) == 30, "safe-mode override staged setting");
}

void saveRefused(Client &client, bool has_saved)
{
    const auto before = snapshot(client);
    auto config = overlay({{"watchdog_ms", {uint64_t{500}, {}}}, {"test.setting", {uint64_t{35}, {}}}});
    config.name = "attempt";
    const auto result = applyConfig(client, before, config, patch);
    checkRefused(result, ConfigApplyStage::Save, "rejected");
    check(result.error->detail == static_cast<uint8_t>(defs::Detail::StorageFailed) &&
          result.completed_operations == 3 && !result.saved && result.rollback == ConfigRollbackState::Restored,
          "SAVE failure rolled back");
    const auto after = snapshot(client);
    check(after.info.name == before.info.name && after.system_params == before.system_params &&
          after.pending_system_params == before.pending_system_params, "live values, name and staged setting restored");
    check(result.warnings.empty() == has_saved, "NoSavedConfig warning");
}

void savedPendingRollback(Client &client)
{
    const Ref setting{0, 0, test_setting};
    checkApplied(applyConfig(client, snapshot(client), overlay({{"test.setting", {uint64_t{25}, {}}}}), patch));
    check(get(client, setting, true) == 25, "saved pending setting");
    auto config = overlay();
    config.instances = std::map<std::string, InstanceConfig>{
        {"board-refusal", {"actuator.servo_pwm", "sensor",
                           {{"pwm_pin", {uint64_t{20}, {}}}, {"unit", {uint64_t{2}, {}}}, {"ledc_timer", {uint64_t{0}, {}}}}}}};
    const auto result = applyConfig(client, snapshot(client), config, patch);
    checkRefused(result, ConfigApplyStage::Operations, "rejected");
    check(result.error->detail == static_cast<uint8_t>(defs::Detail::GpioNotAllowed) &&
          result.completed_operations == 1 && result.rollback == ConfigRollbackState::Restored,
          "staging refusal rolled back");
    check(!result.warnings.empty() && result.pending_reboot == true && get(client, setting, true) == 10,
          "earlier SAVE remains pending reboot");
}

void failedServo(Client &client)
{
    auto config = overlay();
    config.instances = std::map<std::string, InstanceConfig>{{"failed-servo", {"actuator.servo_pwm", "sensor", {}}}};
    checkApplied(applyConfig(client, snapshot(client), config, patch));
}

void verifyFailedServo(Client &client)
{
    const auto before = snapshot(client);
    const auto config = overlay({{"watchdog_ms", {uint64_t{500}, {}}}});
    const auto verify = verifyConfig(before, config, patch, true);
    check(!verify.ok() && verify.residual && verify.non_running.size() == 1 &&
          verify.non_running.front().label == "failed-servo" && !verify.new_diagnostics.empty(),
          "verify reports residual, failed instance and new diagnostics");
    const auto live = applyConfig(client, before, config, patch);
    checkApplied(live);
    check(live.saved && live.verification && live.verification->non_running.empty() &&
          live.verification->new_diagnostics.empty() && get(client, watchdog) == 500,
          "an unrelated existing failure allows a live-only apply");

    const auto servo = verify.non_running.front();
    const Ref speed{servo.type, servo.instance, defs::actuator_servo_pwm::kMaxSpeed};
    auto touched = overlay();
    touched.instances = std::map<std::string, InstanceConfig>{
        {servo.label, {"actuator.servo_pwm", "sensor", {{"max_speed", {10.0, {}}}}}}};
    const auto result = applyConfig(client, snapshot(client), touched, patch, {.no_save = true});
    checkRefused(result, ConfigApplyStage::Verify, "verification failed");
    check(result.verification && result.verification->non_running.size() == 1 &&
          result.verification->non_running.front().label == servo.label &&
          result.rollback == ConfigRollbackState::Restored && get(client, speed) == valueBits(0.0F),
          "touching an offline instance fails verification and rolls back with no-save");

    auto was_running = snapshot(client);
    // Simulate a same-boot instance failure between the baseline and reload.
    was_running.configured.at({servo.type, servo.instance}).instance.state = 0;
    const auto transition = applyConfig(client, was_running, overlay({{"watchdog_ms", {uint64_t{600}, {}}}}),
                                        patch, {.no_save = true});
    checkRefused(transition, ConfigApplyStage::Verify, "verification failed");
    check(transition.verification && transition.verification->non_running.size() == 1 &&
          transition.verification->non_running.front().label == servo.label &&
          transition.rollback == ConfigRollbackState::Restored && get(client, watchdog) == 500,
          "verification reports an instance that stopped after the baseline");

    const auto saved = applyConfig(client, snapshot(client), touched, patch);
    checkRefused(saved, ConfigApplyStage::Verify, "verification failed");
    check(saved.saved && saved.rollback == ConfigRollbackState::NotNeeded && get(client, speed) == valueBits(10.0F),
          "verification failure preserves accepted SAVE");
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 3) { return 2; }
    try
    {
        Session session(argv[1], testOptions());
        Client client(session);
        const std::string_view scenario = argv[2];
        if (scenario == "stage-layout") { stageLayout(client); }
        else if (scenario == "change-layout") { changeLayout(client); }
        else if (scenario == "armed-guard") { armedGuard(client); }
        else if (scenario == "dirty-guard") { dirtyGuard(client); }
        else if (scenario == "no-saved-discard") { discardWithoutSaved(client); }
        else if (scenario == "safe-mode") { safeMode(client); }
        else if (scenario == "link-trial")
        {
            checkRefused(applyConfig(client, snapshot(client), overlay(), patch), ConfigApplyStage::Preflight, "link trial");
        }
        else if (scenario == "save-refused" || scenario == "first-save-refused")
        {
            saveRefused(client, scenario == "save-refused");
        }
        else if (scenario == "saved-pending-rollback") { savedPendingRollback(client); }
        else if (scenario == "saved-pending-boot")
        {
            check(get(client, {0, 0, test_setting}) == 25, "earlier saved setting booted");
        }
        else if (scenario == "failed-servo") { failedServo(client); }
        else if (scenario == "verify-failed-servo") { verifyFailedServo(client); }
        else { return 2; }
        std::cout << "PASS " << scenario << '\n';
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

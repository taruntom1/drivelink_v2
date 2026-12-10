#include "config_internal.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include <algorithm>
#include <ranges>
#include <set>
#include <tuple>

namespace drivelink
{
struct detail::ConfigClientAccess
{
    static Client bind(Client &client, uint64_t generation)
    {
        Client bound(client.session());
        bound.m_generation = generation;
        return bound;
    }
};

namespace
{
namespace defs = protocol::defs;
constexpr uint8_t kInfoPendingReboot = 1, kInfoSafeMode = 8;
constexpr uint8_t kStatusDirty = 8, kDisarmed = 0, kRunning = 0, kDiagActive = 1;

bool hasFlag(const ItemDescriptor &item, defs::ItemFlag flag)
{
    return (item.flags & static_cast<uint16_t>(flag)) != 0;
}

bool refused(const Error &error, defs::Result result, defs::Detail detail)
{
    return error.kind == ErrorKind::Rejected && error.result == static_cast<uint8_t>(result) &&
           error.detail == static_cast<uint8_t>(detail);
}

bool uncertain(const Error &error)
{
    return error.outcome_unknown || error.boot_changed;
}

[[noreturn]] void guardRefusal(const char *message)
{
    throw Error(ErrorKind::Rejected, message);
}

bool checkState(Client &client, const DeviceSnapshot &snapshot, const ConfigApplyOptions &options)
{
    if (options.skip_state_guards_for_tests) { return false; }
    if (snapshot.info.link_trial_ms) { guardRefusal("a link trial is active. Confirm it or let it revert"); }
    if ((snapshot.info.flags & kInfoSafeMode) && !options.allow_safe_mode)
    {
        guardRefusal("device is in safe mode. Use --allow-safe-mode to override");
    }
    const auto status = client.waitForFreshStatusAtDeviceRate();
    detail::requireConfigGeneration(client, snapshot.generation);
    if (status.arm_state != kDisarmed) { guardRefusal("device must be disarmed before applying configuration"); }
    const bool dirty = (status.flags & kStatusDirty) != 0;
    if (dirty && !options.discard_pending)
    {
        guardRefusal("device has unsaved edits. Use --discard-pending to discard them");
    }
    return dirty;
}

struct Batch
{
    std::vector<Ref> refs;
    std::vector<uint32_t> values;
};

struct RestoreValue
{
    Ref ref;
    uint32_t bits;
    bool persisted;
};

auto batchKey(const ConfigWrite &write)
{
    return std::tuple{write.phase, write.domain, write.running_loop};
}

size_t maxSetEntries(size_t payload)
{
    // Requests have four header bytes and eight bytes per entry. Replies
    // have six header bytes and four bytes per entry. Both include a count.
    if (payload < 13) { throw Error(ErrorKind::Protocol, "payload cap cannot fit one SET entry"); }
    return std::min({size_t{64}, (payload - 5) / 8, (payload - 7) / 4});
}

struct Executor
{
    Client &client;
    const DeviceSnapshot &baseline;
    ConfigApplyResult &result;
    size_t max_entries;
    std::map<std::string, uint8_t> allocated;
    std::vector<std::vector<RestoreValue>> live_undo;
    bool name_changed = false;

    void checkBoot() const { detail::requireConfigGeneration(client, baseline.generation); }
    uint8_t resolve(const ConfigAddress &address) const;
    uint32_t resolve(const std::variant<uint32_t, ConfigBinding> &value) const;
    void write(const ConfigPlan &plan);
    void writeLayout(const ConfigOperation &operation);
    void writeBatch(const ConfigPlan &plan, size_t first, const ConfigWrite &initial);
    void rollback();
};

uint8_t Executor::resolve(const ConfigAddress &address) const
{
    if (address.instance) { return *address.instance; }
    const auto found = allocated.find(address.label);
    if (found == allocated.end())
    {
        throw Error(ErrorKind::Protocol, "missing allocated address for " + address.label);
    }
    return found->second;
}

uint32_t Executor::resolve(const std::variant<uint32_t, ConfigBinding> &value) const
{
    if (const auto *bits = std::get_if<uint32_t>(&value)) { return *bits; }
    const auto &binding = std::get<ConfigBinding>(value);
    const auto id = resolve(binding.target);
    return binding.item ? defs::sourceRef(binding.target.type, id, *binding.item)
                        : defs::wiringRef(binding.target.type, id);
}

void Executor::writeBatch(const ConfigPlan &plan, size_t first, const ConfigWrite &initial)
{
    Batch batch;
    std::vector<RestoreValue> undo;
    const bool pending = initial.domain == ConfigWriteDomain::Pending;
    for (size_t index = first; index < plan.operations.size() && batch.refs.size() < max_entries; ++index)
    {
        const auto *write = std::get_if<ConfigWrite>(&plan.operations[index]);
        if (!write || batchKey(*write) != batchKey(initial)) { break; }
        const Ref ref{write->target.type, resolve(write->target), write->item};
        if (std::ranges::find(batch.refs, ref) != batch.refs.end()) { break; }
        const auto &desc = baseline.types.at(ref.type).items.at(ref.item).descriptor;
        const auto configured = baseline.configured.find({ref.type, ref.instance});
        if (pending && !hasFlag(desc, defs::ItemFlag::RebootRequired) && configured != baseline.configured.end())
        {
            throw Error(ErrorKind::Rejected,
                        "pending write would target a configured entry. Reload and re-plan before applying");
        }
        if (!pending)
        {
            if (ref.type != defs::system::kTypeId && configured == baseline.configured.end())
            {
                throw Error(ErrorKind::Protocol, "live write has no configured entry");
            }
            const auto &values = ref.type == defs::system::kTypeId ? baseline.system_params : configured->second.params;
            undo.push_back({ref, valueBits(values.at(ref.item)), hasFlag(desc, defs::ItemFlag::Persist)});
        }
        batch.refs.push_back(ref);
        batch.values.push_back(resolve(write->value));
    }

    checkBoot();
    const auto reply = client.set(batch.refs, batch.values);
    result.completed_operations += batch.refs.size();
    if (!undo.empty()) { live_undo.push_back(std::move(undo)); }
    checkBoot();
    if (reply.pending_reboot != pending || reply.values != batch.values)
    {
        throw Error(ErrorKind::Rejected, "SET applied a value or domain different from the configuration plan",
                    reply.result);
    }
}

void Executor::write(const ConfigPlan &plan)
{
    while (result.completed_operations < plan.operations.size())
    {
        const auto index = result.completed_operations;
        const auto &operation = plan.operations[index];
        try
        {
            if (const auto *batch = std::get_if<ConfigWrite>(&operation)) { writeBatch(plan, index, *batch); }
            else { writeLayout(operation); }
        }
        catch (Error &error)
        {
            const auto description = std::visit([&](const auto &op) -> std::string {
                using Op = std::decay_t<decltype(op)>;
                if constexpr (std::is_same_v<Op, ConfigSetName>) { return "SET_NAME"; }
                else if constexpr (std::is_same_v<Op, ConfigAdd>) { return "ADD_INSTANCE for " + op.target.label; }
                else if constexpr (std::is_same_v<Op, ConfigRemove>) { return "REMOVE_INSTANCE for " + op.target.label; }
                else
                {
                    const auto &item = baseline.types.at(op.target.type).items.at(op.item).descriptor;
                    const auto label = op.target.label.empty() ? "system" : op.target.label;
                    return "SET batch starting at " + label + "." + item.name;
                }
            }, operation);
            error.setMessage(description + " failed. " + error.what());
            throw;
        }
    }
}

void Executor::writeLayout(const ConfigOperation &operation)
{
    checkBoot();
    if (const auto *add = std::get_if<ConfigAdd>(&operation))
    {
        const auto loop = add->loop ? resolve(*add->loop) : uint8_t{255};
        const auto added = client.add(add->target.type, add->target.label, loop);
        ++result.completed_operations;
        if (added.instance == 255 || !allocated.emplace(add->target.label, added.instance).second)
        {
            throw Error(ErrorKind::Protocol, "invalid allocated address");
        }
    }
    else if (const auto *remove = std::get_if<ConfigRemove>(&operation))
    {
        client.remove(remove->target.type, resolve(remove->target));
        ++result.completed_operations;
    }
    else
    {
        client.setName(std::get<ConfigSetName>(operation).value);
        name_changed = true;
        ++result.completed_operations;
    }
    checkBoot();
}

void Executor::rollback()
{
    checkBoot();
    client.discard();
    checkBoot();
    bool no_saved_config = false;
    try
    {
        client.system(static_cast<uint8_t>(defs::SystemOp::Revert));
    }
    catch (const Error &error)
    {
        if (!refused(error, defs::Result::NotFound, defs::Detail::NoSavedConfig)) { throw; }
        no_saved_config = true;
    }
    for (const auto &undo : std::views::reverse(live_undo))
    {
        Batch batch;
        for (const auto &value : undo)
        {
            if (!no_saved_config && value.persisted) { continue; }
            batch.refs.push_back(value.ref);
            batch.values.push_back(value.bits);
        }
        if (batch.refs.empty()) { continue; }
        checkBoot();
        const auto reply = client.set(batch.refs, batch.values);
        if (reply.pending_reboot || reply.values != batch.values)
        {
            throw Error(ErrorKind::Rejected, "SET did not restore the previous live values", reply.result);
        }
    }
    if (no_saved_config && name_changed)
    {
        checkBoot();
        client.setName(baseline.info.name);
    }
    checkBoot();
    result.rollback = ConfigRollbackState::Restored;
    if (no_saved_config)
    {
        result.warnings.push_back("NoSavedConfig: restored this apply's live values. The device may still report unsaved edits");
    }
    if (baseline.info.flags & kInfoPendingReboot)
    {
        result.warnings.push_back("Earlier saved changes still boot from NVS. The pending view now uses boot values. Reboot before editing again");
    }
}

void verifyLiveInstances(ConfigVerifyResult &result, const DeviceSnapshot &baseline,
                         const DeviceSnapshot &after, const ConfigPlan &plan)
{
    std::set<InstanceKey> written;
    for (const auto &operation : plan.operations)
    {
        const auto *write = std::get_if<ConfigWrite>(&operation);
        if (write && write->target.type != defs::system::kTypeId && write->target.instance)
        {
            written.emplace(write->target.type, *write->target.instance);
        }
    }
    for (const auto &[key, entry] : after.configured)
    {
        if (entry.instance.state == kRunning) { continue; }
        const auto before = baseline.configured.find(key);
        if (written.contains(key) || (before != baseline.configured.end() && before->second.instance.state == kRunning))
        {
            result.non_running.push_back(entry.instance);
        }
    }
}

void reportError(ConfigApplyResult &result, ConfigApplyStage stage, const Error &error)
{
    result.failed_stage = stage;
    result.error = error;
    if (uncertain(error))
    {
        result.pending_reboot.reset();
        if (!result.saved) { result.rollback = ConfigRollbackState::SkippedUncertain; }
        result.warnings.push_back("Device state needs reconciliation. Run config diff before retrying");
    }
}
} // namespace

ConfigVerifyResult verifyConfig(const DeviceSnapshot &snapshot, const DeviceConfig &config,
                                const ConfigOptions &options, bool require_running,
                                std::span<const DiagEntry> previous_diagnostics)
{
    ConfigVerifyResult result;
    auto residual = planConfig(snapshot, config, options);
    if (!residual) { result.issues = std::move(residual.error()); }
    else if (residual->hasChanges()) { result.residual = std::move(*residual); }
    if (require_running)
    {
        for (const auto &[key, entry] : snapshot.configured)
        {
            if (entry.instance.state != kRunning) { result.non_running.push_back(entry.instance); }
        }
    }
    const auto activeKey = [](const DiagEntry &entry) { return std::tie(entry.source, entry.instance, entry.code); };
    for (const auto &entry : snapshot.diagnostics)
    {
        if ((entry.state & kDiagActive) && !std::ranges::any_of(previous_diagnostics, [&](const DiagEntry &previous) {
                return (previous.state & kDiagActive) && activeKey(previous) == activeKey(entry);
            }))
        {
            result.new_diagnostics.push_back(entry);
        }
    }
    return result;
}

ConfigApplyResult applyConfig(Client &caller, const DeviceSnapshot &snapshot, const DeviceConfig &config,
                              const ConfigOptions &options, const ConfigApplyOptions &apply_options)
{
    ConfigApplyResult result;
    auto stage = ConfigApplyStage::Preflight;
    auto client = detail::ConfigClientAccess::bind(caller, snapshot.generation);
    try
    {
        if (!snapshot.connected || !snapshot.ready || snapshot.reloading)
        {
            throw Error(ErrorKind::Usage, "apply needs a connected, current device snapshot");
        }
        auto baseline = snapshot;
        baseline.info = detail::currentConfigInfo(client, snapshot);
        result.pending_reboot = (baseline.info.flags & kInfoPendingReboot) != 0;
        result.issues = detail::validateConfigInput(baseline, config, options);
        if (!result.issues.empty()) { result.failed_stage = stage; return result; }

        if (checkState(client, baseline, apply_options))
        {
            stage = ConfigApplyStage::Discard;
            detail::requireConfigGeneration(client, baseline.generation);
            client.discard();
            result.discarded_pending = true;
            result.pending_reboot.reset();
            detail::requireConfigGeneration(client, baseline.generation);
            try
            {
                client.system(static_cast<uint8_t>(defs::SystemOp::Revert));
            }
            catch (const Error &error)
            {
                if (refused(error, defs::Result::NotFound, defs::Detail::NoSavedConfig))
                {
                    result.warnings.push_back("Staged layout edits were discarded. No saved configuration exists to restore live edits");
                }
                throw;
            }
            baseline = detail::refreshConfigSnapshot(client, baseline);
            result.pending_reboot = (baseline.info.flags & kInfoPendingReboot) != 0;
            auto clean_options = apply_options;
            clean_options.discard_pending = false;
            checkState(client, baseline, clean_options);
            stage = ConfigApplyStage::Preflight;
        }

        auto plan = planConfig(baseline, config, options);
        if (!plan) { result.issues = plan.error(); result.failed_stage = stage; return result; }
        result.diff = std::move(plan->diff);
        result.reboot_required = plan->reboot_required;
        const auto entries = std::ranges::any_of(plan->operations, [](const auto &op) {
            return std::holds_alternative<ConfigWrite>(op);
        }) ? maxSetEntries(client.session().maxPayload()) : size_t{0};
        Executor executor{client, baseline, result, entries, {}, {}};
        try
        {
            stage = ConfigApplyStage::Operations;
            if (plan->hasChanges())
            {
                result.pending_reboot.reset();
                executor.write(*plan);
                if (!apply_options.no_save)
                {
                    stage = ConfigApplyStage::Save;
                    executor.checkBoot();
                    client.system(static_cast<uint8_t>(defs::SystemOp::Save));
                    result.saved = true;
                }
            }
            stage = ConfigApplyStage::Verify;
            const auto after = detail::refreshConfigSnapshot(client, baseline);
            result.pending_reboot = (after.info.flags & kInfoPendingReboot) != 0;
            result.verification = verifyConfig(after, config, options, false, snapshot.diagnostics);
            if (plan->hasChanges() && !plan->reboot_required)
            {
                verifyLiveInstances(*result.verification, baseline, after, *plan);
            }
            if (!result.verification->ok()) { guardRefusal("configuration verification failed"); }
        }
        catch (const Error &error)
        {
            reportError(result, stage, error);
            if (!result.saved && plan->hasChanges() && !uncertain(error))
            {
                result.pending_reboot.reset();
                try
                {
                    executor.rollback();
                    const auto info = detail::currentConfigInfo(client, baseline);
                    result.pending_reboot = (info.flags & kInfoPendingReboot) != 0;
                }
                catch (const Error &rollback_error)
                {
                    if (result.rollback != ConfigRollbackState::Restored) { result.rollback = ConfigRollbackState::Failed; }
                    result.rollback_error = rollback_error;
                }
            }
        }
    }
    catch (const Error &error)
    {
        reportError(result, stage, error);
    }
    return result;
}
} // namespace drivelink

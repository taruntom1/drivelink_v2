#include "core/core.hpp"
#include "core_os/capture_memory.hpp"

#include <algorithm>
#include <bitset>
#include <cstring>
#include <cstdio>
#include "core/loop_instance.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include <utility>

#include "core/layout_validation.hpp"
#include "core/persistence.hpp"
#include "core/value.hpp"
#include "core/wiring_order.hpp"
#include "core_os/boot_info.hpp"
#include "core_os/clock.hpp"
#include "core_os/diag_sink.hpp"
#include "drivelink/protocol/gen/diag_codes.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_system.hpp"

namespace core {

namespace {

namespace sys = drivelink::protocol::defs::system;
namespace diag_codes = drivelink::protocol::defs::diag::codes;

constexpr const char *kCrashClearName = "core_crash_clr";

/// The core's own storage for the system params. It runs in no loop: the
/// param service applies system params on the config task.
class SystemInstance final : public Instance {
public:
    bool start(InstanceContext &ctx) override
    {
        ctx.bindParam(sys::kStatusRateHz, &m_status_rate_hz);
        ctx.bindParam(sys::kWatchdogMs, &m_watchdog_ms);
        ctx.bindParam(sys::kDiagCounterPeriodMs, &m_diag_counter_period_ms);
        ctx.bindParam(sys::kDiagPollMs, &m_diag_poll_ms);
        ctx.bindParam(sys::kDiagStackLogS, &m_diag_stack_log_s);
        return true;
    }

    void tick(const TickContext &t) override { (void)t; }

private:
    uint16_t m_status_rate_hz = 10;
    uint16_t m_watchdog_ms = 200;
    uint16_t m_diag_counter_period_ms = 0;
    uint16_t m_diag_poll_ms = 0;
    uint16_t m_diag_stack_log_s = 0;
};

void reportStartFailed(uint8_t type,uint8_t instance,core_os::Err err,uint32_t stage,uint32_t detail = 0) {
    for(const auto &code:defs::diag::kCodeTable) {
        if(static_cast<uint8_t>(code.source)==type && code.code==1 && type>=0x20) {
            core_os::reportDiag(code,err,stage,detail,instance);return;
        }
    }
    core_os::reportDiag(diag_codes::core::kInstanceStartFailed,err,(static_cast<uint32_t>(type)<<8U)|instance,stage,instance);
}

uint32_t instanceArg(uint8_t type_id, uint8_t instance)
{
    return (static_cast<uint32_t>(type_id) << 8U) | instance;
}

/// The OneShotTimer callback, on the esp_timer task: 30 s of normal uptime
/// clear the crash counter.
void clearCrashCount(void *ctx)
{
    (void)ctx;
    core_os::storeCrashCount(0);
}

/// A live param that REVERT reloads: persisted, writable, not reboot_required.
bool revertable(const defs::ItemDesc &item)
{
    return item.kind == defs::ItemKind::Param && defs::hasFlag(item, defs::ItemFlag::Persist) &&
           !defs::hasFlag(item, defs::ItemFlag::ReadOnly) && !defs::hasFlag(item, defs::ItemFlag::RebootRequired);
}

} // namespace

CoreConfig normalizedConfig(CoreConfig config)
{
    config.max_loops = std::clamp<uint8_t>(config.max_loops, 1, kMaxLoops);
    config.max_instances = std::clamp<uint16_t>(config.max_instances, 1, 64);
    config.link_values = std::clamp<uint16_t>(config.link_values, 1, 64);
    config.capture_refs = std::clamp<uint8_t>(config.capture_refs, 1, static_cast<uint8_t>(kMaxCaptureRefs));
    config.subscription_groups = std::min<uint8_t>(config.subscription_groups, defs::kSubGroupChannelCount);
    config.command_groups = std::min<uint8_t>(config.command_groups, defs::kCmdGroupChannelCount);
    config.group_entries = std::clamp<uint8_t>(config.group_entries, 1, kMaxGroupEntries);
    return config;
}

void configureLimits(CoreConfig &config, std::span<const uint32_t> values)
{
    const auto &items = config.system_type->items;
    for (size_t i = 0; i < items.size() && i < values.size(); ++i) {
        const uint32_t v = values[i];
        switch (items[i].id) {
            case sys::kLimitsLoops: config.max_loops = static_cast<uint8_t>(v); break;
            case sys::kLimitsInstances: config.max_instances = static_cast<uint16_t>(v); break;
            case sys::kLimitsSubGroups: config.subscription_groups = static_cast<uint8_t>(v); break;
            case sys::kLimitsCmdGroups: config.command_groups = static_cast<uint8_t>(v); break;
            case sys::kLimitsGroupEntries:
                config.group_entries = static_cast<uint8_t>(std::min<uint32_t>(v, config.group_entries_cap));
                break;
            case sys::kLimitsLinkValues: config.link_values = static_cast<uint16_t>(v); break;
            case sys::kLimitsCaptureRefs:
                config.capture_refs = static_cast<uint8_t>(std::min<uint32_t>(v, config.capture_refs_cap));
                break;
            case sys::kLimitsCaptureKb: config.capture_max_bytes = v * 1024U; break;
            default: break;
        }
    }
}

CoreConfig withSystemSettings(CoreConfig base, std::span<const uint32_t> values)
{
    if (base.configure_system != nullptr) {
        base.configure_system(base, values);
    }
    if (drivelink::hwcaps::usesUartLink(*base.board)) {
        base.closed_pins |= linkFrom(*base.system_type, values).pins();
    }
    return base;
}

Core::Core(const CoreConfig &config)
    : m_config(normalizedConfig(config)),
      m_table(std::max(static_cast<size_t>(m_config.max_instances) + m_config.max_loops, m_config.saved_entries) + 1U),
      m_tasks(std::make_unique<core_os::PeriodicTask[]>(m_config.max_loops)),
      m_params(m_table, std::span(m_loops.data(), m_config.max_loops), &Core::applySystemParam, this),
      m_groups(m_table, std::span(m_loops.data(), m_config.max_loops), m_config.subscription_groups,
               m_config.command_groups, m_config.group_entries),
      m_capture(m_table, std::span(m_loops.data(), m_config.max_loops), m_config.capture_refs,
                core_os::captureCapacity(m_config.capture_max_bytes)),
      m_testgen(m_table, std::span(m_loops.data(), m_config.max_loops), m_arm, m_capture),
      m_ota(*this),
      m_checker(std::make_unique<drivelink::hwcaps::LayoutChecker>()),
      m_pending(m_registry, m_table, m_config, *m_checker)
{
    m_params.setPendingLayout(&m_pending);
    m_params.useArmWord(&m_arm.word);
    m_pending.setLinkGate(&Core::linkChangeAllowed, this);
    m_emergency = std::make_unique<Instance *[]>(m_config.max_instances);
    std::unique_ptr<detail::InstanceRecord> record =
        makeRecord(systemType(), drivelink::protocol::defs::kSystemTypeId, 0, kNoLoop, "system", nullptr);
    record->object = std::make_unique<SystemInstance>();
    m_pending.setSavedSystem({record->shadow.get(), systemType().items.size()}); // the defaults, until boot()
    initializeLimits(*record);
    m_system_ok = startInstance(*record).ok();
    if (m_system_ok) {
        (void)m_table.add(std::move(record)); // the table has room: it was just made
    }
}

void Core::initializeLimits(detail::InstanceRecord &record) {
    const std::array<std::pair<uint16_t, uint32_t>, 8> values{{
        {sys::kLimitsLoops, m_config.max_loops}, {sys::kLimitsInstances, m_config.max_instances},
        {sys::kLimitsSubGroups, static_cast<uint32_t>(m_groups.capacity(GroupKind::Subscription))},
        {sys::kLimitsCmdGroups, static_cast<uint32_t>(m_groups.capacity(GroupKind::Command))},
        {sys::kLimitsGroupEntries, m_groups.entryCapacity()}, {sys::kLimitsLinkValues, m_config.link_values},
        {sys::kLimitsCaptureRefs, m_capture.refCapacity()},
        {sys::kLimitsCaptureKb, m_config.capture_max_bytes / 1024U}}};
    for (const auto &[id, value] : values) { record.shadow[record.itemIndex(id)] = value; }
}

Core::~Core()
{
    stop();
    m_crash_clear.cancel();
}

Status Core::init(std::span<const ModuleType *const> types)
{
    if (!m_system_ok || m_config.max_loops == 0 || m_config.max_loops > kMaxLoops) {
        return Status::fail(Result::Fault, Detail::StartFailed);
    }
    return m_registry.init(types);
}

std::unique_ptr<detail::InstanceRecord> Core::makeRecord(const defs::TypeDesc &desc, uint8_t type_id,
                                                         uint8_t instance, uint8_t loop, const char *label,
                                                         const uint32_t *values)
{
    auto record = std::make_unique<detail::InstanceRecord>();
    record->desc = &desc;
    record->type_id = type_id;
    record->instance = instance;
    record->loop = loop;
    const size_t label_len = std::min(std::strlen(label), kLabelBytes);
    std::memcpy(record->label, label, label_len);
    record->label[label_len] = '\0';
    const size_t n = desc.items.size();
    record->bindings = std::make_unique<detail::Binding[]>(n);
    record->shadow = std::make_unique<uint32_t[]>(n);
    for (size_t i = 0; i < n; ++i) {
        const defs::ItemDesc &item = desc.items[i];
        const uint32_t def = (item.kind == defs::ItemKind::Param) ? item.default_bits : 0U;
        record->shadow[i] = (values != nullptr) ? values[i] : def;
    }
    return record;
}

Status Core::startInstance(detail::InstanceRecord &record)
{
    InstanceContext ctx(record, &m_table);
    const bool started = record.object->start(ctx);

    uint32_t stage = 0;
    int32_t err = 0;
    if (ctx.failed()) {
        stage = ctx.failStage();
        err = ctx.failErr();
    } else if (ctx.bindError() != Detail::None) {
        stage = kStartStageBind;
    } else if (!started) {
        stage = kStartStageNoStage;
    } else {
        for (size_t i = 0; i < record.desc->items.size(); ++i) {
            if (defs::hasFlag(record.desc->items[i], defs::ItemFlag::Source)) {
                bool source_bound = false;
                for (const auto &source : record.sources) { source_bound |= source.param_index == i; }
                if (!source_bound) { stage = kStartStageUnbound; break; }
            }
            if (record.type_id == defs::kSystemTypeId &&
                defs::hasFlag(record.desc->items[i], defs::ItemFlag::RebootRequired)) {
                continue; // no live storage: CoreConfig took it, and the shadow holds its running value
            }
            if (record.desc->items[i].kind != defs::ItemKind::Action && !record.bindings[i].bound) {
                stage = kStartStageUnbound;
                break;
            }
        }
    }
    if (stage == 0U && (ctx.failed() || !started)) {
        stage = kStartStageNoStage; // fail() was called with stage 0
    }
    if (stage != 0U) {
        reportStartFailed(record.type_id,record.instance,err,
                            stage, ctx.failDetail());
        return Status::fail(Result::Fault, Detail::StartFailed);
    }
    return Status::success();
}

void Core::createObject(detail::InstanceRecord &record)
{
    record.state = InstanceState::Failed;
    const ModuleType *type = m_registry.find(record.type_id);
    if (type == nullptr) {
        return; // not reachable: validation checked the type
    }
    const InstanceConfig cfg{&type->desc, record.type_id, record.instance, record.loop, record.label};
    record.object.reset(type->create(cfg));
    if (!record.object) {
        reportStartFailed(record.type_id,record.instance,0,
                            kStartStageCreate);
        return;
    }
    if (!startInstance(record).ok()) {
        record.object.reset();
        record.end_tick = false;
        record.refuse_pause_armed = false;
        // Forget the binds into the freed object; the shadow (its config) stays.
        record.bindings = std::make_unique<detail::Binding[]>(record.desc->items.size());
        return;
    }
    record.state = InstanceState::Running;
}

Status Core::boot(BootPlan plan)
{
    m_ota.initialize();
    if (!m_system_ok) {
        return Status::fail(Result::Fault, Detail::StartFailed);
    }
    if (m_booted || m_started) {
        return Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    if (plan.store == nullptr) {
        return Status::fail(Result::InvalidArgument, Detail::BadValue);
    }
    m_booted = true;
    m_store = plan.store;

    // 1. Safe mode: prepareBoot() decided it and stored the counter.
    m_safe_mode = plan.safe.safe_mode;

    // 2. What prepareBoot() loaded. The system params apply now (the loop
    //    periods too). A reboot_required one runs at the value bootConfig()
    //    built this core with; the pending copy starts from the saved one.
    persist::LoadedConfig &cfg = plan.config;
    m_newest_gen = cfg.newest_gen;
    detail::InstanceRecord &system = systemRecord();
    m_link.initialize(*m_store, plan.link, m_config.link_trial, core_os::nowUs());
    m_pending.setSavedSystem(savedSystemValues(plan, *system.desc));
    std::ranges::copy(runningSystemValues(plan, *system.desc), system.shadow.get());
    initializeLimits(system);
    if (cfg.complete) {
        m_config_loaded = true;
        m_complete_gen = cfg.gen;
        m_name = cfg.name;
    } else if (cfg.found_any) {
        core_os::reportDiag(diag_codes::core::kConfigLoadFailed, 0, cfg.newest_gen, cfg.cause);
    }

    for (size_t i = 0; i < system.desc->items.size(); ++i) {
        const defs::ItemDesc &item = system.desc->items[i];
        if (item.kind == defs::ItemKind::Param && system.bindings[i].bound) {
            storeValue(item.type, system.bindings[i].ptr, system.shadow[i]);
            (void)applySystemParam(this, Ref{system.type_id, system.instance, item.id}, system.shadow[i]); // the tasks aren't running: cannot fail
        }
    }

    if (!cfg.complete) {
        // The board's factory layout (D-89). A build with fewer loops than the
        // board lists keeps the first ones, and the modules that run in them.
        static_assert(drivelink::hwcaps::kNoLoop == kNoLoop);
        std::bitset<256> kept_loops;
        size_t loops = 0;
        for (const drivelink::hwcaps::DefaultInstance &d : board().default_layout) {
            const bool is_loop = d.type_id == defs::kLoopTypeId;
            if (is_loop ? loops++ >= m_config.max_loops : !kept_loops.test(d.loop)) {
                continue;
            }
            if (is_loop) {
                kept_loops.set(d.instance);
            }
            persist::StoredInstance entry{};
            entry.type_id = d.type_id;
            entry.instance = d.instance;
            entry.loop = d.loop;
            std::strncpy(entry.label, d.label, kLabelBytes);
            for (const drivelink::hwcaps::DefaultParam &p : d.params) {
                entry.pairs.push_back(ParamPair{p.id, p.value});
            }
            cfg.instances.push_back(std::move(entry));
        }
    }

    // 3. Validate.
    const size_t n = cfg.instances.size();
    std::vector<std::vector<uint32_t>> values(n);
    std::vector<LayoutEntry> entries(n);
    for (size_t i = 0; i < n; ++i) {
        const persist::StoredInstance &s = cfg.instances[i];
        const ModuleType *type = m_registry.find(s.type_id);
        const defs::TypeDesc *desc = (type != nullptr) ? &type->desc : nullptr;
        if (desc != nullptr) {
            values[i].resize(desc->items.size());
            persist::applyPairs(*desc, s.pairs, values[i].data());
        }
        entries[i] = LayoutEntry{desc, s.type_id, s.instance, s.loop, s.label, values[i].data()};
    }
    std::vector<Status> status(n);
    // Safe mode runs the default limits, but the layout is judged by its own.
    const CoreConfig judged = m_safe_mode ? withSystemSettings(m_config, savedSystemValues(plan, *system.desc)) : m_config;
    (void)validateLayout(entries, validationConfig(judged, *m_checker), status);

    // 4. Records.
    std::vector<detail::InstanceRecord *> records(n, nullptr);
    for (size_t i = 0; i < n; ++i) {
        const Status &st = status[i];
        const LayoutEntry &e = entries[i];
        if (!st.ok() && st.detail != Detail::DependencyMissing) {
            m_layout_invalid = true;
            core_os::reportDiag(diag_codes::core::kLayoutInvalid, 0, instanceArg(e.type_id, e.instance),
                                static_cast<uint32_t>(st.detail));
        }
        if (e.desc == nullptr || st.result == Result::Exists || m_table.find(e.type_id, e.instance) != nullptr) {
            ++m_left_out; // nothing to hold it in
            continue;
        }
        std::unique_ptr<detail::InstanceRecord> record =
            makeRecord(*e.desc, e.type_id, e.instance, e.loop, e.label, e.values);
        if (m_safe_mode) {
            record->state = InstanceState::Offline;
        } else if (st.ok()) {
            record->state = InstanceState::Failed; // until it is created
        } else {
            record->state =
                (st.detail == Detail::DependencyMissing) ? InstanceState::DependencyMissing : InstanceState::Invalid;
        }
        // An entry past the capacity keeps its record too (Invalid), so a SAVE
        // does not drop it. The table has room for the saved layout.
        detail::InstanceRecord *const added = record.get();
        if (!m_table.add(std::move(record))) {
            ++m_left_out;
            continue;
        }
        records[i] = added;
    }
    if (m_safe_mode) {
        return Status::success(); // no instance, and the crash counter stays
    }

    // Establish loop tasks before starting their dependent modules. Their
    // callbacks stay gated until start(), after every tick list is complete.
    for (size_t i = 0; i < n; ++i) {
        if (records[i] && status[i].ok() && records[i]->type_id == defs::kLoopTypeId) {
            createLoop(*records[i]);
        }
    }

    // 5. Create, dependencies first.
    std::vector<bool> include(n, false);
    for (size_t i = 0; i < n; ++i) {
        include[i] = records[i] != nullptr && (status[i].ok() || status[i].detail == Detail::DependencyMissing);
    }
    for (const size_t i : creationOrder(entries, include)) {
        detail::InstanceRecord &record = *records[i];
        if (record.type_id == defs::kLoopTypeId) { continue; }
        const auto *owner = m_table.find(defs::kLoopTypeId, record.loop);
        if (!owner || owner->state != InstanceState::Running) {
            record.state = InstanceState::DependencyMissing;
            core_os::reportDiag(diag_codes::core::kDependencyMissing, 0, instanceArg(record.type_id, record.instance),
                                instanceArg(defs::kLoopTypeId, record.loop));
            continue;
        }
        uint32_t missing = 0;
        bool is_missing = false;
        for (const RefLink &link : refLinks(entries, i)) {
            const detail::InstanceRecord *target = (link.target != kNoEntry) ? records[link.target] : nullptr;
            if (target == nullptr || target->state != InstanceState::Running) {
                is_missing = true;
                missing = link.value & 0xFFFFU;
                break;
            }
        }
        if (is_missing) {
            record.state = InstanceState::DependencyMissing;
            core_os::reportDiag(diag_codes::core::kDependencyMissing, 0, instanceArg(record.type_id, record.instance),
                                missing);
            continue;
        }
        createObject(record);
    }

    // Resolve source consumers before filling tick entries with their fixed
    // source indices. Loop callbacks remain gated throughout boot.
    m_sources.build(m_table);

    // 6. Fill the loops in tick order.
    for (size_t i = 0; i < n; ++i) {
        include[i] = records[i] != nullptr && records[i]->type_id != defs::kLoopTypeId && records[i]->state == InstanceState::Running;
    }
    for (const size_t i : tickOrder(entries, include)) {
        detail::InstanceRecord &record = *records[i];
        (void)loop(record.loop).addInstance(record.object.get(), record.end_tick); // sized for max_instances
        if (record.refuse_pause_armed) { loop(record.loop).refusePauseWhileArmed(); }
        loop(record.loop).addInputs(record);
        if (record.desc->emergency_stop) {
            m_emergency[m_emergency_count++] = record.object.get();
        }
    }

    // 7. Clear the crash counter after a while of normal running.
    (void)m_crash_clear.start(kCrashClearName, m_config.crash_clear_delay_us, &clearCrashCount, nullptr);
    return Status::success();
}

void Core::createLoop(detail::InstanceRecord &record)
{
    createObject(record);
    if (record.state != InstanceState::Running) { return; }
    auto &instance = static_cast<LoopInstance &>(*record.object);
    size_t slot = 0;
    while (slot < m_config.max_loops && m_loops[slot]) { ++slot; }
    if (slot == m_config.max_loops) { record.state = InstanceState::Failed; return; }
    m_owned_loops[slot] = std::make_unique<Loop>(record.instance, record.label, instance.realtime,
        m_config.max_instances, periodUsFromHz(instance.rate), &instance.signals);
    m_loops[slot] = m_owned_loops[slot].get();
    m_loops[slot]->setGroups(&m_groups);
    m_loops[slot]->setSources(&m_sources);
    m_loops[slot]->setCapture(&m_capture);
    m_loops[slot]->setTestgen(&m_testgen);
    m_loops[slot]->setArmState(&m_arm);
    std::snprintf(m_task_names[slot].data(), m_task_names[slot].size(), "core_loop_%u", record.instance);
    int8_t affinity = core_os::kNoAffinity;
    const auto err = loopCoreAffinity(static_cast<uint8_t>(instance.core), affinity)
        ? m_tasks[slot].start(m_task_names[slot].data(), instance.stack, instance.priority, affinity,
            m_loops[slot]->periodUs(), &Loop::taskEntry, m_loops[slot], instance.realtime)
        : static_cast<core_os::Err>(-1);
    if (err != core_os::kOk) {
        record.state = InstanceState::Failed;
        m_loops[slot] = nullptr;
        m_owned_loops[slot].reset();
        core_os::reportDiag(diag_codes::core::kInitFailed, err, kInitStageLoopTask, record.instance);
    }
}

Status Core::start()
{
    if (!m_booted) { return Status::fail(Result::Busy, Detail::NotAtBoot); }
    if (m_started) {
        return m_running ? Status::success() : Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    const auto now = core_os::nowUs();
    for (size_t i = 0; i < m_config.max_loops; ++i) {
        m_heartbeats[i].advanced_us = now;
        if (m_loops[i]) { m_heartbeats[i].value = m_loops[i]->heartbeat(); }
    }
    core_os::setDiagDisarmHandler(this, [](void *ctx, core_os::DiagCode code) {
        auto *self = static_cast<Core *>(ctx);
        const bool watchdog = code.source == diag_codes::core::kWatchdogTimeout.source &&
                              code.code == diag_codes::core::kWatchdogTimeout.code;
        const bool stalled = code.source == diag_codes::core::kLoopStalled.source &&
                             code.code == diag_codes::core::kLoopStalled.code;
        self->m_arm.disarm(watchdog ? DisarmReason::Watchdog : stalled ? DisarmReason::LoopStalled : DisarmReason::Fault, !watchdog);
    });
    m_observing = true;
    if (core_os::diagDisarmsActive()) { m_arm.disarm(DisarmReason::Fault, true); }
    if (!m_safe_mode && m_monitor.start("core_monitor", 10000, [](void *ctx) {
        static_cast<Core *>(ctx)->monitor(core_os::nowUs());
    }, this) != core_os::kOk) {
        core_os::setDiagDisarmHandler(nullptr, nullptr); m_observing = false;
        return Status::fail(Result::Fault, Detail::MonitorUnavailable);
    }
    for (size_t i = 0; i < m_config.max_loops; ++i) {
        if (m_loops[i]) { m_loops[i]->enable(true); }
    }
    m_running = true;
    m_started = true;
    return Status::success();
}

void Core::stop()
{
    m_arm.word.fetch_or(ArmState::kStopping, std::memory_order_acq_rel);
    m_arm.disarm(DisarmReason::Shutdown);
    m_monitor.stop();
    for (size_t i = 0; i < m_emergency_count; ++i) { m_emergency[i]->emergencyStop(); }
    for (size_t i = 0; i < m_config.max_loops; ++i) {
        if (m_loops[i]) { m_loops[i]->enable(false); }
        m_tasks[i].stop();
    }
    for (size_t i = 0; i < m_emergency_count; ++i) { m_emergency[i]->emergencyStop(); }
    m_running = false;
    if (m_observing) { core_os::setDiagDisarmHandler(nullptr, nullptr); m_observing = false; }
}

size_t Core::loopSlot(uint8_t id) const
{
    for (size_t i = 0; i < m_config.max_loops; ++i) {
        if (m_loops[i] && m_loops[i]->id() == id) { return i; }
    }
    return m_config.max_loops;
}

Loop *Core::findLoop(uint8_t id) const
{
    const size_t slot = loopSlot(id);
    return slot < m_config.max_loops ? m_loops[slot] : nullptr;
}

size_t Core::loopCount() const
{
    size_t count = 0;
    for (size_t i = 0; i < m_config.max_loops; ++i) { count += m_loops[i] != nullptr ? 1U : 0U; }
    return count;
}

// -- layout ----------------------------------------------------------------------

Status Core::layoutOpAllowed() const
{
    if (m_ota.transaction()) { return Status::fail(Result::Busy,Detail::OtaActive); }
    if (!m_booted) {
        return Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    if (m_params.armed()) {
        return Status::fail(Result::Armed, Detail::None);
    }
    return Status::success();
}

Status Core::addInstance(uint8_t type_id, uint8_t loop_id, const char *label, uint8_t &instance)
{
    Status st = layoutOpAllowed();
    if (st.ok()) {
        st = m_pending.addInstance(type_id, loop_id, label, instance);
    }
    if (st.ok()) {
        m_params.setNvsDirty(true);
    }
    return st;
}

Status Core::removeInstance(uint8_t type_id, uint8_t instance)
{
    Status st = layoutOpAllowed();
    if (st.ok()) {
        st = m_pending.removeInstance(type_id, instance);
    }
    if (st.ok()) {
        m_params.setNvsDirty(true);
    }
    return st;
}

Status Core::setLabel(uint8_t type_id, uint8_t instance, const char *label)
{
    Status st = layoutOpAllowed();
    if (st.ok()) {
        st = m_pending.setLabel(type_id, instance, label);
    }
    if (st.ok()) {
        m_params.setNvsDirty(true);
    }
    return st;
}

Status Core::discardPending()
{
    const Status st = layoutOpAllowed();
    if (st.ok()) {
        m_pending.discard();
    }
    return st;
}

Status Core::getPending(std::span<const Ref> refs, std::span<uint32_t> values) const
{
    return m_pending.get(refs, values);
}

// -- persistence -----------------------------------------------------------------

Status Core::setName(std::string_view name)
{
    if (m_store == nullptr) { return Status::fail(Result::Busy, Detail::NotAtBoot); }
    if (!drivelink::protocol::validDeviceName(name)) { return Status::fail(Result::InvalidArgument, Detail::BadValue); }
    decltype(m_name) next{};
    if (!name.empty()) { std::memcpy(next.data(), name.data(), name.size()); }
    m_name = next;
    m_params.setNvsDirty(true);
    return Status::success();
}

Status Core::save()
{
    if (m_ota.transaction()) { return Status::fail(Result::Busy,Detail::OtaActive); }
    if (m_store == nullptr) {
        return Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    if (m_params.armed()) {
        return Status::fail(Result::Armed, Detail::None);
    }

    std::vector<persist::StoredInstance> items;
    auto add = [&](uint8_t type_id, uint8_t instance, uint8_t loop_id, const char *label,
                   std::vector<ParamPair> pairs) {
        persist::StoredInstance s{};
        s.type_id = type_id;
        s.instance = instance;
        s.loop = loop_id;
        std::memcpy(s.label, label, std::min(std::strlen(label), kLabelBytes));
        s.pairs = std::move(pairs);
        items.push_back(std::move(s));
    };
    if (m_pending.active()) {
        for (const PendingEntry &e : m_pending.entries()) {
            add(e.type_id, e.instance, e.loop, e.label,
                persist::persistPairs(*e.desc, [&e](size_t k) { return PendingLayout::valueAt(e, k); }));
        }
    } else {
        for (size_t i = 1; i < m_table.size(); ++i) { // 0 is the system
            const detail::InstanceRecord &r = m_table.at(i);
            add(r.type_id, r.instance, r.loop, r.label,
                persist::persistPairs(*r.desc, [&r](size_t k) { return r.shadow[k]; }));
        }
    }
    const detail::InstanceRecord &system = systemRecord();
    std::vector<ParamPair> system_pairs =
        persist::persistPairs(*system.desc, [this](size_t k) { return m_pending.systemValue(k); });
    std::erase_if(system_pairs, [](const ParamPair &p) { return isLinkItem(p.id); }); // they have their own records

    // Newer than anything in NVS, and never in the slot of the complete
    // generation: after an incomplete newer one (a torn earlier SAVE),
    // newest + 1 would land on the complete one's slot.
    uint32_t gen = m_newest_gen + 1U;
    if (m_complete_gen != 0U && (gen & 1U) == (m_complete_gen & 1U)) {
        ++gen;
    }
    Status st = persist::saveConfig(*m_store, gen, items, system_pairs, name());
    if (!st.ok()) {
        // Some blobs of `gen` may be written: the next SAVE goes past it.
        m_newest_gen = gen;
        return st;
    }
    m_newest_gen = gen;
    m_complete_gen = gen;
    // Last, when the configuration that goes with it is committed.
    if (drivelink::hwcaps::usesUartLink(board())) { st = m_link.save(pendingLink()); }
    if (!st.ok()) {
        m_saved_differs = m_pending.active();
        return st;
    }
    m_params.setNvsDirty(false);
    m_saved_differs = m_pending.active();
    return Status::success();
}

Status Core::revert()
{
    if (m_ota.transaction()) { return Status::fail(Result::Busy,Detail::OtaActive); }
    if (m_store == nullptr) {
        return Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    const persist::LoadedConfig cfg = persist::loadConfig(*m_store);
    if (!cfg.complete) {
        return Status::fail(Result::NotFound, Detail::NoSavedConfig);
    }

    // One list per domain: system/live loop params, each actual loop, offline.
    std::vector<std::vector<SetEntry>> lists(static_cast<size_t>(m_config.max_loops) + 2U);
    auto addRecord = [&](const detail::InstanceRecord &r, std::span<const ParamPair> pairs) {
        std::vector<uint32_t> v(r.desc->items.size());
        persist::applyPairs(*r.desc, pairs, v.data());
        size_t list = static_cast<size_t>(m_config.max_loops) + 1U;
        if (r.type_id == defs::kSystemTypeId ||
            (r.type_id == defs::kLoopTypeId && r.state == InstanceState::Running)) {
            list = 0;
        } else if (r.state == InstanceState::Running) {
            list = loopSlot(r.loop) + 1U;
        }
        for (size_t k = 0; k < r.desc->items.size(); ++k) {
            if (revertable(r.desc->items[k])) {
                lists[list].push_back(SetEntry{Ref{r.type_id, r.instance, r.desc->items[k].id}, v[k]});
            }
        }
    };
    addRecord(systemRecord(), cfg.system);
    for (size_t i = 1; i < m_table.size(); ++i) {
        const detail::InstanceRecord &r = m_table.at(i);
        for (const persist::StoredInstance &s : cfg.instances) {
            if (s.type_id == r.type_id && s.instance == r.instance) {
                addRecord(r, s.pairs);
                break;
            }
        }
    }

    std::array<uint32_t, kMaxBatchEntries> applied{};
    for (const std::vector<SetEntry> &list : lists) {
        for (size_t first = 0; first < list.size(); first += kMaxBatchEntries) {
            const size_t count = std::min(kMaxBatchEntries, list.size() - first);
            const Status st = m_params.set(std::span<const SetEntry>(list).subspan(first, count), applied);
            if (!st.ok()) {
                return st;
            }
        }
    }
    m_name = cfg.name;
    if (!m_pending.active()) {
        m_params.setNvsDirty(false);
    }
    return Status::success();
}

Status Core::factoryReset()
{
    if (m_ota.transaction()) { return Status::fail(Result::Busy,Detail::OtaActive); }
    if (m_store == nullptr) {
        return Status::fail(Result::Busy, Detail::NotAtBoot);
    }
    if (m_params.armed()) {
        return Status::fail(Result::Armed, Detail::None);
    }
    Status st = drivelink::hwcaps::usesUartLink(board()) ? m_link.dropSaved() : Status::success();
    if (st.ok()) {
        st = persist::eraseAll(*m_store);
    }
    if (st.ok()) {
        m_newest_gen = 0;
        m_complete_gen = 0;
        m_name.fill(0);
    }
    return st;
}

Status Core::exitSafeMode()
{
    core_os::storeCrashCount(0);
    return Status::success();
}

// -- the link trial ---------------------------------------------------------------

Status Core::linkChangeAllowed(void *ctx)
{
    const auto *self = static_cast<const Core *>(ctx);
    if (!drivelink::hwcaps::usesUartLink(self->board())) {
        return Status::fail(Result::InvalidArgument, Detail::UartSettingsUnavailable);
    }
    if (self->m_link.trialActive()) {
        return Status::fail(Result::Busy, Detail::LinkTrialActive);
    }
    if (self->m_ota.pending()) {
        return Status::fail(Result::Busy, Detail::OtaPendingConfirm);
    }
    return Status::success();
}

LinkSettings Core::pendingLink() const
{
    const defs::TypeDesc &type = *systemRecord().desc;
    std::vector<uint32_t> values(type.items.size());
    for (size_t i = 0; i < values.size(); ++i) {
        values[i] = m_pending.systemValue(i);
    }
    return linkFrom(type, values);
}

bool Core::linkChangePending() const
{
    return drivelink::hwcaps::usesUartLink(board()) && !m_link.trialActive() &&
           (m_link.saved() || !(pendingLink() == m_link.confirmed()));
}

Status Core::confirmLink(int64_t now_us)
{
    if (!drivelink::hwcaps::usesUartLink(board())) {
        return Status::fail(Result::InvalidArgument, Detail::UartSettingsUnavailable);
    }
    const Status st = m_link.confirm(now_us);
    if (st.ok()) {
        m_pending.setSavedLink(m_link.next());
    }
    return st;
}

bool Core::serviceLink(int64_t now_us)
{
    switch (m_link.service(now_us)) {
        case LinkService::Event::Expired:
            m_arm.disarm(DisarmReason::Shutdown);
            core_os::reportDiag(diag_codes::core::kLinkReverted, 0, m_link.running().diagArg(), kLinkRevertTimeout);
            return false;
        case LinkService::Event::Reboot: return true;
        case LinkService::Event::None: break;
    }
    return false;
}

// -- state -----------------------------------------------------------------------

size_t Core::instanceCount() const
{
    size_t n = 0;
    for (size_t i = 1; i < m_table.size(); ++i) {
        n += (m_table.at(i).state == InstanceState::Running) ? 1U : 0U;
    }
    return n;
}

size_t Core::instancesFailed() const
{
    size_t n = m_left_out;
    for (size_t i = 1; i < m_table.size(); ++i) {
        const InstanceState s = m_table.at(i).state;
        n += (s == InstanceState::Failed || s == InstanceState::Invalid || s == InstanceState::DependencyMissing) ? 1U
                                                                                                                    : 0U;
    }
    return n;
}

uint32_t Core::loopStackHighWater(uint8_t id) const
{
    const size_t slot = loopSlot(id);
    return slot < m_config.max_loops ? m_tasks[slot].stackHighWaterMark() : 0U;
}

drivelink::protocol::TaskPlacement Core::loopPlacement(uint8_t id) const
{
    const size_t slot = loopSlot(id);
    return slot < m_config.max_loops ? m_tasks[slot].placement() : drivelink::protocol::TaskPlacement{};
}

bool Core::applySystemParam(void *ctx, const Ref &ref, uint32_t bits)
{
    auto *self = static_cast<Core *>(ctx);
    if (ref.type == defs::kSystemTypeId && ref.id == sys::kWatchdogMs) {
        self->m_watchdog_us.store(bits * 1000U, std::memory_order_relaxed); return true;
    }
    if (ref.type == defs::kSystemTypeId) {
        switch (ref.id) {
            case sys::kDiagCounterPeriodMs: core_os::setDiagTiming(core_os::DiagTiming::CounterPeriodMs, bits); break;
            case sys::kDiagPollMs: core_os::setDiagTiming(core_os::DiagTiming::PollMs, bits); break;
            case sys::kDiagStackLogS: core_os::setDiagTiming(core_os::DiagTiming::StackLogS, bits); break;
            default: break;
        }
        return true;
    }
    if (ref.type != defs::kLoopTypeId || ref.id != defs::loop::kRateHz) { return true; }
    const size_t slot = self->loopSlot(ref.instance);
    if (slot == self->m_config.max_loops) { return true; } // offline configuration
    const uint32_t period = periodUsFromHz(bits);
    const auto err = self->m_tasks[slot].setPeriod(period);
    if (err != core_os::kOk) {
        core_os::reportDiag(diag_codes::core::kTimerRestartFailed, err, ref.instance, period);
        return false;
    }
    self->m_loops[slot]->setPeriodUs(period);
    return true;
}

Status Core::runAction(Ref ref, const ActionArgs &args, ActionOut &out)
{
    auto *record = m_table.find(ref.type, ref.instance);
    if (!record || !record->object) { return Status::fail(Result::NotFound, Detail::UnknownRef); }
    const auto *item = defs::findItem(*record->desc, ref.id);
    if (!item) { return Status::fail(Result::NotFound, Detail::UnknownRef); }
    if (item->kind != defs::ItemKind::Action) { return Status::fail(Result::InvalidArgument, Detail::WrongKind); }
    if (item->runs_in == defs::ActionPlacement::Paused && findLoop(record->loop) && findLoop(record->loop)->refusesPauseWhileArmed() && m_params.armed()) {
        return Status::fail(Result::Armed, Detail::LockedWhileArmed);
    }
    if (args.blob.size() > kActionBlobBytes ||
        (!args.blob.empty() && item->blob != defs::BlobDir::In && item->blob != defs::BlobDir::Both)) {
        return Status::fail(Result::InvalidArgument, Detail::BadValue);
    }
    for (size_t i = 0; i < args.values.size(); ++i) {
        if (i >= item->args.size()) {
            if (args.values[i]) { return Status::fail(Result::InvalidArgument, Detail::BadValue); }
            continue;
        }
        defs::ItemDesc arg{}; arg.type = item->args[i].type;
        const auto check = checkValue(arg,args.values[i]);
        if (!check.ok) { return Status::fail(Result::InvalidArgument, check.detail, static_cast<uint16_t>(i)); }
    }
    if (!m_running || !findLoop(record->loop)) { return Status::fail(Result::Busy, Detail::NotAtBoot); }
    auto &slot = loop(record->loop).actionSlot();
    if (slot.state.load(std::memory_order_acquire) != ActionState::Empty) {
        return Status::fail(Result::Busy, Detail::StagingBusy);
    }
    slot.completed.clear(); slot.target = record->object.get(); slot.id = ref.id;
    slot.paused = item->runs_in == defs::ActionPlacement::Paused;
    slot.values = args.values; slot.blob_size = args.blob.size(); slot.out = {};
    std::copy(args.blob.begin(),args.blob.end(),slot.blob.begin());
    slot.state.store(ActionState::Ready,std::memory_order_release);
    const auto deadline=core_os::nowUs()+ParamService::stagingTimeoutUs(loop(record->loop).periodUs());
    while(slot.state.load(std::memory_order_acquire)==ActionState::Ready) {
        const auto remaining=deadline-core_os::nowUs();
        if(remaining<=0) {
            ActionState expected=ActionState::Ready;
            if(slot.state.compare_exchange_strong(expected,ActionState::Empty,std::memory_order_acq_rel)) {
                return Status::fail(Result::Busy,Detail::Withdrawn);
            }
            break;
        }
        slot.completed.wait(static_cast<uint32_t>(remaining));
    }
    // Once claimed, the action cannot be reported as unapplied. Bounded loop
    // actions finish before signalling; paused actions run here after the ack.
    while (slot.state.load(std::memory_order_acquire) == ActionState::Running) { slot.completed.wait(1000); }
    if (slot.state.load(std::memory_order_acquire) == ActionState::Paused) {
        slot.status = record->object->runAction(ref.id,args,slot.out);
    }
    Status status = slot.status;
    if (slot.out.blob_size > kActionBlobBytes ||
        (slot.out.blob_size && item->blob != defs::BlobDir::Out && item->blob != defs::BlobDir::Both)) {
        status = Status::fail(Result::Fault,Detail::BadValue);
    }
    if (status.ok() && slot.out.param_count) {
        if (slot.state.load(std::memory_order_acquire) != ActionState::Paused ||
            slot.out.param_count > kActionParamUpdates) {
            status = Status::fail(Result::Fault, Detail::BadValue);
        } else {
            status = m_params.applyPaused(*record, {slot.out.params.data(), slot.out.param_count});
        }
    }
    out = slot.out;
    slot.state.store(ActionState::Empty,std::memory_order_release);
    return status;
}

} // namespace core

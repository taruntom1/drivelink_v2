#pragma once

#include <vector>
#include "core/sampled.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

#include "core/module_type.hpp"
#include "core/status.hpp"
#include "core/value.hpp"
#include "core/action.hpp"
#include "drivelink/protocol/defs.hpp"

namespace core {

/// The label of an instance: at most this many characters.
inline constexpr size_t kLabelBytes = 16;

/// The loop id of the system instance, which runs in no loop.
inline constexpr uint8_t kNoLoop = 0xFF;

/// Stages of `core.InstanceStartFailed` (arg1) that the core sets itself. An
/// instance's own stages, passed to `InstanceContext::fail()`, are below
/// 0x100. Part of the diag contract (protocol/defs/diag_codes.yaml): never
/// renumber.
inline constexpr uint32_t kStartStageCreate = 0x100;  ///< create() returned nullptr
inline constexpr uint32_t kStartStageNoStage = 0x101; ///< start() returned false without fail()
inline constexpr uint32_t kStartStageBind = 0x102;    ///< a bind call was rejected
inline constexpr uint32_t kStartStageUnbound = 0x103; ///< a param, signal or input was left unbound

/// What a loop tick passes to `Instance::tick()`.
struct TickContext {
    int64_t now_us;   ///< core_os::nowUs() at the start of the tick
    float dt_s;       ///< elapsed × period, in seconds
    uint32_t elapsed; ///< periods since the previous tick (1 when on time)
    uint32_t period_us = 0;         ///< the configured period
    uint32_t before_end_us = 0;     ///< run time before endTick(); set only for endTick()
};

/// A param's change hook: `fn(instance, id)`. It runs in the loop, after the
/// whole staged batch has been copied in, so it sees every new value. It must
/// be bounded and must not allocate or block (the real-time rules).
using OnChange = void (*)(void *instance, uint16_t id);

class InstanceContext;

/// The state of a configured instance (a record). Every layout entry the
/// core can hold has a record, running or not; one that isn't running has no
/// object, keeps its shadow (the values loaded from NVS) and takes param
/// writes into the shadow ("offline").
enum class InstanceState : uint8_t {
    Running,           ///< created and started; it ticks in its loop
    Failed,            ///< create() or start() failed (core.InstanceStartFailed)
    Invalid,           ///< the entry failed layout validation at boot (core.LayoutInvalid)
    DependencyMissing, ///< an instance it is wired to is not running (core.DependencyMissing)
    Offline,           ///< safe mode: nothing was created
};

/// A module instance. The core creates it at boot through its
/// `ModuleType::create`, calls `start()` once, and then `tick()`s it in its
/// loop.
class Instance {
public:
    virtual ~Instance() = default;

    /// Boot: bind every live param, signal and input to storage through `ctx`
    /// (the core checks it), read structural params with `ctx.param()`, and
    /// acquire hardware. On failure call `ctx.fail(stage, err)` and return
    /// false; the core reports `core.InstanceStartFailed` and leaves the
    /// instance out.
    virtual bool start(InstanceContext &ctx) = 0;

    /// One loop tick, in the instance's loop. In `control` the real-time
    /// rules apply.
    virtual void tick(const TickContext &t) = 0;

    virtual Status runAction(uint16_t id, const ActionArgs &in, ActionOut &out)
    { return Status::fail(Result::InvalidArgument, Detail::Unsupported); }
    // On the owning loop, after inputs are reset. Both hooks are bounded,
    // nonblocking and allocation-free. emergencyStop may run concurrently
    // with tick/onArmTransition on esp_timer's task: use atomic state or a
    // hardware force, never touch ordinary loop-owned storage from it.
    virtual void onArmTransition(bool armed) { (void)armed; }
    virtual void emergencyStop() {}
    /// The end-of-tick hook, for an instance that opted in at start with
    /// `InstanceContext::wantEndTick()`. It runs in the owning loop after
    /// every instance of the loop has ticked (in tick order, with the same
    /// `t`) and before the loop latches its groups; never on a paused tick.
    /// The real-time rules apply as for tick().
    virtual void endTick(const TickContext &t) { (void)t; }
    /// Optional C++ interfaces, queried once at startup. IDs are local API
    /// contracts, not wire values. Unknown IDs return nullptr; no RTTI.
    virtual void *queryInterface(uint32_t id) { (void)id; return nullptr; }
};

namespace detail {

/// One bound item: the storage the core copies values into (params, inputs)
/// or reads from (signals).
struct Binding {
    void *ptr = nullptr;
    OnChange hook = nullptr;
    bool bound = false;
    int64_t *receipt_us = nullptr; // owning loop only; value-bearing commands
    // Owning loop only. Testgen's gate survives target changes until a fresh
    // command or an arm transition; RX/config never access these fields.
    bool testgen_active = false;
    int64_t command_after_us = 0;
};

class InstanceTable;

/// The core's record of one configured instance. Allocated at boot.
struct InstanceRecord {
    const defs::TypeDesc *desc = nullptr;
    uint8_t type_id = 0;
    uint8_t instance = 0;
    uint8_t loop = kNoLoop;
    char label[kLabelBytes + 1] = {};
    InstanceState state = InstanceState::Running;
    /// Set by `InstanceContext::wantEndTick()`: the loop calls endTick().
    bool end_tick = false;
    /// Set by `InstanceContext::refusePauseWhileArmed()`: while armed, the
    /// core refuses paused actions on this instance's loop.
    bool refuse_pause_armed = false;
    /// Null unless `state` is Running.
    std::unique_ptr<Instance> object;
    /// One per item of `desc`, by index.
    std::unique_ptr<Binding[]> bindings;
    /// The value bits of each param, by item index (0 for other kinds): what
    /// the config task last applied, or the boot value. The loop never
    /// touches it.
    std::unique_ptr<uint32_t[]> shadow;
    struct SourceBinding {
        size_t param_index;
        defs::ValueType type;
        void *value;
        uint32_t *age;
        bool *valid;
        bool *fresh;
    };
    std::vector<SourceBinding> sources; // bound once at boot

    /// Index of item `id` in `desc->items`, or `kNoItem`.
    size_t itemIndex(uint16_t id) const;
};

inline constexpr size_t kNoItem = static_cast<size_t>(-1);

} // namespace detail

/// What an instance gets in `start()`: binds, boot values and its wiring.
///
/// Each bind is checked against the descriptor: the id exists, it is of the
/// right kind, the C++ type matches the value type, and it is not bound yet.
/// A rejected bind returns false, and the instance fails to start even if it
/// ignores that. After `start()` every live param, signal and input must be
/// bound. `bindParam` writes the param's boot value into the storage.
class InstanceContext {
public:
    template <typename T> bool bindSource(uint16_t id, Sampled<T> *storage)
    {
        return bindSourceStorage(id, valueTypeOf<T>(), storage ? &storage->value : nullptr,
            storage ? &storage->age_us : nullptr, storage ? &storage->valid : nullptr,
            storage ? &storage->fresh : nullptr);
    }
    /// `table` resolves `ref()`; without it every ref reads as unwired.
    explicit InstanceContext(detail::InstanceRecord &record, const detail::InstanceTable *table = nullptr)
        : m_record(record), m_table(table)
    {
    }

    InstanceContext(const InstanceContext &) = delete;
    InstanceContext &operator=(const InstanceContext &) = delete;

    /// Bind param `id` to `storage`. `on_change` (optional) runs in the loop
    /// after a staged batch that changed it has been copied in.
    template <typename T> bool bindParam(uint16_t id, T *storage, OnChange on_change = nullptr)
    {
        return bind(id, defs::ItemKind::Param, valueTypeOf<T>(), storage, on_change);
    }

    /// Bind signal `id` to `storage`, which the instance updates in its tick.
    template <typename T> bool bindSignal(uint16_t id, const T *storage)
    {
        return bind(id, defs::ItemKind::Signal, valueTypeOf<T>(), const_cast<T *>(storage), nullptr);
    }

    /// Bind input `id` to `storage`, which command groups write (F4a).
    template <typename T> bool bindInput(uint16_t id, T *storage, int64_t *receipt_us = nullptr)
    {
        if (!bind(id, defs::ItemKind::Input, valueTypeOf<T>(), storage, nullptr)) { return false; }
        m_record.bindings[m_record.itemIndex(id)].receipt_us = receipt_us;
        if (receipt_us) { *receipt_us = 0; }
        return true;
    }

    /// The boot value bits of param `id` (for structural params), or 0 if
    /// `id` is not a param.
    uint32_t param(uint16_t id) const;

    /// The instance that wiring param `id` (a `ref` param) points at, or
    /// nullptr when it is unwired (0) or `id` is not a wiring param. The core
    /// creates dependencies first, so a wired instance exists and is running
    /// (an instance whose dependency is missing is never created). The
    /// pointer stays valid while the core lives; the module casts it to the
    /// type it expects for the ref's category.
    Instance *ref(uint16_t id) const;

    /// Opt in to `Instance::endTick()`. Start only.
    void wantEndTick() { m_record.end_tick = true; }

    /// While armed, refuse every paused action on this instance's loop, as
    /// the core does on a real-time loop: a pause would stop something the
    /// instance must run every tick (an aux link's frames). Start only; it
    /// takes effect only if the instance starts.
    void refusePauseWhileArmed() { m_record.refuse_pause_armed = true; }

    /// Record why `start()` failed. A module's `InitFailed` receives stage
    /// in arg0 and detail in arg1. The core fallback reports stage in arg1.
    /// Module stages are below 0x100. The first call wins.
    void fail(uint32_t stage, int32_t err, uint32_t detail = 0);

    uint8_t typeId() const { return m_record.type_id; }
    uint8_t instanceId() const { return m_record.instance; }
    uint8_t loop() const { return m_record.loop; }
    const char *label() const { return m_record.label; }

    // For the core.
    bool failed() const { return m_failed; }
    uint32_t failStage() const { return m_fail_stage; }
    int32_t failErr() const { return m_fail_err; }
    uint32_t failDetail() const { return m_fail_detail; }
    /// The first rejected bind, or None.
    Detail bindError() const { return m_bind_error; }

private:
    bool bindSourceStorage(uint16_t id, defs::ValueType type, void *value, uint32_t *age, bool *valid, bool *fresh);
    bool bind(uint16_t id, defs::ItemKind kind, defs::ValueType type, void *storage, OnChange hook);

    detail::InstanceRecord &m_record;
    const detail::InstanceTable *m_table;
    bool m_failed = false;
    uint32_t m_fail_stage = 0;
    int32_t m_fail_err = 0;
    uint32_t m_fail_detail = 0;
    Detail m_bind_error = Detail::None;
};

} // namespace core

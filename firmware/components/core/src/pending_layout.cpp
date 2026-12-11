// The pending layout (core/pending_layout.hpp). Config task side; configure
// operations, so it allocates freely.

#include "core/pending_layout.hpp"

#include <cstring>
#include <utility>

#include "core/ram_estimate.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"

namespace core {

namespace {

constexpr uint8_t kMaxInstanceId = 0xFE; // 0xFF stays free (an "unparsed" marker on the wire)

uint16_t key(uint8_t type_id, uint8_t instance)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(type_id) << 8U) | instance);
}

size_t itemIndex(const defs::TypeDesc &desc, uint16_t id)
{
    for (size_t i = 0; i < desc.items.size(); ++i) {
        if (desc.items[i].id == id) {
            return i;
        }
    }
    return detail::kNoItem;
}

/// True if `label` fits (at most kLabelBytes characters). Emptiness and
/// uniqueness are validation's.
bool labelFits(const char *label)
{
    if (label == nullptr) {
        return false;
    }
    size_t n = 0;
    while (label[n] != '\0') {
        if (++n > kLabelBytes) {
            return false;
        }
    }
    return true;
}

void copyLabel(char (&dst)[kLabelBytes + 1], const char *src)
{
    size_t n = 0;
    while (n < kLabelBytes && src[n] != '\0') {
        dst[n] = src[n];
        ++n;
    }
    dst[n] = '\0';
}

/// The system's key: a SET refusal with it names the batch's system entry.
constexpr uint16_t kSystemKey = 0;
static_assert(drivelink::protocol::defs::kSystemTypeId == 0);

std::vector<LayoutEntry> viewOf(const std::vector<PendingEntry> &entries)
{
    std::vector<LayoutEntry> view;
    view.reserve(entries.size());
    for (const PendingEntry &e : entries) {
        view.push_back(LayoutEntry{e.desc, e.type_id, e.instance, e.loop, e.label, e.values.data()});
    }
    return view;
}

} // namespace

PendingLayout::PendingLayout(const Registry &registry, detail::InstanceTable &table, const CoreConfig &config,
                             drivelink::hwcaps::LayoutChecker &checker)
    : m_registry(registry), m_table(table), m_config(config), m_checker(checker)
{
}

void PendingLayout::setSavedSystem(std::span<const uint32_t> values)
{
    m_saved_system.assign(values.begin(), values.end());
}

void PendingLayout::setSavedLink(const LinkSettings &link)
{
    const defs::TypeDesc &type = *m_table.at(0).desc;
    linkInto(type, link, m_saved_system);
    linkInto(type, link, m_system); // empty while inactive
}

uint32_t PendingLayout::systemValue(size_t index) const
{
    const detail::InstanceRecord &system = m_table.at(0);
    if (!defs::hasFlag(system.desc->items[index], defs::ItemFlag::RebootRequired)) {
        return system.shadow[index];
    }
    return m_active ? m_system[index] : m_saved_system[index];
}

ValidationConfig PendingLayout::limits(const std::vector<uint32_t> &system) const
{
    return validationConfig(configFor(system), m_checker);
}

CoreConfig PendingLayout::configFor(const std::vector<uint32_t> &system) const
{
    return withSystemSettings(m_config, system);
}

bool PendingLayout::ensureCopy()
{
    if (m_active) {
        return false;
    }
    m_system = m_saved_system;
    m_entries.clear();
    m_entries.reserve(m_table.size());
    for (size_t i = 0; i < m_table.size(); ++i) {
        detail::InstanceRecord &r = m_table.at(i);
        if (r.type_id == drivelink::protocol::defs::kSystemTypeId) {
            continue;
        }
        PendingEntry e{};
        e.desc = r.desc;
        e.type_id = r.type_id;
        e.instance = r.instance;
        e.loop = r.loop;
        copyLabel(e.label, r.label);
        e.origin = &r;
        e.values.assign(r.shadow.get(), r.shadow.get() + r.desc->items.size());
        m_entries.push_back(std::move(e));
    }
    return true;
}

PendingEntry *PendingLayout::find(uint8_t type_id, uint8_t instance)
{
    for (PendingEntry &e : m_entries) {
        if (e.type_id == type_id && e.instance == instance) {
            return &e;
        }
    }
    return nullptr;
}

const PendingEntry *PendingLayout::findAdded(uint8_t type_id, uint8_t instance) const
{
    for (const PendingEntry &e : m_entries) {
        if (e.type_id == type_id && e.instance == instance) {
            return (e.origin == nullptr) ? &e : nullptr;
        }
    }
    return nullptr;
}

std::vector<LayoutEntry> PendingLayout::view() const
{
    return viewOf(m_entries);
}

Status PendingLayout::check(const std::vector<PendingEntry> &before, const std::vector<uint32_t> &before_system,
                            std::span<const uint16_t> touched) const
{
    const ValidationConfig now = limits(m_system);
    const ValidationConfig was_limits = limits(before_system);
    Status st = checkCounts(before, was_limits, now);
    if (st.ok()) {
        st = checkLink(before_system);
    }
    if (!st.ok()) {
        return st;
    }
    const std::vector<LayoutEntry> after_view = view();
    const std::vector<LayoutEntry> before_view = viewOf(before);
    std::vector<Status> after(after_view.size());
    if (validateLayout(after_view, now, after) != 0U) {
        std::vector<Status> was(before_view.size());
        (void)validateLayout(before_view, was_limits, was);
        for (size_t i = 0; i < after.size(); ++i) {
            if (after[i].ok()) {
                continue;
            }
            const LayoutEntry &e = after_view[i];
            bool is_touched = false;
            for (const uint16_t k : touched) {
                is_touched = is_touched || (k == key(e.type_id, e.instance));
            }
            const size_t j = findEntry(before_view, e.type_id, e.instance);
            const bool passed_before = (j != kNoEntry) && was[j].ok();
            if (!is_touched && !passed_before) {
                continue;
            }
            // Name the cause, not an entry that only depends on it.
            if (st.ok() || (st.detail == Detail::DependencyMissing && after[i].detail != Detail::DependencyMissing)) {
                st = after[i];
                st.index = key(e.type_id, e.instance); // the caller turns it into its own index
            }
        }
        if (!st.ok()) {
            return st;
        }
    }

    const CoreConfig config = configFor(m_system);
    const size_t need = estimateRam(config, after_view, &m_registry);
    if (need > ramLimit(config) && need > estimateRam(configFor(before_system), before_view, &m_registry)) {
        return Status::fail(Result::NoMemory, Detail::NotEnoughMemory, kSystemKey);
    }
    return Status::success();
}

Status PendingLayout::checkCounts(const std::vector<PendingEntry> &before, const ValidationConfig &was,
                                  const ValidationConfig &now) const
{
    // Counted, not left to the validator: an entry that is invalid for another
    // reason must not slip past a lowered limit either.
    const auto loops = [](const std::vector<PendingEntry> &entries) {
        size_t n = 0;
        for (const PendingEntry &e : entries) {
            n += (e.type_id == defs::kLoopTypeId) ? 1U : 0U;
        }
        return n;
    };
    const auto over = [](size_t used, size_t limit, size_t used_before, size_t limit_before) {
        return used > limit && (used > used_before || limit < limit_before);
    };
    const size_t loops_now = loops(m_entries);
    const size_t loops_was = loops(before);
    if (over(loops_now, now.max_loops, loops_was, was.max_loops) ||
        over(m_entries.size() - loops_now, now.max_instances, before.size() - loops_was, was.max_instances)) {
        return Status::fail(Result::NoMemory, Detail::Capacity, kSystemKey);
    }
    return Status::success();
}

Status PendingLayout::checkLink(const std::vector<uint32_t> &before_system) const
{
    const defs::TypeDesc &type = *m_table.at(0).desc;
    const LinkSettings now = linkFrom(type, m_system);
    if (now == linkFrom(type, before_system)) {
        return Status::success();
    }
    if (now.tx_pin == now.rx_pin) {
        return Status::fail(Result::InvalidArgument, Detail::GpioConflict, kSystemKey);
    }
    if (!linkValid(now, *m_config.board)) {
        return Status::fail(Result::InvalidArgument, Detail::GpioNotAllowed, kSystemKey);
    }
    for (const PendingEntry &e : m_entries) {
        for (size_t i = 0; i < e.desc->items.size(); ++i) {
            if (defs::hasFlag(e.desc->items[i], defs::ItemFlag::Gpio) &&
                (e.values[i] == now.tx_pin || e.values[i] == now.rx_pin)) {
                return Status::fail(Result::InvalidArgument, Detail::GpioConflict, kSystemKey);
            }
        }
    }
    return Status::success();
}

template <typename Op> Status PendingLayout::run(Op op)
{
    const bool created = ensureCopy();
    std::vector<PendingEntry> before = m_entries;
    std::vector<uint32_t> before_system = m_system;
    std::vector<uint16_t> touched;
    Status st = op(touched);
    if (st.ok()) {
        st = check(before, before_system, touched);
    }
    if (!st.ok()) {
        m_entries = std::move(before);
        m_system = std::move(before_system);
        if (created) {
            discard(); // still inactive
        }
        return st;
    }
    m_active = true;
    return st;
}

Status PendingLayout::addInstance(uint8_t type_id, uint8_t loop, const char *label, uint8_t &instance)
{
    const ModuleType *type = m_registry.find(type_id);
    if (type == nullptr) {
        return Status::fail(Result::NotFound, Detail::UnknownType);
    }
    if (!labelFits(label)) {
        return Status::fail(Result::InvalidArgument, Detail::BadLabel);
    }
    uint8_t chosen = 0;
    Status st = run([&](std::vector<uint16_t> &touched) {
        if (type_id != defs::kLoopTypeId && loop == kNoLoop) {
            bool found_loop = false;
            uint8_t lowest = kNoLoop;
            for (const auto &candidate : m_entries) {
                if (candidate.type_id != defs::kLoopTypeId) { continue; }
                const size_t flag = itemIndex(*candidate.desc, defs::loop::kRealtime);
                const bool realtime = valueAt(candidate, flag) != 0;
                if (candidate.instance < lowest && defs::runsIn(type->desc,
                        realtime ? defs::LoopClass::Realtime : defs::LoopClass::NonRealtime)) {
                    lowest = candidate.instance; found_loop = true;
                }
            }
            if (!found_loop) { return Status::fail(Result::InvalidArgument, Detail::LoopMismatch); }
            loop = lowest;
        }
        bool found = false;
        for (unsigned id = 0; id <= kMaxInstanceId && !found; ++id) {
            if (find(type_id, static_cast<uint8_t>(id)) == nullptr) {
                chosen = static_cast<uint8_t>(id);
                found = true;
            }
        }
        if (!found) {
            return Status::fail(Result::NoMemory, Detail::Capacity);
        }
        PendingEntry e{};
        e.desc = &type->desc;
        e.type_id = type_id;
        e.instance = chosen;
        e.loop = loop;
        copyLabel(e.label, label);
        e.origin = nullptr;
        e.values.resize(type->desc.items.size());
        for (size_t i = 0; i < type->desc.items.size(); ++i) {
            const defs::ItemDesc &item = type->desc.items[i];
            e.values[i] = (item.kind == defs::ItemKind::Param) ? item.default_bits : 0U;
        }
        m_entries.push_back(std::move(e));
        touched.push_back(key(type_id, chosen));
        return Status::success();
    });
    if (!st.ok()) {
        st.index = 0;
        return st;
    }
    instance = chosen;
    return st;
}

Status PendingLayout::removeInstance(uint8_t type_id, uint8_t instance)
{
    Status st = run([&](std::vector<uint16_t> &touched) {
        (void)touched;
        PendingEntry *e = find(type_id, instance);
        if (e == nullptr) {
            return Status::fail(Result::NotFound, Detail::UnknownRef);
        }
        const auto index = static_cast<size_t>(e - m_entries.data());
        const std::vector<LayoutEntry> v = view();
        for (size_t j = 0; j < v.size(); ++j) {
            if (j == index) {
                continue;
            }
            if (type_id == defs::kLoopTypeId && v[j].type_id != defs::kLoopTypeId && v[j].loop == instance) {
                return Status::fail(Result::InvalidArgument, Detail::Referenced);
            }
            for (const RefLink &link : refLinks(v, j)) {
                if (link.target == index) {
                    return Status::fail(Result::InvalidArgument, Detail::Referenced);
                }
            }
            for (const auto &link : sourceLinks(v, j)) {
                if (link.target == index) { return Status::fail(Result::InvalidArgument, Detail::Referenced); }
            }
        }
        m_entries.erase(m_entries.begin() + static_cast<std::ptrdiff_t>(index));
        return Status::success();
    });
    st.index = 0;
    return st;
}

Status PendingLayout::setLabel(uint8_t type_id, uint8_t instance, const char *label)
{
    if (!labelFits(label)) {
        return Status::fail(Result::InvalidArgument, Detail::BadLabel);
    }
    Status st = run([&](std::vector<uint16_t> &touched) {
        PendingEntry *e = find(type_id, instance);
        if (e == nullptr) {
            return Status::fail(Result::NotFound, Detail::UnknownRef);
        }
        copyLabel(e->label, label);
        touched.push_back(key(type_id, instance));
        return Status::success();
    });
    st.index = 0;
    return st;
}

void PendingLayout::discard()
{
    m_active = false;
    m_entries.clear();
    m_system.clear();
}

Status PendingLayout::setValues(std::span<const SetEntry> entries, std::span<const uint32_t> applied)
{
    for (size_t k = 0; k < entries.size() && m_link_gate != nullptr; ++k) {
        if (entries[k].ref.type == drivelink::protocol::defs::kSystemTypeId && isLinkItem(entries[k].ref.id)) {
            Status gate = m_link_gate(m_link_gate_ctx);
            if (!gate.ok()) {
                gate.index = static_cast<uint16_t>(k);
                return gate;
            }
        }
    }
    Status st = run([&](std::vector<uint16_t> &touched) {
        for (size_t k = 0; k < entries.size(); ++k) {
            const Ref &r = entries[k].ref;
            if (r.type == drivelink::protocol::defs::kSystemTypeId) {
                const detail::InstanceRecord *system = m_table.find(r.type, r.instance);
                const size_t item = (system != nullptr) ? itemIndex(*system->desc, r.id) : detail::kNoItem;
                if (item == detail::kNoItem) {
                    return Status::fail(Result::InvalidArgument, Detail::UnknownRef, static_cast<uint16_t>(k));
                }
                m_system[item] = applied[k];
                continue;
            }
            PendingEntry *e = find(r.type, r.instance);
            const size_t index = (e != nullptr) ? itemIndex(*e->desc, r.id) : detail::kNoItem;
            if (index == detail::kNoItem) {
                return Status::fail(Result::InvalidArgument, Detail::UnknownRef, static_cast<uint16_t>(k));
            }
            e->values[index] = applied[k];
            touched.push_back(key(r.type, r.instance));
        }
        return Status::success();
    });
    if (!st.ok() && st.detail != Detail::UnknownRef) {
        // check() put the failing entry's (type, inst) in index: name the
        // first batch entry that wrote to it (0 if none did).
        const uint16_t failing = st.index;
        st.index = 0;
        for (size_t k = 0; k < entries.size(); ++k) {
            if (key(entries[k].ref.type, entries[k].ref.instance) == failing) {
                st.index = static_cast<uint16_t>(k);
                break;
            }
        }
    }
    return st;
}

uint32_t PendingLayout::valueAt(const PendingEntry &entry, size_t index)
{
    const defs::ItemDesc &item = entry.desc->items[index];
    if (entry.origin != nullptr && !defs::hasFlag(item, defs::ItemFlag::RebootRequired)) {
        return entry.origin->shadow[index];
    }
    return entry.values[index];
}

Status PendingLayout::get(std::span<const Ref> refs, std::span<uint32_t> values) const
{
    if (values.size() < refs.size()) {
        return Status::fail(Result::InvalidArgument, Detail::BufferTooSmall);
    }
    for (size_t i = 0; i < refs.size(); ++i) {
        const auto index = static_cast<uint16_t>(i);
        const Ref &r = refs[i];
        const PendingEntry *pe = nullptr;
        const detail::InstanceRecord *rec = nullptr;
        if (m_active && r.type != drivelink::protocol::defs::kSystemTypeId) {
            for (const PendingEntry &e : m_entries) {
                if (e.type_id == r.type && e.instance == r.instance) {
                    pe = &e;
                    break;
                }
            }
        } else {
            rec = m_table.find(r.type, r.instance);
        }
        const defs::TypeDesc *desc = (pe != nullptr) ? pe->desc : ((rec != nullptr) ? rec->desc : nullptr);
        const size_t item = (desc != nullptr) ? itemIndex(*desc, r.id) : detail::kNoItem;
        if (item == detail::kNoItem) {
            return Status::fail(Result::InvalidArgument, Detail::UnknownRef, index);
        }
        if (desc->items[item].kind != defs::ItemKind::Param) {
            return Status::fail(Result::InvalidArgument, Detail::WrongKind, index);
        }
        if (pe != nullptr) {
            values[i] = valueAt(*pe, item);
        } else {
            values[i] = (rec->type_id == drivelink::protocol::defs::kSystemTypeId) ? systemValue(item)
                                                                                    : rec->shadow[item];
        }
    }
    return Status::success();
}

} // namespace core

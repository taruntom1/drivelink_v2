#pragma once

/// The `link.aux` module type: one aux controller on a bus (README.md).

#include <atomic>
#include <cstdint>
#include <memory>

#include "core/module_type.hpp"
#include "mod_aux_link/engine.hpp"

namespace mod_aux_link {

/// `Instance::queryInterface` id of `Node`. A local API contract, not a wire value.
inline constexpr uint32_t kNodeInterface = 0x4158CE01;

/// What an aux instance wired to a `link.aux` node gets through its `node`
/// ref: the node's engine, for its channel (`addChannel` in its start), its
/// command slots and its readings. The node and the aux instances share a
/// loop (refs must), so readings are read in that loop; the command slots
/// are atomic.
class Node {
public:
    virtual AuxLinkEngine &engine() = 0;
    /// True until the node is destroyed. The core destroys instances in
    /// layout order, so a node goes before the aux instances that use it; an
    /// aux backend that may run from its owner's destructor checks this
    /// before touching the engine. Take it at start (it is shared).
    virtual std::shared_ptr<const std::atomic<bool>> lifetime() = 0;

protected:
    ~Node() = default;
};

extern const core::ModuleType kAuxLinkType;

} // namespace mod_aux_link

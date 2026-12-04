#pragma once

/// The `link.aux` module type: one aux controller on a bus (README.md).

#include <cstdint>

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

protected:
    ~Node() = default;
};

extern const core::ModuleType kAuxLinkType;

} // namespace mod_aux_link

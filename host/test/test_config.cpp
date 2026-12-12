#include <doctest.h>

#include "drivelink/config.hpp"
#include "drivelink/protocol/core_codec.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include <algorithm>
#include <limits>

using namespace drivelink;

namespace
{
namespace defs = protocol::defs;
constexpr uint8_t motor = 0xA0, controller = 0xB0, fusion = 0xC0;
constexpr uint8_t loop = defs::loop::kTypeId, system_type = defs::system::kTypeId;
constexpr uint16_t pin = 1, gain = 2, actuator = 3, source = 4, sample = 5, output = 6, mode = 7;

ModelType modelType(const defs::TypeDesc &desc)
{
    ModelType type{{desc.type_id, desc.loops, desc.name}, {}};
    for (const auto &item : desc.items)
    {
        ItemDescriptor host;
        host.id = item.id;
        host.name = item.name;
        host.kind = item.kind;
        host.value_type = item.type;
        host.flags = item.flags;
        host.default_bits = item.default_bits;
        host.min_bits = item.min_bits;
        host.max_bits = item.max_bits;
        host.has_min = item.has_min;
        host.has_max = item.has_max;
        ModelItem entry{std::move(host), {}};
        for (const auto &choice : item.enum_values) { entry.enums.push_back({choice.value, choice.name}); }
        type.items.emplace(item.id, std::move(entry));
    }
    return type;
}

void addItem(ModelType &type, uint16_t id, std::string name, ValueType value,
             ItemKind kind = ItemKind::Param, uint16_t flags = 0, uint32_t bits = 0)
{
    ItemDescriptor item;
    item.id = id;
    item.name = std::move(name);
    item.value_type = value;
    item.kind = kind;
    item.flags = flags;
    item.default_bits = bits;
    type.items.emplace(id, ModelItem{std::move(item), {}});
}

std::map<uint16_t, Value> defaults(const ModelType &type)
{
    std::map<uint16_t, Value> out;
    for (const auto &[id, item] : type.items)
    {
        const auto &desc = item.descriptor;
        if (desc.kind == ItemKind::Param) { out.emplace(id, decodeValue(desc.value_type, desc.default_bits)); }
    }
    return out;
}

DeviceSnapshot snapshot()
{
    DeviceSnapshot device;
    device.info.device_id = {1, 2, 3, 4, 5, 6};
    device.info.name = "test";
    device.types.emplace(loop, modelType(defs::loop::kDesc));
    device.types.emplace(system_type, modelType(defs::system::kDesc));
    device.system_params = defaults(device.types.at(system_type));
    device.pending_system_params = device.system_params;

    ModelType drive{{motor, 1, "actuator.test"}, {}};
    addItem(drive, pin, "pin", ValueType::U8, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::Gpio, defs::ItemFlag::RebootRequired), defs::kNoGpio);
    addItem(drive, gain, "tune.gain", ValueType::F32);
    auto &range = drive.items.at(gain).descriptor;
    range.has_min = range.has_max = true;
    range.min_bits = valueBits(-1.0F);
    range.max_bits = valueBits(10.0F);
    addItem(drive, output, "error", ValueType::F32, ItemKind::Signal);
    addItem(drive, mode, "mode", ValueType::Enum);
    drive.items.at(mode).enums = {{0, "off"}, {1, "on"}};
    device.types.emplace(motor, std::move(drive));

    ModelType control{{controller, 3, "controller.test"}, {}};
    addItem(control, actuator, "actuator", ValueType::U32, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::RefTicksAfter, defs::ItemFlag::RebootRequired));
    control.items.at(actuator).descriptor.ref = "actuator";
    addItem(control, output, "vel.error", ValueType::F32, ItemKind::Signal);
    device.types.emplace(controller, std::move(control));

    ModelType filter{{fusion, 3, "fusion.test"}, {}};
    addItem(filter, source, "sensor", ValueType::U32, ItemKind::Param, defs::flagBits(defs::ItemFlag::Source,
                                                                                    defs::ItemFlag::RebootRequired));
    addItem(filter, sample, "sensor.value", ValueType::F32, ItemKind::Signal);
    addItem(filter, output, "filtered", ValueType::F32, ItemKind::Signal);
    device.types.emplace(fusion, std::move(filter));
    return device;
}

ModelInstance &add(DeviceSnapshot &device, uint8_t type, uint8_t id, uint8_t owner, std::string label)
{
    auto params = defaults(device.types.at(type));
    if (type == loop) { params[defs::loop::kRealtime] = true; }
    return device.pending.emplace(InstanceKey{type, id},
                                  ModelInstance{{type, id, owner, 0, std::move(label)},
                                                std::move(params)}).first->second;
}

DeviceConfig fullConfig()
{
    DeviceConfig config;
    config.version = 1;
    config.loops.emplace();
    config.instances.emplace();
    return config;
}

ConfigValue value(ConfigScalar scalar, std::string path = {})
{
    return {std::move(scalar), std::move(path)};
}

bool issueAt(const ConfigIssues &issues, const std::string &path, const std::string &text = {})
{
    return std::ranges::any_of(issues, [&](const auto &issue) {
        return issue.path == path && issue.message.find(text) != std::string::npos;
    });
}
} // namespace

TEST_CASE("declarative configuration validates typed scalars and file scope")
{
    auto device = snapshot();
    auto config = fullConfig();
    (*config.loops)["control"] = {{{"realtime", value(true)}}};
    auto &instance = (*config.instances)["drive"];
    instance.type = "actuator.test";
    instance.loop = "control";
    SUBCASE("path-aware flags, types, ranges and reserved pins")
    {
        instance.params = {{"pin", value(int64_t{43})},
                           {"tune.gain", value(10.001, "source.yaml:5")},
                           {"mode", value(std::string("1"))},
                           {"error", value(int64_t{0})}};
        config.system = ConfigParams{{"link.tx_pin", value(int64_t{1})}};
        const auto issues = validateConfig(device, config);
        CHECK(issueAt(issues, "instances.drive.params.pin", "GPIO 43"));
        CHECK(issueAt(issues, "source.yaml:5", "maximum"));
        CHECK(issueAt(issues, "instances.drive.params.mode", "enum name"));
        CHECK(issueAt(issues, "instances.drive.params.error", "writable"));
        CHECK(issueAt(issues, "system.link.tx_pin", "link-confirm"));
    }
    SUBCASE("integers reject fractions and overflow and floats reject nonfinite values")
    {
        instance.params["pin"] = value(12.0);
        instance.params["tune.gain"] = value(std::numeric_limits<double>::infinity());
        config.system = ConfigParams{{"limits.loops", value(UINT64_MAX)}};
        const auto issues = validateConfig(device, config);
        CHECK(issueAt(issues, "instances.drive.params.pin", "integer"));
        CHECK(issueAt(issues, "instances.drive.params.tune.gain", "finite"));
        CHECK(issueAt(issues, "system.limits.loops", "type range"));
    }
    SUBCASE("patch, ID guard, and loop compatibility")
    {
        config.loops.reset();
        add(device, loop, 0, 255, "control").params[defs::loop::kRealtime] = false;
        config.id = "0123456789ab";
        CHECK(issueAt(validateConfig(device, config), "loops", "required"));
        const auto issues = validateConfig(device, config, {.patch = true});
        CHECK_FALSE(issueAt(issues, "device.id"));
        CHECK(issueAt(issues, "instances.drive.loop", "incompatible"));
        device.pending.at({loop, 0}).params[defs::loop::kRealtime] = true;
        CHECK(validateConfig(device, config, {.patch = true}).empty());
        const auto mismatch = planConfig(device, config, {.patch = true});
        REQUIRE_FALSE(mismatch);
        CHECK(issueAt(mismatch.error(), "device.id", "mismatch"));
        CHECK(planConfig(device, config, {.patch = true, .force_device = true}));
        config.id = "abcde";
        CHECK(issueAt(validateConfig(device, config, {.patch = true}), "device.id", "hexadecimal"));
    }
    SUBCASE("UTF-8 label and name rules")
    {
        config.name = "control\n";
        (*config.loops)["\xED\xA0\x80"] = {};
        (*config.loops)["aaaaaaaaaaaaaaaaa"] = {};
        (*config.loops)["control\t"] = {};
        const auto issues = validateConfig(device, config);
        CHECK(issueAt(issues, "device.name", "control"));
        CHECK(issueAt(issues, "loops.\xED\xA0\x80", "UTF-8"));
        CHECK(issueAt(issues, "loops.aaaaaaaaaaaaaaaaa", "UTF-8"));
        CHECK_FALSE(issueAt(issues, "loops.control\t"));
    }
}

TEST_CASE("declarative configuration plans from effective pending and exports either view")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "drive").params[pin] = uint8_t{9};
    device.configured = device.pending;
    device.pending.at({motor, 0}).params[pin] = uint8_t{10};
    device.pending.at({motor, 0}).params[gain] = 4.0F;
    device.configured.at({motor, 0}).params[gain] = 4.0F;
    device.system_params[defs::system::kLinkTxPin] = uint8_t{2};
    device.pending_system_params[defs::system::kLinkTxPin] = uint8_t{3};
    auto configured = exportConfig(device);
    auto pending = exportConfig(device, {.pending = true, .include_device_id = true});
    REQUIRE(configured);
    REQUIRE(pending);
    CHECK_FALSE(configured->id.has_value());
    CHECK(pending->id == "010203040506");
    CHECK(configured->instances->at("drive").params.at("pin").value == ConfigScalar{uint64_t{9}});
    CHECK(pending->instances->at("drive").params.at("pin").value == ConfigScalar{uint64_t{10}});
    CHECK(pending->loops->at("control").params.contains("rate_hz"));
    CHECK(pending->loops->at("control").params.contains("realtime"));
    CHECK_FALSE(pending->system->contains("link.tx_pin"));
    CHECK_FALSE(pending->instances->at("drive").params.contains("mode"));
    REQUIRE(planConfig(device, *pending));
    CHECK_FALSE(planConfig(device, *pending)->hasChanges());
    auto all = exportConfig(device, {.pending = true, .all_params = true});
    REQUIRE(all);
    CHECK(all->instances->at("drive").params.at("mode").value == ConfigScalar{std::string("off")});
    REQUIRE(planConfig(device, *all));
    CHECK_FALSE(planConfig(device, *all)->hasChanges());
    REQUIRE(planConfig(device, *configured));
    CHECK(planConfig(device, *configured)->reboot_required);
    for (const uint64_t pin_number : {2, 3})
    {
        pending->instances->at("drive").params["pin"] = value(pin_number);
        CHECK(issueAt(validateConfig(device, *pending), "instances.drive.params.pin", "serial link"));
    }
    device.pending.clear();
    auto empty = planConfig(device, fullConfig());
    REQUIRE(empty);
    CHECK_FALSE(empty->hasChanges());
}

TEST_CASE("declarative configuration resets only declared scopes")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "left").params[gain] = 3.0F;
    add(device, motor, 1, 0, "right").params[gain] = 5.0F;
    device.configured = device.pending;
    device.system_params[defs::system::kWatchdogMs] = uint16_t{250};
    auto config = fullConfig();
    config.loops.reset();
    (*config.instances)["left"] = {"actuator.test", "control", {}};
    auto result = planConfig(device, config, {.patch = true, .reset_defaults = true});
    REQUIRE(result);
    REQUIRE(result->operations.size() == 1);
    const auto &write = std::get<ConfigWrite>(result->operations.front());
    CHECK(write.target.label == "left");
    CHECK(write.item == gain);
    CHECK(write.domain == ConfigWriteDomain::Loop);
    CHECK_FALSE(result->reboot_required);
    CHECK(result->diff.system.empty());
    config.system.emplace();
    result = planConfig(device, config, {.patch = true, .reset_defaults = true});
    REQUIRE(result);
    REQUIRE(result->diff.system.size() == 1);
    CHECK(result->diff.system.front().name == "watchdog_ms");
}

TEST_CASE("declarative configuration clears both GPIO owners before a pin swap")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "left").params[pin] = uint8_t{8};
    add(device, motor, 1, 0, "right").params[pin] = uint8_t{9};
    device.configured = device.pending;
    auto config = exportConfig(device);
    REQUIRE(config);
    config->instances->at("left").params["pin"] = value(uint64_t{9});
    CHECK(issueAt(validateConfig(device, *config), "instances.right.params.pin", "claimed"));
    config->instances->at("right").params["pin"] = value(uint64_t{8});
    auto result = planConfig(device, *config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 4);
    for (size_t i = 0; i < 2; ++i)
    {
        const auto &write = std::get<ConfigWrite>(result->operations[i]);
        CHECK(std::get<uint32_t>(write.value) == defs::kNoGpio);
        CHECK(write.phase == ConfigWritePhase::Clear);
    }
    CHECK(std::get<ConfigWrite>(result->operations[2]).phase == ConfigWritePhase::StageModules);
    REQUIRE(result->diff.instances.size() == 2);
    CHECK(result->diff.instances.front().params.size() == 1);
}

TEST_CASE("declarative configuration treats units like pins and clears a moved unit first (D-87)")
{
    constexpr uint16_t unit = 8;
    auto device = snapshot();
    addItem(device.types.at(motor), unit, "unit", ValueType::U8, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::HwUnit, defs::ItemFlag::RebootRequired), defs::kNoUnit);
    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "left").params[pin] = uint8_t{8};
    device.configured = device.pending;

    // No unit exports as null, and null imports as no unit.
    auto config = exportConfig(device);
    REQUIRE(config);
    CHECK(config->instances->at("left").params.at("unit").value == ConfigScalar{std::monostate{}});
    REQUIRE(planConfig(device, *config));
    CHECK_FALSE(planConfig(device, *config)->hasChanges());
    config->instances->at("left").params["unit"] = value(uint64_t{255});
    CHECK(issueAt(validateConfig(device, *config), "instances.left.params.unit"));

    // Setting a unit from none needs no clear.
    config->instances->at("left").params["unit"] = value(uint64_t{0});
    auto result = planConfig(device, *config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 1);
    CHECK(std::get<ConfigWrite>(result->operations.front()).phase == ConfigWritePhase::StageModules);

    // Moving a unit clears the entry's pin and unit, then stages both.
    device.pending.at({motor, 0}).params[unit] = uint8_t{0};
    device.configured = device.pending;
    config->instances->at("left").params["unit"] = value(uint64_t{1});
    result = planConfig(device, *config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 4);
    for (size_t i = 0; i < 2; ++i)
    {
        const auto &write = std::get<ConfigWrite>(result->operations[i]);
        CHECK(write.phase == ConfigWritePhase::Clear);
        CHECK(std::get<uint32_t>(write.value) == defs::kNoUnit);
    }
    std::map<uint16_t, uint32_t> staged;
    for (size_t i = 2; i < 4; ++i)
    {
        const auto &write = std::get<ConfigWrite>(result->operations[i]);
        CHECK(write.phase == ConfigWritePhase::StageModules);
        staged[write.item] = std::get<uint32_t>(write.value);
    }
    CHECK(staged == std::map<uint16_t, uint32_t>{{pin, 8}, {unit, 1}});
}

TEST_CASE("declarative configuration stages aux unit changes without clearing non-Gpio pins")
{
    constexpr uint8_t aux_servo = 0xA2;
    constexpr uint16_t pwm_pin = 1, unit = 2, ledc_timer = 3;
    auto device = snapshot();
    ModelType servo{{aux_servo, 3, "actuator.aux_servo_test"}, {}};
    // Aux pins omit ItemFlag::Gpio; units carry HwUnit.
    addItem(servo, pwm_pin, "pwm_pin", ValueType::U8, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::RebootRequired), defs::kNoGpio);
    addItem(servo, unit, "unit", ValueType::U8, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::HwUnit, defs::ItemFlag::RebootRequired), defs::kNoUnit);
    addItem(servo, ledc_timer, "ledc_timer", ValueType::U8, ItemKind::Param,
            defs::flagBits(defs::ItemFlag::HwUnit, defs::ItemFlag::RebootRequired), defs::kNoUnit);
    device.types.emplace(aux_servo, std::move(servo));

    add(device, loop, 0, 255, "control");
    auto &inst = add(device, aux_servo, 0, 0, "aux_s0");
    inst.params[pwm_pin] = uint8_t{5};
    inst.params[unit] = uint8_t{0};
    inst.params[ledc_timer] = uint8_t{0};
    device.configured = device.pending;

    auto config = exportConfig(device);
    REQUIRE(config);
    config->instances->at("aux_s0").params["unit"] = value(uint64_t{1});
    auto result = planConfig(device, *config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 1);
    const auto &write = std::get<ConfigWrite>(result->operations.front());
    CHECK(write.phase == ConfigWritePhase::StageModules);
    CHECK(write.item == unit);
    CHECK(std::get<uint32_t>(write.value) == 1U);
    for (const auto &op : result->operations)
    {
        if (const auto *w = std::get_if<ConfigWrite>(&op))
        {
            CHECK(w->phase != ConfigWritePhase::Clear);
        }
    }
}

TEST_CASE("declarative configuration allows unchanged pins after a capability-table update")
{
    auto device = snapshot();
    device.info.protocol_version = protocol::core_wire::kVersion;
    device.info.platform = {static_cast<uint8_t>(hwcaps::McuKind::Esp32s3), 2,
                            static_cast<uint16_t>(hwcaps::BoardId::Esp32s3Devkit),
                            hwcaps::kBoardEsp32s3DevkitHash ^ 1U,
                            static_cast<uint8_t>(hwcaps::LinkTransport::Uart)};
    REQUIRE(device.info.matchingBoard() == nullptr);

    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "left").params[pin] = uint8_t{8};
    device.configured = device.pending;

    // Re-applying the device's own export (unchanged pin) succeeds without a matching table.
    auto config = exportConfig(device);
    REQUIRE(config);
    CHECK(validateConfig(device, *config).empty());
    auto unchanged = planConfig(device, *config);
    REQUIRE(unchanged);
    CHECK_FALSE(unchanged->hasChanges());

    // Changing a non-GPIO param while pins stay untouched also succeeds.
    config->instances->at("left").params["tune.gain"] = value(2.5);
    CHECK(validateConfig(device, *config).empty());

    // Clearing an existing pin to null succeeds.
    auto clear_cfg = *config;
    clear_cfg.instances->at("left").params["pin"] = value(std::monostate{});
    CHECK(validateConfig(device, clear_cfg).empty());

    // Changing a GPIO pin or adding a new instance with a GPIO pin still requires a matching table.
    auto move_cfg = *config;
    move_cfg.instances->at("left").params["pin"] = value(uint64_t{9});
    CHECK(issueAt(validateConfig(device, move_cfg), "instances.left.params.pin", "capability table"));

    auto add_cfg = *config;
    (*add_cfg.instances)["right"] = {"actuator.test", "control", {{"pin", value(uint64_t{10})}}};
    CHECK(issueAt(validateConfig(device, add_cfg), "instances.right.params.pin", "capability table"));
}

TEST_CASE("declarative configuration orders limit changes and symbolic loop creation")
{
    auto device = snapshot();
    device.pending_system_params[defs::system::kLimitsLoops] = uint8_t{1};
    add(device, loop, 0, 255, "existing");
    device.configured = device.pending;
    auto config = fullConfig();
    (*config.loops)["existing"] = {};
    (*config.loops)["new"] = {{{"realtime", value(true)}, {"rate_hz", value(uint64_t{420})}}};
    (*config.instances)["drive"] = {"actuator.test", "new", {}};
    CHECK(issueAt(validateConfig(device, config), "loops", "limit"));
    config.system = ConfigParams{{"limits.loops", value(uint64_t{2})}};
    auto result = planConfig(device, config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 5);
    CHECK(std::get<ConfigWrite>(result->operations[0]).item == defs::system::kLimitsLoops);
    CHECK(std::get<ConfigAdd>(result->operations[1]).target.label == "new");
    CHECK(std::get<ConfigWrite>(result->operations[2]).target.label == "new");
    CHECK(std::get<ConfigWrite>(result->operations[3]).target.label == "new");
    const auto &module = std::get<ConfigAdd>(result->operations[4]);
    REQUIRE(module.loop);
    CHECK(module.loop->label == "new");
    CHECK_FALSE(module.loop->instance.has_value());

    device.pending_system_params[defs::system::kLimitsLoops] = uint8_t{2};
    add(device, loop, 1, 255, "old");
    add(device, motor, 1, 1, "old_drive");
    config = fullConfig();
    (*config.loops)["existing"] = {};
    config.system = ConfigParams{{"limits.loops", value(uint64_t{1})}};
    result = planConfig(device, config);
    REQUIRE(result);
    REQUIRE(result->operations.size() == 3);
    CHECK(std::get<ConfigRemove>(result->operations[0]).target.label == "old_drive");
    CHECK(std::get<ConfigRemove>(result->operations[1]).target.label == "old");
    CHECK(std::get<ConfigWrite>(result->operations[2]).item == defs::system::kLimitsLoops);
}

TEST_CASE("declarative configuration detects an already pending replacement with matching values")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, motor, 0, 0, "next-drive");
    device.configured = device.pending;
    device.configured.at({motor, 0}).instance.label = "old-drive";

    auto config = exportConfig(device, {.pending = true});
    REQUIRE(config);
    auto unchanged = planConfig(device, *config);
    REQUIRE(unchanged);
    CHECK_FALSE(unchanged->hasChanges());

    config->instances->at("next-drive").params["tune.gain"] = value(3.0);
    CHECK(issueAt(validateConfig(device, *config), "instances.next-drive.params.tune.gain", "reuses"));
}

TEST_CASE("declarative configuration checks refs and safely stages replacement")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, loop, 1, 255, "other");
    add(device, motor, 0, 0, "drive").params[gain] = 3.0F;
    add(device, controller, 0, 0, "pid").params[actuator] = defs::wiringRef(motor, 0);
    device.configured = device.pending;
    auto config = exportConfig(device);
    REQUIRE(config);
    SUBCASE("pruning requires an explicit edit to retained links")
    {
        config->instances->erase("drive");
        config->instances->at("pid").params.erase("actuator");
        CHECK(issueAt(validateConfig(device, *config), "instances.pid.params.actuator", "unknown ref target"));
        config->instances->at("pid").params["actuator"] = value(std::monostate{});
        auto result = planConfig(device, *config);
        REQUIRE(result);
        REQUIRE(result->operations.size() == 2);
        CHECK(std::get<ConfigWrite>(result->operations[0]).target.label == "pid");
        CHECK(std::get<ConfigRemove>(result->operations[1]).target.label == "drive");
    }
    SUBCASE("same type move preserves values unless the live address is still configured")
    {
        config->instances->at("drive").loop = "other";
        config->instances->at("pid").params["actuator"] = value(std::monostate{});
        CHECK(issueAt(validateConfig(device, *config), "instances.drive.params.tune.gain", "reuses"));
        device.configured.erase({motor, 0});
        auto result = planConfig(device, *config);
        REQUIRE(result);
        REQUIRE(result->operations.size() == 4);
        const auto &write = std::get<ConfigWrite>(result->operations.back());
        CHECK(write.item == gain);
        CHECK(write.domain == ConfigWriteDomain::Pending);
        CHECK_FALSE(write.target.instance);
        CHECK(std::get<uint32_t>(write.value) == valueBits(3.0F));
    }
    SUBCASE("category and loop checks")
    {
        config->instances->at("drive").loop = "other";
        CHECK(issueAt(validateConfig(device, *config), "instances.pid.params.actuator", "same loop"));
        config->instances->at("pid").params["actuator"] = value(std::string("pid"));
        CHECK(issueAt(validateConfig(device, *config), "instances.pid.params.actuator", "category"));
    }
    SUBCASE("dependent removal precedes its ref target")
    {
        auto result = planConfig(device, fullConfig());
        REQUIRE(result);
        REQUIRE(result->operations.size() == 4);
        CHECK(std::get<ConfigRemove>(result->operations[0]).target.label == "pid");
        CHECK(std::get<ConfigRemove>(result->operations[1]).target.label == "drive");
    }
    SUBCASE("retained wiring rebinds to the ID returned by a replacement add")
    {
        constexpr uint8_t alternate_id = 0xA1;
        auto alternate = device.types.at(motor);
        alternate.descriptor = {alternate_id, 1, "actuator.alternate"};
        device.types.emplace(alternate_id, std::move(alternate));
        auto &drive = config->instances->at("drive");
        drive.type = "actuator.alternate";
        drive.params.clear();
        auto result = planConfig(device, *config);
        REQUIRE(result);
        REQUIRE(result->operations.size() == 4);
        CHECK(std::get<ConfigWrite>(result->operations[0]).target.label == "pid");
        CHECK(std::get<ConfigRemove>(result->operations[1]).target.label == "drive");
        CHECK(std::get<ConfigAdd>(result->operations[2]).target.type == alternate_id);
        const auto &binding = std::get<ConfigBinding>(std::get<ConfigWrite>(result->operations[3]).value);
        CHECK(binding.target.label == "drive");
        CHECK(binding.target.type == alternate_id);
        CHECK_FALSE(binding.target.instance);
        REQUIRE(result->diff.instances.size() == 1);
        CHECK(result->diff.instances.front().action == ConfigLayoutAction::Replace);
    }
}

TEST_CASE("declarative configuration resolves dotted sources and rejects ambiguity")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, controller, 0, 0, "left");
    add(device, fusion, 0, 0, "reader").params[source] = defs::sourceRef(controller, 0, output);
    device.configured = device.pending;
    auto config = exportConfig(device);
    REQUIRE(config);
    CHECK(config->instances->at("reader").params.at("sensor").value == ConfigScalar{std::string("left.vel.error")});
    REQUIRE(planConfig(device, *config));
    CHECK_FALSE(planConfig(device, *config)->hasChanges());
    (*config->instances)["left.vel"] = {"actuator.test", "control", {}};
    CHECK(issueAt(validateConfig(device, *config), "instances.reader.params.sensor", "ambiguous source"));
    add(device, motor, 0, 0, "left.vel");
    auto ambiguous = exportConfig(device, {.pending = true});
    REQUIRE_FALSE(ambiguous);
    CHECK(issueAt(ambiguous.error(), "instances.reader.params.sensor", "ambiguous source"));
    config->instances->erase("left");
    config->instances->at("reader").params.erase("sensor");
    CHECK(issueAt(validateConfig(device, *config), "instances.reader.params.sensor", "would lose target"));
}

TEST_CASE("declarative configuration checks the combined ref and source tick graph")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    auto &type = device.types.at(controller);
    addItem(type, source, "sensor", ValueType::U32, ItemKind::Param, defs::flagBits(defs::ItemFlag::Source,
                                                                                  defs::ItemFlag::RebootRequired));
    addItem(type, sample, "sensor.value", ValueType::F32, ItemKind::Signal);
    auto config = fullConfig();
    (*config.loops)["control"] = {};
    (*config.instances)["drive"] = {"actuator.test", "control", {}};
    (*config.instances)["pid"] = {"controller.test", "control", {{"actuator", value(std::string("drive"))},
                                                                 {"sensor", value(std::string("drive.error"))}}};
    CHECK(issueAt(validateConfig(device, config), "instances.pid", "tick order cycle"));
    type.items.at(sample).descriptor.value_type = ValueType::Bool;
    CHECK(issueAt(validateConfig(device, config), "instances.pid.params.sensor", "sample type"));
    type.items.at(actuator).descriptor.ref = "controller";
    config.instances->at("pid").params = {{"actuator", value(std::string("pid2"))}};
    (*config.instances)["pid2"] = {"controller.test", "control", {{"actuator", value(std::string("pid"))}}};
    CHECK(issueAt(validateConfig(device, config), "instances.pid", "wiring dependency cycle"));
}

TEST_CASE("declarative configuration breaks source cycles during removal across loops")
{
    auto device = snapshot();
    add(device, loop, 0, 255, "control");
    add(device, loop, 1, 255, "other");
    add(device, fusion, 0, 0, "first").params[source] = defs::sourceRef(fusion, 1, output);
    add(device, fusion, 1, 1, "second").params[source] = defs::sourceRef(fusion, 0, output);
    auto config = exportConfig(device, {.pending = true});
    REQUIRE(config);
    CHECK(validateConfig(device, *config).empty());
    config->instances->at("second").loop = "control";
    CHECK(issueAt(validateConfig(device, *config), "instances.first", "tick order cycle"));
    auto result = planConfig(device, fullConfig());
    REQUIRE(result);
    REQUIRE(result->operations.size() == 5);
    const auto &write = std::get<ConfigWrite>(result->operations[0]);
    CHECK(write.item == source);
    CHECK(write.target.label == "first");
    CHECK(std::get<uint32_t>(write.value) == 0);
    CHECK(std::get<ConfigRemove>(result->operations[1]).target.label == "second");
    CHECK(std::get<ConfigRemove>(result->operations[2]).target.label == "first");
}

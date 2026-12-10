#include <doctest.h>
#include <nlohmann/json.hpp>

#include "drivelink/config_yaml.hpp"
#include "drivelink/protocol/gen/type_loop.hpp"
#include "drivelink/protocol/gen/type_system.hpp"

#include <cmath>
#include <limits>

using namespace drivelink;

namespace
{
namespace defs = protocol::defs;
using Json = nlohmann::json;

ModelType type(const defs::TypeDesc &description)
{
    ModelType result{{description.type_id, description.loops, description.name}, {}};
    for (const auto &item : description.items)
    {
        ItemDescriptor desc;
        desc.id = item.id;
        desc.name = item.name;
        desc.kind = item.kind;
        desc.value_type = item.type;
        desc.flags = item.flags;
        desc.default_bits = item.default_bits;
        desc.has_min = item.has_min;
        desc.has_max = item.has_max;
        desc.min_bits = item.min_bits;
        desc.max_bits = item.max_bits;
        ModelItem value{std::move(desc), {}};
        for (const auto &entry : item.enum_values) { value.enums.push_back({entry.value, entry.name}); }
        result.items.emplace(item.id, std::move(value));
    }
    return result;
}

std::map<uint16_t, Value> defaults(const ModelType &type)
{
    std::map<uint16_t, Value> values;
    for (const auto &[id, item] : type.items)
    {
        if (item.descriptor.kind == ItemKind::Param)
        {
            values.emplace(id, decodeValue(item.descriptor.value_type, item.descriptor.default_bits));
        }
    }
    return values;
}

DeviceSnapshot snapshot()
{
    DeviceSnapshot device;
    device.info.descriptor_hash = 1234;
    device.info.name = "config-test";
    device.types.emplace(defs::system::kTypeId, type(defs::system::kDesc));
    device.types.emplace(defs::loop::kTypeId, type(defs::loop::kDesc));
    device.system_params = defaults(device.types.at(defs::system::kTypeId));
    device.pending_system_params = device.system_params;

    ModelType actuator{{0xA0, 3, "actuator.test"}, {}};
    ItemDescriptor pin;
    pin.name = "pin";
    pin.id = 1;
    pin.value_type = ValueType::U8;
    pin.default_bits = defs::kNoGpio;
    pin.flags = defs::flagBits(defs::ItemFlag::Gpio, defs::ItemFlag::RebootRequired);
    actuator.items.emplace(pin.id, ModelItem{pin, {}});
    ItemDescriptor gain;
    gain.name = "tune.gain";
    gain.id = 2;
    gain.value_type = ValueType::F32;
    gain.min_bits = valueBits(-1.25F);
    gain.max_bits = valueBits(20.5F);
    gain.has_min = gain.has_max = true;
    actuator.items.emplace(gain.id, ModelItem{gain, {}});
    ItemDescriptor mode;
    mode.name = "mode";
    mode.id = 3;
    mode.value_type = ValueType::Enum;
    actuator.items.emplace(mode.id, ModelItem{mode, {{0, "false"}, {1, "slow"}}});
    ItemDescriptor signal;
    signal.name = "signal";
    signal.id = 4;
    signal.kind = ItemKind::Signal;
    signal.value_type = ValueType::F32;
    actuator.items.emplace(signal.id, ModelItem{signal, {}});
    device.types.emplace(0xA0, std::move(actuator));

    ModelType control{{0xB0, 3, "controller.test"}, {}};
    ItemDescriptor ref;
    ref.name = "motor";
    ref.id = 1;
    ref.value_type = ValueType::U32;
    ref.ref = "actuator";
    control.items.emplace(ref.id, ModelItem{ref, {}});
    device.types.emplace(0xB0, std::move(control));

    device.pending.emplace(InstanceKey{defs::loop::kTypeId, 1},
                           ModelInstance{{defs::loop::kTypeId, 1, 0xFF, 0, "control"},
                                         defaults(device.types.at(defs::loop::kTypeId))});
    auto values = defaults(device.types.at(0xA0));
    values[gain.id] = 1.0F;
    device.pending.emplace(InstanceKey{0xA0, 1}, ModelInstance{{0xA0, 1, 1, 0, "3"}, std::move(values)});
    device.configured = device.pending;
    return device;
}
} // namespace

TEST_CASE("config YAML reads JSON and distinguishes absent sections from empty maps")
{
    const auto config = parseConfigYaml(R"({"version":1,"device":{"name":""},"loops":{},"system":{"vel":{"kp":0.4}},"instances":{"true":{"type":"test","loop":"3","params":{"pin":null}}}})");
    REQUIRE(config);
    CHECK(config->version == 1);
    CHECK(config->name == "");
    CHECK_FALSE(config->id);
    REQUIRE(config->loops);
    CHECK(config->loops->empty());
    const auto &gain = config->system->at("vel.kp");
    CHECK(gain.path == "system.vel.kp");
    CHECK(std::get<double>(gain.value) == doctest::Approx(0.4));
    const auto &instance = config->instances->at("true");
    CHECK(instance.loop == "3");
    CHECK(std::holds_alternative<std::monostate>(instance.params.at("pin").value));

    const auto unicode = parseConfigYaml(R"({"version":1,"device":{"name":"\uD83D\uDE42"},"loops":{"\uD83D\uDE42":{}}})");
    REQUIRE(unicode);
    CHECK(unicode->name == "\xf0\x9f\x99\x82");
    CHECK(unicode->loops->contains("\xf0\x9f\x99\x82"));

    const auto patch = parseConfigYaml("---\nversion: 1\n...\n");
    REQUIRE(patch);
    CHECK_FALSE(patch->system);
    CHECK_FALSE(patch->loops);
    CHECK_FALSE(patch->instances);
}

TEST_CASE("config YAML resolves bounded aliases and explicit core tags")
{
    const auto result = parseConfigYaml(R"(
version: !!int "1"
system: !!map
  a: &point {gain: &number !!float 1, label: !!str true, empty: !!str null}
  b: *point
  hex: 0xFF
  octal: 0o12
  neg: -9223372036854775808
  max: 18446744073709551615
  yes: yes
  another: *number
  flag: !!bool "False"
  unset: !!null "~"
  !<tag:yaml.org,2002:str> true: kept
loops: {m: &loop {realtime: true}, n: *loop}
instances: {}
)");
    if (!result) { INFO(result.error().front().message); REQUIRE(result); }
    const auto &params = *result->system;
    CHECK(std::get<double>(params.at("b.gain").value) == 1.0);
    CHECK(params.at("b.gain").path == "system.b.gain");
    CHECK(std::get<std::string>(params.at("b.label").value) == "true");
    CHECK(std::get<std::string>(params.at("a.empty").value) == "null");
    CHECK(std::get<uint64_t>(params.at("hex").value) == 255);
    CHECK(std::get<uint64_t>(params.at("octal").value) == 10);
    CHECK(std::get<int64_t>(params.at("neg").value) == INT64_MIN);
    CHECK(std::get<uint64_t>(params.at("max").value) == UINT64_MAX);
    CHECK(std::get<std::string>(params.at("yes").value) == "yes");
    CHECK(std::get<double>(params.at("another").value) == 1.0);
    CHECK_FALSE(std::get<bool>(params.at("flag").value));
    CHECK(std::holds_alternative<std::monostate>(params.at("unset").value));
    CHECK(std::get<std::string>(params.at("true").value) == "kept");
    CHECK(std::get<bool>(result->loops->at("n").params.at("realtime").value));
}

TEST_CASE("config YAML rejects invalid documents with a path and location")
{
    const auto check = [](std::string_view input, std::string_view path, const char *message) {
        const auto parsed = parseConfigYaml(input);
        REQUIRE_FALSE(parsed);
        const auto &issue = parsed.error().front();
        CAPTURE(input.substr(0, 80));
        CHECK(issue.path == path);
        CHECK(issue.message.contains("line "));
        CHECK(issue.message.contains("column "));
        CHECK(issue.message.contains(message));
    };
    check("version: 1\nversion: 2\n", "version", "duplicate key");
    check("version: 1\nsystem: {a: {b: 1}, a.b: 2}\n", "system.a.b", "duplicate flattened");
    check("version: 1\nsystem: {a: &p {b: 1}, c: *p, c.b: 2}\n", "system.c.b", "duplicate flattened");
    check("version: 1\nsystem: [1]\n", "system", "expected a mapping");
    check("version: 1\ndevice: {name: true}\n", "device.name", "expected a string");
    check("version: 1\ninstances: {a: {type: t}}\n", "instances.a.loop", "required key");
    check("version: 1\nsystem: {x: 18446744073709551616}\n", "system.x", "out of range");
    check("version: 1\nsystem: {x: .Inf}\n", "system.x", "finite number");
    check(R"({"version":1,"device":{"name":"\uD83D"}})", "device.name", "unpaired Unicode surrogate");
    check("version: 1\nsystem: {x: !!set {a: null}}\n", "system.x", "unsupported YAML tag");
    check("version: 1\nsystem: {x: &x {a: 1}, <<: *x}\n", "system.<<", "merge keys");
    check("version: 1\nsystem: {x: *absent}\n", "$", "unresolved alias");
    check("version: 1\nsystem: &loop {x: *loop}\n", "$", "cyclic YAML alias");
    check("---\nversion: 1\n---\nversion: 2\n", "$", "expected one YAML document");

    const auto malformed = parseConfigYaml("version: 1\nsystem: [one,\n");
    REQUIRE_FALSE(malformed);
    CHECK(malformed.error().front().message.contains("line "));
    CHECK(malformed.error().front().message.contains("column "));
    CHECK_FALSE(parseConfigYaml(""));
    CHECK_FALSE(parseConfigYaml("# comment only\n"));

    const auto large = "version: 1\nsystem:\n  a: &scalar \"" + std::string(1024 * 1024, 'x') + "\"\n";
    std::string repeated = large;
    for (int i = 0; i < 8; ++i) { repeated += "  copy" + std::to_string(i) + ": *scalar\n"; }
    check(repeated, "$", "alias expansion byte limit");
}

TEST_CASE("config emission keeps YAML and JSON strings and scalar syntax intact")
{
    DeviceConfig config;
    config.version = 1;
    config.name = "";
    config.loops.emplace();
    config.instances.emplace();
    auto &params = config.system.emplace();
    params.emplace("NaN", ConfigValue{std::string("NULL"), {}});
    params.emplace("<<", ConfigValue{std::string("true"), {}});
    params.emplace("binary", ConfigValue{std::string("\x01\x7f\xc2\x85\t\n\"\\"), {}});
    params.emplace("max", ConfigValue{UINT64_MAX, {}});
    params.emplace("min", ConfigValue{INT64_MIN, {}});
    params.emplace("negative_zero", ConfigValue{-0.0, {}});
    params.emplace("numeric", ConfigValue{1.0, {}});
    params.emplace("null", ConfigValue{std::monostate{}, {}});

    const auto yaml = emitConfigYaml(config, "schema.json");
    REQUIRE(yaml);
    CHECK(yaml->starts_with("# yaml-language-server: $schema=schema.json\nversion: 1\n"));
    CHECK(yaml->contains("numeric: 1.0"));
    const auto json = emitConfigJson(config);
    REQUIRE(json);
    const auto document = Json::parse(*json);
    CHECK(document.at("system").at("NaN") == "NULL");
    CHECK(document.at("system").at("numeric").is_number_float());
    CHECK(document.at("system").at("binary") == std::get<std::string>(params.at("binary").value));
    for (const auto &text : {*yaml, *json})
    {
        const auto parsed = parseConfigYaml(text);
        if (!parsed) { INFO(parsed.error().front().message); REQUIRE(parsed); }
        CHECK(parsed->name == "");
        CHECK(parsed->loops->empty());
        CHECK(parsed->instances->empty());
        for (const auto &[key, value] : params) { CHECK(parsed->system->at(key).value == value.value); }
        CHECK(std::signbit(std::get<double>(parsed->system->at("negative_zero").value)));
    }
    CHECK_FALSE(emitConfigYaml(config, "bad\nuri"));
    params.at("numeric").value = std::numeric_limits<double>::infinity();
    CHECK_FALSE(emitConfigYaml(config));
    CHECK_FALSE(emitConfigJson(config));
}

TEST_CASE("exported config round-trips to the same plan and matches descriptor schema fields")
{
    const auto device = snapshot();
    const auto config = exportConfig(device, {.all_params = true});
    REQUIRE(config);
    const auto yaml = emitConfigYaml(*config);
    REQUIRE(yaml);
    const auto read = parseConfigYaml(*yaml);
    REQUIRE(read);
    const auto plan = planConfig(device, *read);
    if (!plan) { INFO(plan.error().front().message); REQUIRE(plan); }
    CHECK_FALSE(plan->hasChanges());

    const auto schema = Json::parse(emitConfigSchema(device));
    CHECK(schema.at("$schema") == "https://json-schema.org/draft/2020-12/schema");
    CHECK(schema.at("$comment") == "descriptor_hash=1234");
    CHECK(schema.at("required") == Json({"version", "loops", "instances"}));
    CHECK(Json::parse(emitConfigSchema(device, true)).at("required") == Json({"version"}));
    const auto &props = schema.at("properties");
    const auto &system = props.at("system").at("properties");
    CHECK(system.contains("limits.loops"));
    CHECK_FALSE(system.contains("link.tx_pin"));
    const auto &loops = props.at("loops").at("additionalProperties").at("properties");
    CHECK(loops.at("rate_hz").at("type") == "integer");
    CHECK(loops.at("rate_hz").at("minimum").is_number_integer());
    const auto &instances = props.at("instances").at("additionalProperties");
    CHECK(instances.at("properties").at("type").at("enum") == Json({"actuator.test", "controller.test"}));
    const auto &rules = instances.at("allOf");
    const auto &drive = rules.at(0).at("then").at("properties").at("params").at("properties");
    CHECK(rules.at(0).at("if").at("properties").at("type").at("const") == "actuator.test");
    CHECK(drive.at("pin").at("type") == Json({"integer", "null"}));
    CHECK(drive.at("pin").at("maximum") == 254);
    CHECK(drive.at("tune.gain").at("type") == "number");
    CHECK(drive.at("tune.gain").at("minimum") == -1.25);
    CHECK(drive.at("tune.gain").at("maximum") == 20.5);
    CHECK(drive.at("mode").at("enum") == Json({"false", "slow"}));
    CHECK_FALSE(drive.contains("signal"));
    const auto &control = rules.at(1).at("then").at("properties").at("params").at("properties");
    CHECK(control.at("motor").at("type") == Json({"string", "null"}));
    CHECK_FALSE(control.contains("pin"));
}

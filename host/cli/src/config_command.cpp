#include "config_command.hpp"

#include "drivelink/config_yaml.hpp"
#include "drivelink/link.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/gen/type_system.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <thread>

namespace cli
{
namespace
{
namespace defs = protocol::defs;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr uint8_t kPendingReboot = 1, kSafeMode = 8, kDirty = 8, kDisarmed = 0;

enum class Command { Export, Schema, Validate, Diff, Apply };

struct Arguments
{
    Command command;
    std::string file;
    std::string schema_uri;
    ConfigOptions config;
    ConfigExportOptions export_options;
    ConfigApplyOptions apply;
    bool reboot = false;
    bool wait = false;
    milliseconds wait_timeout{15000};
};

[[noreturn]] void usage(const std::string &message)
{
    throw Error(ErrorKind::Usage, message);
}

Arguments parseArguments(const std::vector<std::string> &args)
{
    constexpr std::array commands{std::pair{"export", Command::Export}, std::pair{"schema", Command::Schema},
                                  std::pair{"validate", Command::Validate}, std::pair{"diff", Command::Diff},
                                  std::pair{"apply", Command::Apply}};
    if (args.size() < 2) { usage("config needs export, schema, validate, diff or apply"); }
    const auto entry = std::ranges::find_if(commands, [&](const auto &command) { return command.first == args[1]; });
    if (entry == commands.end()) { usage("unknown config command: " + args[1]); }
    Arguments parsed{};
    parsed.command = entry->second;
    const bool writes_file = parsed.command == Command::Export || parsed.command == Command::Schema;
    const bool reconcile = parsed.command == Command::Diff || parsed.command == Command::Apply;
    bool has_wait_timeout = false;
    std::vector<std::string_view> seen;
    for (size_t i = 2; i < args.size(); ++i)
    {
        const auto &arg = args[i];
        if (!arg.starts_with('-'))
        {
            if (arg.empty() || !parsed.file.empty()) { usage("config " + args[1] + " takes one file path"); }
            parsed.file = arg;
            continue;
        }
        if (std::ranges::find(seen, arg) != seen.end()) { usage("duplicate config option: " + arg); }
        seen.push_back(arg);
        auto value = [&]() -> const std::string & {
            if (++i == args.size() || args[i].starts_with("--")) { usage("missing value for " + arg); }
            return args[i];
        };
        if (arg == "--patch" && parsed.command != Command::Export) { parsed.config.patch = true; }
        else if (arg == "--reset-defaults" && reconcile) { parsed.config.reset_defaults = true; }
        else if (arg == "--force-device" && reconcile) { parsed.config.force_device = true; }
        else if (parsed.command == Command::Export && arg == "--pending") { parsed.export_options.pending = true; }
        else if (parsed.command == Command::Export && arg == "--all-params") { parsed.export_options.all_params = true; }
        else if (parsed.command == Command::Export && arg == "--include-device-id") { parsed.export_options.include_device_id = true; }
        else if (parsed.command == Command::Export && arg == "--schema")
        {
            parsed.schema_uri = value();
            if (parsed.schema_uri.empty() || parsed.schema_uri.find_first_of("\r\n") != std::string::npos)
            {
                usage("--schema needs a nonempty one-line URI");
            }
        }
        else if (parsed.command == Command::Apply && arg == "--discard-pending") { parsed.apply.discard_pending = true; }
        else if (parsed.command == Command::Apply && arg == "--allow-safe-mode") { parsed.apply.allow_safe_mode = true; }
        else if (parsed.command == Command::Apply && arg == "--no-save") { parsed.apply.no_save = true; }
        else if (parsed.command == Command::Apply && arg == "--reboot") { parsed.reboot = true; }
        else if (parsed.command == Command::Apply && arg == "--wait") { parsed.wait = true; }
        else if (parsed.command == Command::Apply && arg == "--wait-timeout-ms")
        {
            parsed.wait_timeout = milliseconds(parseUnsigned(value(), 60000));
            if (parsed.wait_timeout.count() == 0) { usage("--wait-timeout-ms must be positive"); }
            has_wait_timeout = true;
        }
        else { usage("unknown option for config " + args[1] + ": " + arg); }
    }
    if (!writes_file && parsed.file.empty()) { usage("config " + args[1] + " needs a file path"); }
    if (parsed.reboot && parsed.apply.no_save) { usage("--no-save and --reboot cannot be combined"); }
    if (parsed.wait && !parsed.reboot) { usage("--wait needs --reboot"); }
    if (has_wait_timeout && !parsed.wait) { usage("--wait-timeout-ms needs --wait"); }
    return parsed;
}

std::filesystem::path localPath(const std::string &utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string readFile(const std::string &path)
{
    std::ifstream input(localPath(path), std::ios::binary);
    if (!input) { usage("cannot open config file: " + path); }
    std::string text;
    std::array<char, 8192> buffer{};
    while (input.read(buffer.data(), buffer.size()) || input.gcount()) { text.append(buffer.data(), input.gcount()); }
    if (input.bad() || !input.eof()) { usage("cannot read config file: " + path); }
    return text;
}

void writeFile(const std::string &path, const std::string &text)
{
    std::ofstream output(localPath(path), std::ios::binary | std::ios::trunc);
    if (!output) { usage("cannot open output file: " + path); }
    output << text;
    output.close();
    if (!output) { usage("cannot write output file: " + path); }
}

ConfigCommandResult invalid(const ConfigIssues &issues, const char *message = "invalid configuration")
{
    return {{{"issues", toJson(issues)}}, configIssuesText(issues), Error(ErrorKind::Usage, message)};
}

std::string fileMessage(const std::string &path, std::string text)
{
    if (path.empty()) { return text; }
    writeFile(path, text);
    return "Wrote " + path + '\n';
}

ConfigCommandResult exportFile(const Arguments &args, const DeviceSnapshot &snapshot, bool json)
{
    if (args.command == Command::Schema)
    {
        auto schema = emitConfigSchema(snapshot, args.config.patch);
        if (!schema.ends_with('\n')) { schema += '\n'; }
        Json data = json ? Json{{"schema", Json::parse(schema)}} : Json::object();
        return {std::move(data), fileMessage(args.file, std::move(schema)), {}};
    }
    const auto config = exportConfig(snapshot, args.export_options);
    if (!config) { return invalid(config.error(), "cannot export configuration"); }
    auto yaml = emitConfigYaml(*config, args.schema_uri);
    if (!yaml) { return invalid(yaml.error(), "cannot emit configuration"); }
    Json data = Json::object();
    if (json)
    {
        const auto encoded = emitConfigJson(*config);
        if (!encoded) { return invalid(encoded.error(), "cannot emit configuration as JSON"); }
        data = {{"yaml", *yaml}, {"config", Json::parse(*encoded)}};
    }
    return {std::move(data), fileMessage(args.file, std::move(*yaml)), {}};
}

std::optional<std::string> otherLeaseHolder(Session &session)
{
    const auto hello = session.agentHello();
    if (!hello) { return std::nullopt; }
    const auto clients = agentClients(session);
    for (const auto &record : clients)
    {
        if (record.holder && record.client_id != hello->client_id) { return clientLine(record); }
    }
    return std::nullopt;
}

std::string leaseMessage(const std::string &holder)
{
    return "another agent client holds the lease (" + holder + "). Use --lease to take it";
}

ConfigCommandResult diffFile(Client &client, const DeviceSnapshot &snapshot, const DeviceConfig &config,
                             const Arguments &args, bool take_lease)
{
    const auto plan = planConfig(snapshot, config, args.config);
    if (!plan) { return invalid(plan.error()); }
    const auto info = client.info();
    const Ref rate{defs::system::kTypeId, 0, defs::system::kStatusRateHz};
    const auto hz = client.get(std::span{&rate, 1}).values.front();
    if (hz < 1 || hz > 100) { throw Error(ErrorKind::Protocol, "invalid device status rate"); }
    const auto status = client.waitForFreshStatus(milliseconds((1000 + hz - 1) / hz));
    std::vector<std::string> guards;
    if (status.arm_state != kDisarmed) { guards.emplace_back("device must be disarmed"); }
    if (info.flags & kSafeMode) { guards.emplace_back("device is in safe mode. Use --allow-safe-mode to override"); }
    if (status.flags & kDirty) { guards.emplace_back("device has unsaved edits. Use --discard-pending to discard them"); }
    if (info.link_trial_ms) { guards.emplace_back("a link trial is active. Confirm it or let it revert"); }
    if (!take_lease)
    {
        if (const auto holder = otherLeaseHolder(client.session())) { guards.push_back(leaseMessage(*holder)); }
    }
    if (client.session().generation() != snapshot.generation)
    {
        throw Error(ErrorKind::Protocol, "device rebooted while computing the config diff");
    }
    auto data = toJson(*plan);
    data["guards"] = guards;
    auto text = configDiffText(plan->diff);
    if (plan->reboot_required) { text += "Changes require a reboot.\n"; }
    for (const auto &guard : guards) { text += "Apply guard: " + guard + '\n'; }
    return {std::move(data), std::move(text), {}};
}

void requireStableLink(Client &client)
{
    const auto link = linkState(client);
    if (link.trial() || link.changed())
    {
        throw Error(ErrorKind::Rejected, "serial link change pending or in trial. Complete the link workflow with reboot and link-confirm");
    }
}

void requireSameDevice(const DeviceInfo &info, const protocol::DeviceId &id)
{
    if (info.device_id != id) { throw Error(ErrorKind::Rejected, "a different device answered after reboot"); }
}

bool retryBootRead(const Error &error)
{
    return error.kind == ErrorKind::Timeout || error.kind == ErrorKind::Connection || error.boot_changed ||
           (error.kind == ErrorKind::Rejected && error.detail == static_cast<uint8_t>(defs::Detail::DeviceOffline));
}

std::shared_ptr<const DeviceSnapshot> waitForBoot(Session &session, uint64_t generation,
                                                  const std::string &endpoint, const SessionOptions &options,
                                                  const protocol::DeviceId &id, milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    auto remaining = [&] { return std::chrono::duration_cast<milliseconds>(deadline - Clock::now()); };
    // A serial adapter or agent connection can survive the reboot. In that
    // case keep it, particularly if the agent lease is still attached to it.
    if (options.agent || endpoint.starts_with("serial://"))
    {
        const auto serial_reconnect = Clock::now() + 2s;
        while (remaining() > 0ms)
        {
            try
            {
                Client client(session);
                if (session.generation() != generation)
                {
                    const auto info = client.info();
                    requireSameDevice(info, id);
                    return DeviceModel(client).snapshotShared();
                }
                client.waitForFreshStatus(std::clamp(remaining(), 1ms, 100ms));
            }
            catch (const Error &error)
            {
                if (!retryBootRead(error)) { throw; }
                if (error.kind == ErrorKind::Connection) { break; }
            }
            if (!options.agent && Clock::now() >= serial_reconnect) { break; }
        }
    }
    session.close();
    for (;;)
    {
        const auto budget = remaining();
        if (budget <= 0ms) { break; }
        auto reconnect = options;
        reconnect.read_retries = 0;
        // Opening TCP, the agent handshake, and GET_INFO each have their own
        // timeout. Reserve a share of the remaining wait for each operation.
        const auto attempt = std::max(1ms, budget / 3);
        reconnect.timeout = std::min({options.timeout, attempt, 500ms});
        reconnect.detect_timeout = std::min(options.detect_timeout, attempt);
        try
        {
            Session next(endpoint, reconnect);
            Client client(next);
            const auto info = client.info();
            requireSameDevice(info, id);
            if (!(info.flags & kPendingReboot)) { return DeviceModel(client).snapshotShared(); }
        }
        catch (const Error &error)
        {
            if (!retryBootRead(error)) { throw; }
        }
        if (remaining() > 0ms) { std::this_thread::sleep_for(std::min(remaining(), 50ms)); }
    }
    throw Error(ErrorKind::Timeout, "timed out waiting for the device to reboot. Check config diff before retrying");
}

ConfigCommandResult applyFile(Client &client, const DeviceSnapshot &snapshot, const DeviceConfig &config,
                              const Arguments &args, const std::string &endpoint, const SessionOptions &options)
{
    auto result = applyConfig(client, snapshot, config, args.config, args.apply);
    auto error = result.error;
    if (!error && !result.ok()) { error.emplace(ErrorKind::Usage, "invalid configuration"); }
    std::optional<ConfigVerifyResult> reboot_verification;
    bool rebooted = false;
    if (result.ok() && result.saved && result.reboot_required && args.reboot)
    {
        try
        {
            requireStableLink(client);
            if (client.session().generation() != snapshot.generation)
            {
                throw Error(ErrorKind::Rejected, "device rebooted before the requested reboot. Check config diff");
            }
            // REBOOT is a mutation. A missing or malformed reply never warrants
            // resending it, and SAVE has already finished.
            std::optional<Error> uncertain_reboot;
            try
            {
                client.system(static_cast<uint8_t>(defs::SystemOp::Reboot));
                rebooted = true;
            }
            catch (const Error &failure)
            {
                if (!args.wait || !failure.outcome_unknown) { throw; }
                uncertain_reboot = failure;
            }
            result.pending_reboot.reset();
            if (args.wait)
            {
                std::shared_ptr<const DeviceSnapshot> after;
                try
                {
                    after = waitForBoot(client.session(), snapshot.generation, endpoint, options,
                                        snapshot.info.device_id, args.wait_timeout);
                }
                catch (Error &failure)
                {
                    if (uncertain_reboot)
                    {
                        failure.outcome_unknown = true;
                        failure.setMessage(std::string(uncertain_reboot->what()) + ". " + failure.what());
                    }
                    throw;
                }
                requireSameDevice(after->info, snapshot.info.device_id);
                rebooted = true;
                result.pending_reboot = (after->info.flags & kPendingReboot) != 0;
                reboot_verification = verifyConfig(*after, config, args.config, true, snapshot.diagnostics);
                if (*result.pending_reboot || !reboot_verification->ok())
                {
                    error.emplace(ErrorKind::Rejected, "configuration verification after reboot failed");
                }
            }
        }
        catch (const Error &failure)
        {
            error = failure;
            if (failure.outcome_unknown || failure.boot_changed) { result.pending_reboot.reset(); }
        }
    }

    auto data = toJson(result);
    data["rebooted"] = rebooted;
    data["post_reboot_verification"] = toJson(reboot_verification);
    auto text = result.diff ? configDiffText(*result.diff) : std::string{};
    text += configIssuesText(result.issues);
    text += "Completed operations: " + std::to_string(result.completed_operations) + '\n';
    text += std::string("Saved: ") + (result.saved ? "yes\n" : "no\n");
    text += std::string("Pending reboot: ") + (!result.pending_reboot ? "unknown\n" : *result.pending_reboot ? "yes\n" : "no\n");
    text += std::string("Reboot accepted: ") + (rebooted ? "yes\n" : "no\n");
    if (result.rollback != ConfigRollbackState::NotNeeded)
    {
        text += "Rollback: " + data["rollback"].get<std::string>() + '\n';
    }
    if (result.rollback_error) { text += "Rollback error: " + std::string(result.rollback_error->what()) + '\n'; }
    if (const auto &verify = reboot_verification ? reboot_verification : result.verification)
    {
        text += configVerifyText(*verify);
    }
    for (const auto &warning : result.warnings) { text += "Warning: " + warning + '\n'; }
    if (error && error->outcome_unknown)
    {
        const auto notice = "The outcome is unknown. Run config diff before retrying.";
        text += std::string(notice) + '\n';
        data["warnings"].push_back(notice);
    }
    if (!error && result.pending_reboot.value_or(false) && !rebooted)
    {
        const auto reminder = !result.saved && result.reboot_required
            ? "Run save before rebooting to activate the staged configuration."
            : "Run reboot to activate the saved configuration.";
        text += std::string(reminder) + '\n';
        data["reboot_hint"] = reminder;
    }
    return {std::move(data), std::move(text), std::move(error)};
}
} // namespace

ConfigCommandResult runConfig(const std::vector<std::string> &command, const std::string &endpoint,
                              const SessionOptions &options, bool take_lease, bool json)
{
    const auto args = parseArguments(command);
    DeviceConfig config;
    if (args.command != Command::Export && args.command != Command::Schema)
    {
        auto input = parseConfigYaml(readFile(args.file));
        if (!input) { return invalid(input.error()); }
        config = std::move(*input);
    }
    Session session(endpoint, options);
    Client client(session);
    if (args.command == Command::Apply)
    {
        if (args.reboot) { requireStableLink(client); }
        if (take_lease) { agentLeaseTake(session); }
    }
    const auto snapshot = DeviceModel(client).snapshotShared();
    if (args.command == Command::Export || args.command == Command::Schema) { return exportFile(args, *snapshot, json); }
    if (args.command == Command::Validate)
    {
        const auto issues = validateConfig(*snapshot, config, args.config);
        if (!issues.empty()) { return invalid(issues); }
        return {{{"valid", true}}, "Configuration is valid.\n", {}};
    }
    if (args.command == Command::Diff) { return diffFile(client, *snapshot, config, args, take_lease); }
    if (const auto holder = otherLeaseHolder(session))
    {
        throw Error(ErrorKind::Rejected, leaseMessage(*holder), static_cast<uint8_t>(defs::Result::Busy),
                    static_cast<uint8_t>(defs::Detail::LeaseRequired));
    }
    return applyFile(client, *snapshot, config, args, endpoint, options);
}
} // namespace cli

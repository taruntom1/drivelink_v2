#pragma once

#include "drivelink/protocol/sha256.hpp"
#include "drivelink/protocol/wire_codec.hpp"

namespace drivelink::protocol {

enum class TaskKind : uint8_t { Main, LinkRx, LinkTx, Diag, Timer, Config, Loop };
inline constexpr uint8_t kFixedTaskCount = static_cast<uint8_t>(TaskKind::Loop);
inline constexpr uint8_t kMaxTaskStats = kFixedTaskCount + 8;
inline constexpr int8_t kUnknownPlacement = -2;
inline constexpr std::array<const char *, kFixedTaskCount> kFixedTaskNames{
    "main", "uart_rx", "uart_tx", "diag", "esp_timer", "core_cfg"};

struct TaskPlacement {
    int8_t requested = kUnknownPlacement;
    int8_t initial = kUnknownPlacement;
    int8_t initial_cpu = kUnknownPlacement;
    int8_t effective = kUnknownPlacement;
    int8_t cpu = kUnknownPlacement;
};

struct TaskStats {
    TaskKind kind{};
    uint8_t loop = 255;
    uint32_t free_stack = 0;
    TaskPlacement placement;
};

inline void writeTaskStats(wire::Writer &w, const TaskStats &row)
{
    w.appendU8(static_cast<uint8_t>(row.kind));
    w.appendU8(row.loop);
    w.appendU32Le(row.free_stack);
    w.appendU8(static_cast<uint8_t>(row.placement.requested));
    w.appendU8(static_cast<uint8_t>(row.placement.initial));
    w.appendU8(static_cast<uint8_t>(row.placement.initial_cpu));
    w.appendU8(static_cast<uint8_t>(row.placement.effective));
    w.appendU8(static_cast<uint8_t>(row.placement.cpu));
}

inline bool readTaskStats(wire::Reader &r, TaskStats &row)
{
    row.kind = static_cast<TaskKind>(r.readU8());
    row.loop = r.readU8();
    row.free_stack = r.readU32Le();
    row.placement = {static_cast<int8_t>(r.readU8()), static_cast<int8_t>(r.readU8()),
                     static_cast<int8_t>(r.readU8()), static_cast<int8_t>(r.readU8()), static_cast<int8_t>(r.readU8())};
    return r.ok() && row.kind <= TaskKind::Loop && ((row.kind == TaskKind::Loop) == (row.loop != 255));
}

enum class CrashKind : uint8_t { Reset, Panic, Watchdog };
struct CrashRecord {
    uint8_t reset_reason = 0;
    CrashKind kind = CrashKind::Reset;
    uint8_t cpu = 255;
    uint32_t pc = 0;
    uint32_t cause = 0;
    uint32_t address = 0;
    Sha256Digest elf_sha256{};
    std::array<char, 17> task{};
};

inline void writeCrashRecord(wire::Writer &w, const CrashRecord &record)
{
    w.appendU8(record.reset_reason);
    w.appendU8(static_cast<uint8_t>(record.kind));
    if (record.kind == CrashKind::Reset) { return; }
    w.appendU8(record.cpu);
    w.appendU32Le(record.pc);
    w.appendU32Le(record.cause);
    w.appendU32Le(record.address);
    w.appendBytes(record.elf_sha256.data(), record.elf_sha256.size());
    w.appendBytes(reinterpret_cast<const uint8_t *>(record.task.data()), record.task.size() - 1);
}

inline bool readCrashRecord(wire::Reader &r, CrashRecord &record)
{
    record = {};
    record.reset_reason = r.readU8();
    record.kind = static_cast<CrashKind>(r.readU8());
    if (record.kind == CrashKind::Reset) { return r.done(); }
    if (record.kind > CrashKind::Watchdog) { return false; }
    record.cpu = r.readU8();
    record.pc = r.readU32Le();
    record.cause = r.readU32Le();
    record.address = r.readU32Le();
    for (auto &byte : record.elf_sha256) { byte = r.readU8(); }
    for (size_t i=0;i<record.task.size()-1;++i) { record.task[i] = static_cast<char>(r.readU8()); }
    return r.done();
}

} // namespace drivelink::protocol

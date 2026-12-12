#include "core/core_link.hpp"
#include <algorithm>
#include "drivelink/protocol/time_codec.hpp"
#include "core/command_service.hpp"
#include "core/cpu_load.hpp"
#include "freertos/idf_additions.h"
#include "core_os/boot_info.hpp"
#include "core_os/clock.hpp"
#include "core_os/device_identity.hpp"
#include "core_os/periodic_task.hpp"
#include "drivelink/link.hpp"
#include "rtos_sync.hpp"
#include "esp_log.h"
#include "esp_system.h"
#include "diag.hpp"
#include "sdkconfig.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"

static const char *const TAG="core_link";
namespace core {
namespace msg=drivelink::protocol::defs::msg;
namespace {
using drivelink::link::Link;
using LinkResult = drivelink::link::Result;
using RxFrame = drivelink::link::RxFrame;
using CommandFrame = drivelink::link::FrameBuffer<CONFIG_UART_COMM_MAX_PAYLOAD>;

drivelink::protocol::DeviceId wireDeviceId(const core_os::DeviceIdentity& identity)
{
    drivelink::protocol::DeviceId result{};
    if (identity.id_size <= identity.id.size()) {
        result.assign(std::span{identity.id}.first(identity.id_size));
    }
    return result;
}
}
static_assert(CONFIG_UART_COMM_MAX_PAYLOAD>=defs::kDescriptorMinPayload,"receive limit cannot hold a complete descriptor");
struct CoreLink::Impl {
    Core &core; Link &uart; CommandService service;
    std::array<uint8_t, CONFIG_CORE_COMMAND_QUEUE_DEPTH * CommandFrame::storage_bytes> queue_bytes{};
    rtos_util::Queue queue{queue_bytes, CommandFrame::storage_bytes};
    drivelink::link::CallbackRegistration registration;
    drivelink::link::CallbackRegistration disarm_registration;
    drivelink::link::CallbackRegistration time_registration;
    std::array<drivelink::link::CallbackRegistration, defs::kCmdGroupChannelCount> command_registrations;
    std::array<uint8_t, kGroupStreamBytes> group_stream{};
    std::array<uint8_t, kCaptureDoneEventBytes> event{};
    core_os::PeriodicTask task;
    CommandFrame frame{};
    std::array<uint8_t,CONFIG_UART_COMM_MAX_PAYLOAD> reply{};
    std::array<uint8_t,19 + 5*kMaxLoops> status{};
    CpuLoadSampler cpu;
    uint16_t counter=0;
    int64_t next_status=0;
    bool valid=false;
    Impl(Core &c, Link &u, const core_os::DeviceIdentity& identity) : core(c), uart(u),
        service(c,{identity.firmware_version, identity.build_id.data(), CONFIG_UART_COMM_MAX_PAYLOAD,
#ifdef CONFIG_CORE_BENCH_CRASH
        true
#else
        false
#endif
        ,static_cast<uint8_t>(std::min<int>(CONFIG_CORE_COMMAND_QUEUE_DEPTH,drivelink::protocol::kOtaWindow)),wireDeviceId(identity),true}) {}
    void run() {
        if (queue.receive(&frame)) {
            const auto n=service.handle({frame.payload.data(), frame.header.len},reply);
            auto err=uart.sendCommand(msg::kCoreResponse,reply.data(),n);
            for(unsigned i=0;err==LinkResult::NoMemory && i<100;++i) {
                rtos_util::delayTicks(1);err=uart.sendCommand(msg::kCoreResponse,reply.data(),n);
            }
            if(err!=LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
            const auto after=service.takeAfterReply();
            if(after!=AfterReply::None && err==LinkResult::Ok) {
                if(uart.waitTxIdle(1000)!=LinkResult::Ok) { ESP_LOGE(TAG,"TX drain timed out; reboot cancelled");return; }
                if(after==AfterReply::Crash) { esp_system_abort("bench crash command"); }
                if(after==AfterReply::CommitAndReboot && !core.ota().commit().ok()) {
                    ESP_LOGE(TAG,"OTA selection failed; reboot cancelled, query OTA STATUS");return;
                }
                if (after == AfterReply::RebootToLoader) {
                    REG_SET_BIT(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
                }
                core_os::reboot();
            }
        }
        if (const auto n=captureDoneEvent(core,event); n) {
            // Events are reliable frames: the command pool, retried briefly.
            auto err=uart.sendCommand(msg::kCoreEvent,event.data(),n);
            for(unsigned i=0;err==LinkResult::NoMemory && i<100;++i) { rtos_util::delayTicks(1);err=uart.sendCommand(msg::kCoreEvent,event.data(),n); }
            if(err!=LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
        }
        for (size_t i=0; i<core.loopCapacity(); ++i) {
            const auto n=testgenDoneEvent(core,event); if (!n) { break; }
            auto err=uart.sendCommand(msg::kCoreEvent,event.data(),n);
            for(unsigned retry=0;err==LinkResult::NoMemory && retry<100;++retry) { rtos_util::delayTicks(1);err=uart.sendCommand(msg::kCoreEvent,event.data(),n); }
            if(err!=LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
        }
        for (size_t i=0;i<core.groups().capacity(GroupKind::Subscription);++i) {
            const auto n=core.groups().takeStream(static_cast<uint8_t>(i),group_stream);
            if (n) {
                const auto err=uart.sendData(static_cast<uint8_t>(defs::kSubGroupChannelFirst+i),group_stream.data(),n);
                if(err!=LinkResult::Ok && err!=LinkResult::Timeout) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
            }
        }
        const auto now=core_os::nowUs();
        if(core.serviceLink(now)) {
            // Unconfirmed link trial: the report has left or never will.
            ESP_LOGE(TAG,"link trial not confirmed; rebooting to the confirmed link");
            (void)uart.waitTxIdle(1000);core_os::reboot();
        }
        if(now<next_status) { return; }
        const Ref rate{0,0,3};uint32_t hz=10;
        core.params().get({&rate,1},{&hz,1});
        next_status=now+1000000/hz;
        drivelink::protocol::wire::Writer w(status.data(),status.size());
        w.appendU8(drivelink::protocol::core_wire::kVersion);w.appendU8(0);w.appendU16Le(counter++);w.appendU64Le(static_cast<uint64_t>(now));
        w.appendU8(static_cast<uint8_t>(core.armStatus()));
        w.appendU8((core.armStatus()==ArmStatus::Fault?1:0)|(core.blocksArm()?2:0)|
            (core.pendingReboot()?4:0)|(core.nvsDirty()?8:0)|(core.safeMode()?32:0)|captureStatusBits(core)|testgenStatusBits(core));
        w.appendU8(diag::activeErrorCount());
        std::array<uint8_t,2> load{255,255};
#if CONFIG_CORE_STATUS_CPU_LOAD && CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER && !CONFIG_FREERTOS_SMP && !CONFIG_FREERTOS_UNICORE
        load=cpu.sample(static_cast<uint32_t>(now),{
            static_cast<uint32_t>(ulTaskGetIdleRunTimeCounterForCore(0)),
            static_cast<uint32_t>(ulTaskGetIdleRunTimeCounterForCore(1))});
#endif
        w.appendU8(load[0]);w.appendU8(load[1]);
        w.appendU8(static_cast<uint8_t>(core.loopCount()));
        for(size_t i=0;i<core.loopCapacity();++i) {
            const auto *loop=core.loopAt(i);if (!loop) { continue; }
            w.appendU8(loop->id());w.appendU32Le(loop->stats().overruns);
        }
        w.appendU8(static_cast<uint8_t>(core.lastDisarmReason()));
        const auto err=uart.sendData(msg::kStatusStream,status.data(),w.size());
        if(err!=LinkResult::Ok && err!=LinkResult::Timeout) { ESP_LOGW(TAG,"status send failed: %d",static_cast<int>(err)); }
    }
};
CoreLink::CoreLink(Core &core, Link &uart)
    : m_impl(std::make_unique<Impl>(core, uart, core_os::deviceIdentity()))
{
    const auto& identity = core_os::deviceIdentity();
    if (identity.error != core_os::kOk || identity.id_size == 0 || identity.id_size > identity.id.size()) {
        ESP_LOGE(TAG, "factory MAC read: %s", esp_err_to_name(identity.error));
        return;
    }
    if (uart.maxPayload() != CONFIG_UART_COMM_MAX_PAYLOAD) {
        ESP_LOGE(TAG, "Unexpected core link payload capacity");
        return;
    }
    auto &d = *m_impl;
    auto err=uart.openStream(msg::kStatusStream,d.status.size());
    if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"status setup: %d",static_cast<int>(err));return; }
    auto *impl=&d;
    err=uart.registerCallback(msg::kTimeRequest, [impl](const RxFrame &f) {
        const auto rx=static_cast<uint64_t>(core_os::nowUs());
        uint16_t id=0;
        if (!drivelink::protocol::time_wire::decodeRequest(f.payload,f.len,id)) {
            DIAG_COUNT(diag::codes::core::kBadTimeRequest); return;
        }
        std::array<uint8_t,drivelink::protocol::time_wire::kResponseBytes> reply{};
        const auto n=drivelink::protocol::time_wire::response(reply.data(),reply.size(),{id,rx,0});
        if (impl->uart.sendCommand(msg::kTimeResponse,reply.data(),n,true)!=LinkResult::Ok) {
            DIAG_COUNT(diag::codes::core::kResponseDropped);
        }
    }, d.time_registration);
    if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"time callback: %d",static_cast<int>(err));return; }
    err=uart.registerCallback(msg::kDisarm, [impl](const RxFrame &f) {
        std::array<uint8_t, 6> reply{};
        const auto n = fastDisarm(impl->core, {f.payload, f.len}, reply);
        if (impl->uart.sendCommand(msg::kCoreResponse, reply.data(), n) != LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
    }, d.disarm_registration);
    if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"disarm callback: %d",static_cast<int>(err));return; }
    for (size_t i=0;i<core.groups().capacity(GroupKind::Subscription);++i) {
        err=uart.openStream(static_cast<uint8_t>(defs::kSubGroupChannelFirst+i),12+4*core.groups().entryCapacity());
        if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"group stream setup: %d",static_cast<int>(err));return; }
    }
    for (size_t i=0;i<core.groups().capacity(GroupKind::Command);++i) {
        err=uart.registerCallback(static_cast<uint8_t>(defs::kCmdGroupChannelFirst+i),
            [impl,i](const RxFrame &f) {
                impl->core.groups().receiveCommand(static_cast<uint8_t>(i),{f.payload,f.len},core_os::nowUs());
            },d.command_registrations[i]);
        if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"group callback setup: %d",static_cast<int>(err));return; }
    }
    err=uart.registerCallback(msg::kCoreCommand,[impl](const RxFrame &f) {
        if (f.len >= 4 && f.payload[2] == static_cast<uint8_t>(defs::Family::System) &&
            f.payload[3] == static_cast<uint8_t>(defs::SystemOp::Disarm)) {
            std::array<uint8_t, 6> reply{};
            const auto n=fastDisarm(impl->core, {f.payload, f.len}, reply);
            if(impl->uart.sendCommand(msg::kCoreResponse,reply.data(),n)!=LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
            return;
        }
        if (impl->queue.send(f.storage)) { return; }
        DIAG_COUNT(diag::codes::core::kCommandDropped);
        drivelink::protocol::core_wire::Header h;
        drivelink::protocol::wire::Reader r(f.payload,f.len);
        drivelink::protocol::core_wire::decodeHeader(r,h);
        uint8_t out[6]{};drivelink::protocol::wire::Writer w(out,sizeof(out));
        drivelink::protocol::core_wire::response(w,h,Result::Busy,Detail::StagingBusy);
        if(impl->uart.sendCommand(msg::kCoreResponse,out,w.size())!=LinkResult::Ok) { DIAG_COUNT(diag::codes::core::kResponseDropped); }
    },d.registration);
    if(err!=LinkResult::Ok) { ESP_LOGE(TAG,"core callback: %d",static_cast<int>(err));return; }
    const auto task_error=d.task.start("core_cfg",CONFIG_CORE_COMMAND_TASK_STACK,CONFIG_CORE_COMMAND_TASK_PRIO,0,1000,
        [](void *ctx,uint32_t) { static_cast<Impl *>(ctx)->run(); },impl);
    if (task_error != core_os::kOk) { ESP_LOGE(TAG, "core task: %s", esp_err_to_name(task_error)); return; }
    d.valid=true;
}
CoreLink::~CoreLink() { m_impl->time_registration.reset(); m_impl->disarm_registration.reset();for(auto &r:m_impl->command_registrations) { r.reset(); } m_impl->registration.reset();m_impl->task.stop();}
size_t CoreLink::ramBytes() {
    return sizeof(Impl)+CONFIG_CORE_COMMAND_TASK_STACK+Link::streamSlotBytes(sizeof(Impl::status));
}
bool CoreLink::isValid() const { return m_impl->valid; }
uint32_t CoreLink::stackHighWater() const { return m_impl->task.stackHighWaterMark(); }
}

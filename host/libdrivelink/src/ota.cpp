#include "drivelink/client.hpp"
#include "drivelink/protocol/ota_image.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <thread>

namespace drivelink {
namespace p=protocol;
namespace {
using p::wire::Reader;using p::wire::Writer;
constexpr uint8_t kFamily=static_cast<uint8_t>(p::defs::Family::Ota);
uint8_t op(p::defs::OtaOp value) { return static_cast<uint8_t>(value); }
[[noreturn]] void malformed() { throw Error(ErrorKind::Protocol,"malformed OTA response"); }
void empty(const Reply &reply) { if (!reply.body.empty()) { malformed(); } }
void checkReply(const Reply &reply,uint8_t operation) {
    if (reply.result) {
        if (reply.detail==static_cast<uint8_t>(p::defs::Detail::OtaOffset)) {
            Reader r(reply.body.data(),reply.body.size());const auto offset=r.readU32Le();if (!r.done()) { malformed(); }
            throw DeviceError("OTA offset/data rejected; expected offset "+std::to_string(offset),reply.result,reply.detail,kFamily,operation);
        }
        if (reply.detail==static_cast<uint8_t>(p::defs::Detail::OtaBackend)) {
            Reader reader(reply.body.data(),reply.body.size());
            const auto category=reader.readU8();
            const auto raw=reader.readI32Le();
            const auto stage=reader.readU8();
            if (!reader.done() || !category || category>9 || !stage || stage>8 || !raw) { malformed(); }
            throw DeviceError("OTA backend failed at stage "+std::to_string(stage)+" (category "+
                              std::to_string(category)+", error "+std::to_string(raw)+")",reply.result,reply.detail,kFamily,operation);
        }
        empty(reply);throw DeviceError("OTA operation refused",reply.result,reply.detail,kFamily,operation);
    }
    if (reply.detail) { malformed(); }
}
uint32_t next(const Reply &reply,uint8_t operation) {
    checkReply(reply,operation);Reader r(reply.body.data(),reply.body.size());const auto n=r.readU32Le();
    if (!r.done()) { malformed(); }return n;
}
Bytes writeBody(uint32_t offset,std::span<const uint8_t> bytes) {
    if (bytes.empty() || bytes.size()>p::kOtaChunkBytes) { throw Error(ErrorKind::Usage,"OTA chunk must be 1..512 bytes"); }
    Bytes body(6+bytes.size());Writer w(body.data(),body.size());w.appendU32Le(offset);w.appendU16Le(static_cast<uint16_t>(bytes.size()));
    for (auto b:bytes) { w.appendU8(b); }return body;
}
}
Bytes readOtaImage(const std::string &path) {
    // CLI and GUI strings are UTF-8. Use native wide paths on Windows rather
    // than interpreting those bytes through the process ANSI code page.
    const std::u8string utf8(path.begin(), path.end());
    std::ifstream f(std::filesystem::path(utf8),std::ios::binary|std::ios::ate);
    if (!f) { throw Error(ErrorKind::Usage,"cannot open OTA image"); }
    const auto size=f.tellg();if (size<=0 || size>UINT32_MAX) { throw Error(ErrorKind::Usage,"OTA image size is out of range"); }
    Bytes bytes(static_cast<size_t>(size));f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(bytes.data()),size)) { throw Error(ErrorKind::Usage,"cannot read OTA image"); }
    p::AppDescriptor desc;
    if (!p::otaImageDescriptor(bytes,desc)) { throw Error(ErrorKind::Usage,"invalid DriveLink application image"); }
    return bytes;
}
OtaStatus Client::otaStatus() try
{
    const auto reply=m_session.request(kFamily,op(p::defs::OtaOp::Status));checkReply(reply,6);
    Reader r(reply.body.data(),reply.body.size());
    const auto state=r.readU8(),running=r.readU8(),selected=r.readU8(),pending=r.readU8();
    const auto size=r.readU32Le(),offset=r.readU32Le(),capacity=r.readU32Le();
    const auto chunk=r.readU16Le();const auto window=r.readU8();const auto category=r.readU8();
    const auto error=r.readI32Le();const auto stage=r.readU8();
    p::Sha256Digest digest{},elf{};for (auto &b:digest) { b=r.readU8(); }for (auto &b:elf) { b=r.readU8(); }
    if (!r.done() || state>3 || running>1 || selected>1 || pending>1 ||
        offset>size || (!capacity && state!=3) || !chunk || chunk>p::kOtaChunkBytes ||
        chunk+10U>m_session.maxPayload() ||
        !window || window>p::kOtaWindow || category>9 || stage>8 || (state==3 && (!stage || !category || !error)) ||
        (state!=3 && (stage || category || error))) { malformed(); }
    return {state,running,selected,bool(pending),size,offset,capacity,chunk,window,
            error,stage,digest,elf,static_cast<p::defs::ErrorCategory>(category)};
} catch(Error &e) { contextualize(e,9,6,false);throw; }
uint32_t Client::otaBegin(uint32_t size,const p::Sha256Digest &digest) try
{
    Bytes body(36);Writer w(body.data(),body.size());w.appendU32Le(size);for (auto b:digest) { w.appendU8(b); }
    const auto offset=next(m_session.request(kFamily,op(p::defs::OtaOp::Begin),body),1);
    if (offset>size) { malformed(); }return offset;
} catch(Error &e) { contextualize(e,9,1,true);throw; }
uint32_t Client::otaWrite(uint32_t offset,std::span<const uint8_t> bytes) try
{
    const auto n=next(m_session.request(kFamily,op(p::defs::OtaOp::Write),writeBody(offset,bytes)),2);
    if (offset>UINT32_MAX-bytes.size() || n<offset+bytes.size()) { malformed(); }return n;
} catch(Error &e) { contextualize(e,9,2,true);throw; }
OperationResult Client::otaFinish() try
{ const auto r=m_session.request(kFamily,op(p::defs::OtaOp::Finish));checkReply(r,3);empty(r);return {}; } catch(Error &e) { contextualize(e,9,3,true);throw; }
OperationResult Client::otaAbort() try
{ const auto r=m_session.request(kFamily,op(p::defs::OtaOp::Abort));checkReply(r,4);empty(r);return {}; } catch(Error &e) { contextualize(e,9,4,true);throw; }
OperationResult Client::otaConfirm() try
{ const auto r=m_session.request(kFamily,op(p::defs::OtaOp::Confirm));checkReply(r,5);empty(r);return {}; } catch(Error &e) { contextualize(e,9,5,true);throw; }
OtaStatus Client::otaUpload(std::span<const uint8_t> image,uint8_t window,const std::function<bool(const OtaProgress &)> &progress) {
    p::AppDescriptor desc;
    if (!window || window>p::kOtaWindow || image.size()>UINT32_MAX || !p::otaImageDescriptor(image,desc)) {
        throw Error(ErrorKind::Usage,"invalid OTA image/window");
    }
    const auto device=info();
    if (desc.mcu_kind!=device.platform.mcu_kind || desc.board_id!=device.platform.board_id) {
        throw Error(ErrorKind::Usage,"OTA image targets a different MCU or board");
    }
    const auto digest=p::sha256(image);const auto size=static_cast<uint32_t>(image.size());
    auto status=otaStatus();
    if (status.pending_confirm==true || (status.state!=0 && status.state!=1)) {
        throw Error(ErrorKind::Rejected,"OTA is not ready; inspect ota-status and confirm or abort explicitly");
    }
    if (status.capacity<size) { throw Error(ErrorKind::Usage,"image exceeds device OTA capacity"); }
    window=std::min(window,status.window);
    const auto chunk_bytes=status.chunk_bytes;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::minutes(5);
    bool attempted=false, unresolved=false;
    auto verify=[&](const OtaStatus &s,uint32_t lower,uint32_t upper) {
        const auto offset=s.offset;
        if ((s.state!=1 && s.state!=2) || s.size!=size || s.sha256!=digest || offset<lower || offset>upper) {
            throw Error(ErrorKind::Protocol,"OTA state changed during upload; outcome uncertain");
        }
        return offset;
    };
    try {
        if (status.state==1) { (void)verify(status,0,size); }
        attempted=true;uint32_t offset=0;
        try { offset=otaBegin(size,digest); }
        catch (const Error &e) {
            if (e.kind!=ErrorKind::Timeout) { throw; }
            unresolved=e.outcome_unknown;status=otaStatus();offset=verify(status,0,size);unresolved=false;
        }
        unsigned retries=0;uint32_t resent=0;
        while (offset<size) {
            if (std::chrono::steady_clock::now()>deadline) { throw Error(ErrorKind::Timeout,"OTA upload deadline exceeded"); }
            if (progress && !progress({offset,size,resent})) { throw Error(ErrorKind::Usage,"OTA upload cancelled"); }
            std::array<Bytes,p::kOtaWindow> bodies;uint32_t end=offset;size_t count=0;
            for (;count<window && end<size;++count) {
                const auto n=std::min<size_t>(chunk_bytes,size-end);bodies[count]=writeBody(end,image.subspan(end,n));end+=static_cast<uint32_t>(n);
            }
            bool reconcile=false;
            try {
                const auto replies=m_session.otaWriteBatch({bodies.data(),count});
                for (size_t i=0;i<replies.size();++i) {
                    const auto &reply=replies[i];
                    if (reply.result==static_cast<uint8_t>(p::defs::Result::Busy) &&
                        reply.detail==static_cast<uint8_t>(p::defs::Detail::StagingBusy)) { empty(reply);reconcile=true;continue; }
                    if (reply.result==static_cast<uint8_t>(p::defs::Result::InvalidArgument) &&
                        reply.detail==static_cast<uint8_t>(p::defs::Detail::OtaOffset)) {
                        Reader r(reply.body.data(),reply.body.size());const auto expected=r.readU32Le();
                        if (!r.done() || expected<offset || expected>end) { malformed(); }reconcile=true;continue;
                    }
                    const auto n=next(reply,2);const auto chunk_end=std::min<uint32_t>(end,offset+static_cast<uint32_t>((i+1)*chunk_bytes));
                    if (n<chunk_end || n>end) { malformed(); }
                }
            } catch (Error &e) {
                contextualize(e,kFamily,2,true);
                if (e.kind!=ErrorKind::Timeout) { throw; }
                unresolved=e.outcome_unknown;reconcile=true;
            }
            const auto current=reconcile ? verify(otaStatus(),offset,end) : end;
            unresolved=false;
            if (current==offset && ++retries>5) { throw Error(ErrorKind::Timeout,"OTA upload made no progress"); }
            if (current!=offset) { retries=0; }
            // Chunks past the acknowledged offset go out again with identical data.
            if (current<end) { resent+=(end-current+chunk_bytes-1U)/chunk_bytes; }
            offset=current;
            if (reconcile) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        }
        if (progress && !progress({size,size,resent})) { throw Error(ErrorKind::Usage,"OTA upload cancelled"); }
        try { (void)otaFinish(); }
        catch (const Error &e) {
            if (e.kind!=ErrorKind::Timeout) { throw; }
            unresolved=e.outcome_unknown;
            status=otaStatus();(void)verify(status,size,size);if (status.state!=2) { throw; }
            unresolved=false;
        }
        status=otaStatus();(void)verify(status,size,size);
        if (status.state!=2) { malformed(); }return status;
    } catch (const Error &e) {
        std::string message=e.what();
        if (attempted) {
            try { (void)otaAbort();message+="; update aborted"; }
            catch (...) { message+="; cleanup uncertain: reconnect and inspect ota-status; use ota-abort before reboot"; }
        }
        // Preserve all context (including DeviceError dynamic type) while adding cleanup evidence.
        if(const auto *device=dynamic_cast<const DeviceError *>(&e)) {
            auto error=*device;error.outcome_unknown|=unresolved;error.setMessage(message);throw error;
        }
        auto error=e;error.outcome_unknown|=unresolved;error.setMessage(message);throw error;
    }
}
}

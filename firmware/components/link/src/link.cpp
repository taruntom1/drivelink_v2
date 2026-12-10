#include "drivelink/link.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

#include "core_os/clock.hpp"
#include "drivelink/protocol/framing.hpp"
#include "drivelink/protocol/gen/registry.hpp"
#include "drivelink/protocol/scanner.hpp"
#include "drivelink/protocol/time_codec.hpp"
#include "link_log.hpp"
#include "rtos_sync.hpp"
#include "stoppable_task.hpp"

namespace drivelink::link {
namespace {

constexpr uint32_t kWorkerWaitMs = 100;

struct StreamSlot {
    explicit StreamSlot(size_t capacity_bytes) : capacity(capacity_bytes)
    {
        for (auto& buffer : buffers) {
            buffer = std::make_unique<uint8_t[]>(capacity);
        }
    }

    const size_t capacity;
    rtos_util::TimedMutex mutex;
    std::array<std::unique_ptr<uint8_t[]>, 2> buffers;
    std::array<size_t, 2> lengths{};
    int ready = -1;              // guarded by mutex
    std::atomic<int> sending{-1}; // TX sets under mutex and clears after writing
};

struct Command {
    size_t size = 0;
    bool stamp_time = false;
};

struct ReceiveCounters {
    std::atomic<uint32_t> crc_errors{0};
    std::atomic<uint32_t> header_crc_errors{0};
    std::atomic<uint32_t> timeouts{0};
    std::atomic<uint32_t> uart_errors{0};
    std::atomic<uint32_t> overflows{0};
    std::atomic<uint32_t> length_errors{0};
    std::atomic<uint32_t> discarded_bytes{0};
};

} // namespace

struct Link::Impl {
    Impl(std::unique_ptr<ByteTransport> device, const Config& config)
        : transport(std::move(device)),
          max_payload(config.max_payload),
          max_frame(protocol::frameSize(max_payload)),
          receive_bytes(sizeof(FrameHeader) + max_payload),
          command_depth(config.command_depth),
          commands(std::make_unique<Command[]>(command_depth)),
          command_bytes(std::make_unique<uint8_t[]>(command_depth * max_frame)),
          free_storage(std::make_unique<uint8_t[]>(command_depth)),
          ready_storage(std::make_unique<uint8_t[]>(command_depth)),
          free_commands({free_storage.get(), command_depth}, sizeof(uint8_t)),
          ready_commands({ready_storage.get(), command_depth}, sizeof(uint8_t)),
          receive_storage(std::make_unique<uint8_t[]>(config.receive_depth * receive_bytes)),
          receive_queue({receive_storage.get(), config.receive_depth * receive_bytes}, receive_bytes),
          rx_frame(std::make_unique<uint8_t[]>(receive_bytes)),
          tx_frame(std::make_unique<uint8_t[]>(max_frame)),
          scanner(max_payload)
    {
        for (size_t i = 0; i < command_depth; ++i) {
            const auto index = static_cast<uint8_t>(i);
            (void)free_commands.send(&index);
        }
    }

    ~Impl()
    {
        rx_task.stop();
        tx_task.stop();
        for (auto& slot : stream_slots) {
            delete slot.load(std::memory_order_relaxed);
        }
    }

    void runRx();
    void runTx();
    void publishCounters();

    std::unique_ptr<ByteTransport> transport;
    const size_t max_payload;
    const size_t max_frame;
    const size_t receive_bytes;
    const size_t command_depth;
    std::unique_ptr<Command[]> commands;
    std::unique_ptr<uint8_t[]> command_bytes;
    std::unique_ptr<uint8_t[]> free_storage;
    std::unique_ptr<uint8_t[]> ready_storage;
    rtos_util::Queue free_commands;
    rtos_util::Queue ready_commands;
    std::unique_ptr<uint8_t[]> receive_storage;
    rtos_util::Queue receive_queue;
    std::unique_ptr<uint8_t[]> rx_frame;
    std::unique_ptr<uint8_t[]> tx_frame;
    std::array<std::atomic<StreamSlot*>, protocol::kStreamChannelCount> stream_slots{};
    rtos_util::RecursiveMutex callback_mutex;
    std::array<std::shared_ptr<RxCallback>, 256> callbacks{};
    size_t active_registrations = 0;
    protocol::Scanner scanner;
    ReceiveCounters counters;
    std::atomic<uint32_t> stream_skipped{0};
    rtos_util::StoppableTask rx_task;
    rtos_util::StoppableTask tx_task;
    std::atomic<bool> valid{false};
};

void Link::Impl::publishCounters()
{
    const auto& current = scanner.counters();
    if (current.crc_errors != counters.crc_errors.load(std::memory_order_relaxed)) {
        LINK_LOGW("uart_parser", "CRC mismatch (%lu so far), resyncing",
                  static_cast<unsigned long>(current.crc_errors));
    }
    if (current.header_crc_errors != counters.header_crc_errors.load(std::memory_order_relaxed)) {
        LINK_LOGW("uart_parser", "Header CRC mismatch (%lu so far), resyncing",
                  static_cast<unsigned long>(current.header_crc_errors));
    }
    if (current.length_errors != counters.length_errors.load(std::memory_order_relaxed)) {
        LINK_LOGW("uart_parser", "Payload length above max %u (%lu so far), resyncing",
                  static_cast<unsigned>(max_payload), static_cast<unsigned long>(current.length_errors));
    }
    counters.crc_errors.store(current.crc_errors, std::memory_order_relaxed);
    counters.header_crc_errors.store(current.header_crc_errors, std::memory_order_relaxed);
    counters.length_errors.store(current.length_errors, std::memory_order_relaxed);
    counters.timeouts.store(current.timeouts, std::memory_order_relaxed);
    counters.discarded_bytes.store(current.discarded_bytes, std::memory_order_relaxed);
}

void Link::Impl::runRx()
{
    auto last_byte = rtos_util::ticksNow();
    const auto stale_timeout = rtos_util::ticksForMs(kWorkerWaitMs);
    const auto fill = [this, &last_byte] {
        size_t space = 0;
        auto* data = scanner.writable(space);
        const size_t count = space == 0 ? 0 : transport->read({data, space});
        if (count != 0) {
            scanner.commit(count);
            last_byte = rtos_util::ticksNow();
        }
        return count;
    };

    while (!rx_task.stopRequested()) {
        switch (transport->waitForReceive(kWorkerWaitMs)) {
        case ReceiveEvent::Overflow:
            counters.overflows.fetch_add(1, std::memory_order_relaxed);
            break;
        case ReceiveEvent::LineError:
            counters.uart_errors.fetch_add(1, std::memory_order_relaxed);
            break;
        case ReceiveEvent::Wake:
            break;
        }

        while (!rx_task.stopRequested()) {
            (void)fill();
            protocol::Scanner::Frame frame;
            if (!scanner.next(frame)) {
                if (fill() != 0) {
                    continue;
                }
                if (scanner.buffered() != 0 && rtos_util::ticksNow() - last_byte >= stale_timeout) {
                    if (scanner.buffered() >= protocol::kStartLen) {
                        LINK_LOGW("uart_parser", "Incomplete frame (have %u bytes), dropping",
                                  static_cast<unsigned>(scanner.buffered()));
                    }
                    (void)scanner.dropStale();
                    continue;
                }
                publishCounters();
                break;
            }

            const FrameHeader header{static_cast<uint16_t>(frame.len), frame.msg_type, 0};
            auto* payload = rx_frame.get() + sizeof(header);
            std::memcpy(rx_frame.get(), &header, sizeof(header));
            if (frame.len != 0) {
                std::memcpy(payload, frame.payload, frame.len);
            }
            publishCounters();
            {
                std::lock_guard lock(callback_mutex);
                // Keep the callable alive if it unregisters itself. Copying
                // the owner avoids copying and allocating for large captures.
                const auto callback = callbacks[header.msg_type];
                if (callback) {
                    (*callback)({header.msg_type, header.len, payload, rx_frame.get()});
                    continue;
                }
            }
            if (!receive_queue.send(rx_frame.get())) {
                LINK_LOGW("uart_comm", "RX queue full, dropping frame msg_type=0x%02X", header.msg_type);
            }
        }
    }
}

void Link::Impl::runTx()
{
    const auto worker_wait = rtos_util::ticksForMs(kWorkerWaitMs);
    while (!tx_task.stopRequested()) {
        tx_task.waitForNotification(worker_wait);
        uint8_t index = 0;
        while (ready_commands.receive(&index)) {
            auto& command = commands[index];
            auto* bytes = command_bytes.get() + static_cast<size_t>(index) * max_frame;
            if (!command.stamp_time || protocol::time_wire::stampFrame(
                    bytes, command.size, static_cast<uint64_t>(core_os::nowUs()))) {
                if (!transport->write({bytes, command.size})) {
                    LINK_LOGE("uart_comm", "command write failed");
                }
            }
            command.stamp_time = false;
            (void)free_commands.send(&index);
        }

        for (size_t i = 0; i < stream_slots.size(); ++i) {
            auto* slot = stream_slots[i].load(std::memory_order_acquire);
            if (slot == nullptr || !slot->mutex.tryLock(worker_wait)) {
                continue;
            }
            const int taken = std::exchange(slot->ready, -1);
            if (taken >= 0) {
                slot->sending.store(taken);
            }
            slot->mutex.unlock();
            if (taken < 0) {
                continue;
            }

            const auto channel = static_cast<uint8_t>(protocol::kStreamMin + i);
            const size_t size = protocol::encodeFrame(tx_frame.get(), max_frame, channel,
                                                       slot->buffers[taken].get(), slot->lengths[taken]);
            if (size != 0) {
                (void)transport->write({tx_frame.get(), size});
            }
            slot->sending.store(-1);
        }
    }
}

Link::Link(std::unique_ptr<ByteTransport> transport, const Config& config)
{
    if (!transport || config.max_payload == 0 || config.max_payload > protocol::kMaxPayload ||
        config.command_depth == 0 || config.command_depth > std::numeric_limits<uint8_t>::max() ||
        config.receive_depth == 0 || config.receive_depth > std::numeric_limits<size_t>::max() /
            (sizeof(FrameHeader) + config.max_payload)) {
        return;
    }
    auto impl = std::make_unique<Impl>(std::move(transport), config);
    auto* state = impl.get();
    if (state->rx_task.start(config.rx.name, config.rx.stack_bytes, config.rx.priority,
                            [state] { state->runRx(); }) != 0) {
        LINK_LOGE("uart_comm", "Failed to create RX task");
        return;
    }
    if (state->tx_task.start(config.tx.name, config.tx.stack_bytes, config.tx.priority,
                            [state] { state->runTx(); }) != 0) {
        LINK_LOGE("uart_comm", "Failed to create TX task");
        return;
    }
    state->valid = true;
    m_impl = std::move(impl);
}

Link::~Link()
{
    if (!m_impl) {
        return;
    }
    m_impl->valid = false;
    std::lock_guard lock(m_impl->callback_mutex);
    if (m_impl->active_registrations != 0) {
        LINK_LOGE("uart_comm", "Destroyed with active callback registrations");
        std::abort();
    }
}

bool Link::isValid() const { return m_impl && m_impl->valid; }
size_t Link::maxPayload() const { return m_impl ? m_impl->max_payload : 0; }

Result Link::sendCommand(uint8_t msg_type, const uint8_t* payload, size_t len, bool stamp_time)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    if ((!protocol::isCommand(msg_type) && !protocol::isResponse(msg_type) && !protocol::isEvent(msg_type)) ||
        len > m_impl->max_payload || (payload == nullptr && len != 0)) {
        return Result::InvalidArgument;
    }
    if (stamp_time) {
        protocol::time_wire::Response value;
        if (msg_type != protocol::defs::msg::kTimeResponse ||
            !protocol::time_wire::decodeResponse(payload, len, value)) {
            return Result::InvalidArgument;
        }
    }

    uint8_t index = 0;
    if (!m_impl->free_commands.receive(&index)) {
        LINK_LOGW("uart_comm", "TX command queue full, msg_type=0x%02X", msg_type);
        return Result::NoMemory;
    }
    auto* bytes = m_impl->command_bytes.get() + static_cast<size_t>(index) * m_impl->max_frame;
    const size_t size = protocol::encodeFrame(bytes, m_impl->max_frame, msg_type, payload, len);
    if (size == 0) {
        (void)m_impl->free_commands.send(&index);
        return Result::InvalidArgument;
    }
    m_impl->commands[index] = {size, stamp_time};
    // The ready queue can hold every command buffer.
    (void)m_impl->ready_commands.send(&index);
    m_impl->tx_task.notify();
    return Result::Ok;
}

Result Link::waitTxIdle(uint32_t timeout_ms)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    const auto start = rtos_util::ticksNow();
    const auto timeout = rtos_util::ticksForMs(timeout_ms);
    while (m_impl->free_commands.size() < m_impl->command_depth) {
        if (rtos_util::ticksNow() - start >= timeout) {
            return Result::Timeout;
        }
        rtos_util::delayTicks(1);
    }
    const auto elapsed = rtos_util::ticksNow() - start;
    return m_impl->transport->drain(elapsed < timeout ? rtos_util::msForTicks(timeout - elapsed) : 0);
}

size_t Link::streamSlotBytes(size_t max_len) { return sizeof(StreamSlot) + 2U * max_len; }

Result Link::openStream(uint8_t channel, size_t max_len)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    if (!protocol::isStream(channel) || max_len == 0 || max_len > m_impl->max_payload) {
        return Result::InvalidArgument;
    }
    auto slot = std::make_unique<StreamSlot>(max_len);
    StreamSlot* expected = nullptr;
    if (!m_impl->stream_slots[channel - protocol::kStreamMin].compare_exchange_strong(
            expected, slot.get(), std::memory_order_acq_rel)) {
        return Result::InvalidState;
    }
    (void)slot.release();
    return Result::Ok;
}

Result Link::sendData(uint8_t channel, const uint8_t* payload, size_t len)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    if (!protocol::isStream(channel)) {
        return Result::InvalidArgument;
    }
    auto* slot = m_impl->stream_slots[channel - protocol::kStreamMin].load(std::memory_order_acquire);
    if (slot == nullptr) {
        return Result::InvalidState;
    }
    if (len > slot->capacity || (payload == nullptr && len != 0)) {
        return Result::InvalidArgument;
    }
    if (!slot->mutex.tryLock()) {
        m_impl->stream_skipped.fetch_add(1, std::memory_order_relaxed);
        return Result::Timeout;
    }
    const int target = slot->sending.load() == 0 ? 1 : 0;
    if (len != 0) {
        std::memcpy(slot->buffers[target].get(), payload, len);
    }
    slot->lengths[target] = len;
    slot->ready = target;
    slot->mutex.unlock();
    m_impl->tx_task.notify();
    return Result::Ok;
}

Result Link::registerCallback(uint8_t msg_type, RxCallback callback, CallbackRegistration& registration)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    if (!callback) {
        return Result::InvalidArgument;
    }
    registration.reset();
    std::lock_guard lock(m_impl->callback_mutex);
    auto& slot = m_impl->callbacks[msg_type];
    if (slot) {
        return Result::InvalidState;
    }
    slot = std::make_shared<RxCallback>(std::move(callback));
    ++m_impl->active_registrations;
    registration.m_impl = m_impl.get();
    registration.m_msg_type = msg_type;
    return Result::Ok;
}

Result Link::receiveStorage(void* frame, size_t capacity, uint32_t timeout_ms)
{
    if (!isValid()) {
        return Result::InvalidState;
    }
    if (capacity < m_impl->max_payload) {
        return Result::InvalidArgument;
    }
    const auto timeout = timeout_ms == UINT32_MAX ? rtos_util::kWaitForever : rtos_util::ticksForMs(timeout_ms);
    return m_impl->receive_queue.receive(frame, timeout) ? Result::Ok : Result::Timeout;
}

ErrorCounters Link::getErrorCounters() const
{
    if (!m_impl) {
        return {};
    }
    const auto& c = m_impl->counters;
    return {c.crc_errors.load(std::memory_order_relaxed),
            c.header_crc_errors.load(std::memory_order_relaxed),
            c.timeouts.load(std::memory_order_relaxed),
            c.uart_errors.load(std::memory_order_relaxed),
            c.overflows.load(std::memory_order_relaxed),
            c.length_errors.load(std::memory_order_relaxed),
            c.discarded_bytes.load(std::memory_order_relaxed),
            m_impl->stream_skipped.load(std::memory_order_relaxed)};
}

StackHighWater Link::stackHighWater() const
{
    return isValid() ? StackHighWater{m_impl->rx_task.stackHighWaterMark(), m_impl->tx_task.stackHighWaterMark()}
                     : StackHighWater{};
}

CallbackRegistration::~CallbackRegistration() { reset(); }

CallbackRegistration::CallbackRegistration(CallbackRegistration&& other) noexcept
    : m_impl(std::exchange(other.m_impl, nullptr)), m_msg_type(other.m_msg_type)
{
}

CallbackRegistration& CallbackRegistration::operator=(CallbackRegistration&& other) noexcept
{
    if (this != &other) {
        reset();
        m_impl = std::exchange(other.m_impl, nullptr);
        m_msg_type = other.m_msg_type;
    }
    return *this;
}

void CallbackRegistration::reset()
{
    if (m_impl != nullptr) {
        std::lock_guard lock(m_impl->callback_mutex);
        m_impl->callbacks[m_msg_type].reset();
        --m_impl->active_registrations;
        m_impl = nullptr;
    }
}

} // namespace drivelink::link

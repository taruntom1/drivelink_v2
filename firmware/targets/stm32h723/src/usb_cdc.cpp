#include "usb_cdc.hpp"

#include <atomic>
#include <memory>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "core_os/clock.hpp"
#include "core_os/device_identity.hpp"
#include "device/usbd_pvt.h"
#include "stm32h7xx.h"
#include "stm32h7xx_ll_bus.h"
#include "stm32h7xx_ll_gpio.h"
#include "stoppable_task.hpp"
#include "tusb.h"

namespace {

using namespace drivelink::link;
constexpr uint8_t kPort = 0;
constexpr uint8_t kCdcIn = 0x82;
constexpr TickType_t kIoWait = 2;

class UsbCdc final : public ByteTransport {
public:
    bool start();
    ~UsbCdc() override;

    Connection connection() const override { return m_connection.load(); }
    ReceiveEvent waitForReceive(uint32_t timeout_ms) override;
    size_t read(std::span<uint8_t> bytes) override { return readFor(connection(), bytes); }
    bool write(std::span<const uint8_t> bytes) override { return writeFor(connection(), bytes); }
    size_t readFor(Connection token, std::span<uint8_t> bytes) override;
    bool writeFor(Connection token, std::span<const uint8_t> bytes) override;
    Result drain(uint32_t timeout_ms) override;
    void invalidate();
    void mounted(bool mounted);
    void suspend();
    void resume();
    void wakeFromEvent(bool in_isr);
    void wakeRx() { xSemaphoreGive(m_rx_event); }
    uint32_t stackFreeBytes() const { return m_task.stackHighWaterMark(); }

private:
    bool open(Connection token) const { return (token & 1U) != 0 && token == connection(); }
    void run();

    std::atomic<Connection> m_connection{0}; // Odd values are configured connections.
    bool m_was_suspended = false; // TinyUSB callbacks and service task, under m_io.
    bool m_restart = false;
    bool m_mounted = false;
    rtos_util::TimedMutex m_io;
    StaticSemaphore_t m_usb_storage{};
    StaticSemaphore_t m_rx_storage{};
    SemaphoreHandle_t m_usb_event = xSemaphoreCreateBinaryStatic(&m_usb_storage);
    SemaphoreHandle_t m_rx_event = xSemaphoreCreateBinaryStatic(&m_rx_storage);
    rtos_util::StoppableTask m_task;
};

UsbCdc* owner = nullptr;
const tusb_rhport_init_t kUsbInit{.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};

bool configureUsb()
{
    PWR->CR3 |= PWR_CR3_USB33DEN;
    const auto start = core_os::nowUs();
    while ((PWR->CR3 & PWR_CR3_USB33RDY) == 0) {
        if (core_os::nowUs() - start > 100'000) {
            return false;
        }
    }
    LL_AHB4_GRP1_EnableClock(LL_AHB4_GRP1_PERIPH_GPIOA);
    (void)RCC->AHB4ENR;
    for (const auto pin : {LL_GPIO_PIN_11, LL_GPIO_PIN_12}) {
        LL_GPIO_SetAFPin_8_15(GPIOA, pin, LL_GPIO_AF_10);
        LL_GPIO_SetPinSpeed(GPIOA, pin, LL_GPIO_SPEED_FREQ_VERY_HIGH);
        LL_GPIO_SetPinPull(GPIOA, pin, LL_GPIO_PULL_NO);
        LL_GPIO_SetPinMode(GPIOA, pin, LL_GPIO_MODE_ALTERNATE);
    }
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_USB1OTGHS);
    (void)RCC->AHB1ENR;
    RCC->AHB1RSTR |= RCC_AHB1RSTR_USB1OTGHSRST;
    (void)RCC->AHB1RSTR;
    RCC->AHB1RSTR &= ~RCC_AHB1RSTR_USB1OTGHSRST;
    NVIC_ClearPendingIRQ(OTG_HS_IRQn);
    NVIC_SetPriority(OTG_HS_IRQn, configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY);
    return true;
}

bool UsbCdc::start()
{
    if (owner || !configureUsb()) {
        return false;
    }
    owner = this;
    if (!tusb_init(kPort, &kUsbInit) ||
        m_task.start("usb_cdc", 3072, tskIDLE_PRIORITY + 3, [this] { run(); }) != 0) {
        return false;
    }
    return true;
}

UsbCdc::~UsbCdc()
{
    m_task.stop();
    if (owner == this) {
        NVIC_DisableIRQ(OTG_HS_IRQn);
        (void)tusb_deinit(kPort);
        owner = nullptr;
    }
    vSemaphoreDelete(m_usb_event);
    vSemaphoreDelete(m_rx_event);
}

void UsbCdc::invalidate()
{
    auto old = m_connection.load();
    while (!m_connection.compare_exchange_weak(old, (old + 2U) & ~1U)) {
    }
}

void UsbCdc::wakeFromEvent(bool in_isr)
{
    if (in_isr) {
        BaseType_t wake = pdFALSE;
        xSemaphoreGiveFromISR(m_usb_event, &wake);
        portYIELD_FROM_ISR(wake);
    } else {
        xSemaphoreGive(m_usb_event);
    }
}

void UsbCdc::mounted(bool mounted_now)
{
    m_mounted = mounted_now;
    m_was_suspended = false;
    if (!mounted_now) {
        invalidate();
    }
}

void UsbCdc::suspend()
{
    m_was_suspended = m_mounted;
}

void UsbCdc::resume()
{
    // A suspended endpoint can still own a packet from the previous session.
    // Re-enumerate before publishing another connection.
    if (m_was_suspended) {
        m_restart = true;
    }
}

void UsbCdc::run()
{
    while (!m_task.stopRequested()) {
        (void)xSemaphoreTake(m_usb_event, pdMS_TO_TICKS(20));
        if (!m_io.tryLock(kIoWait)) {
            continue;
        }
        auto token = connection();
        tud_task_ext(0, false);
        if (m_restart) {
            m_restart = false;
            m_mounted = false;
            m_was_suspended = false;
            (void)tusb_deinit(kPort);
            m_io.unlock();
            vTaskDelay(pdMS_TO_TICKS(30));
            if (!tusb_init(kPort, &kUsbInit)) {
                __asm volatile("udf #0");
            }
            continue;
        }
        if ((token & 1U) == 0 && tud_cdc_ready() && !m_was_suspended) {
            // A reset IRQ can run while TinyUSB processes an earlier mount.
            // The compare also requires a hardware address after that reset.
            const auto* device = reinterpret_cast<volatile USB_OTG_DeviceTypeDef*>(
                USB1_OTG_HS_PERIPH_BASE + USB_OTG_DEVICE_BASE);
            if ((device->DCFG & USB_OTG_DCFG_DAD) != 0) {
                (void)m_connection.compare_exchange_strong(token, token | 1U);
            }
        }
        m_io.unlock();
        wakeRx();
    }
}

ReceiveEvent UsbCdc::waitForReceive(uint32_t timeout_ms)
{
    (void)xSemaphoreTake(m_rx_event, pdMS_TO_TICKS(timeout_ms));
    return ReceiveEvent::Wake;
}

size_t UsbCdc::readFor(Connection token, std::span<uint8_t> bytes)
{
    if (!open(token) || !m_io.tryLock(kIoWait)) {
        return 0;
    }
    const size_t count = open(token) ? tud_cdc_read(bytes.data(), bytes.size()) : 0;
    m_io.unlock();
    return open(token) ? count : 0;
}

bool UsbCdc::writeFor(Connection token, std::span<const uint8_t> bytes)
{
    if (!open(token) || !m_io.tryLock(kIoWait)) {
        return false;
    }
    const bool written = open(token) && tud_cdc_write_available() >= bytes.size() &&
                         tud_cdc_write(bytes.data(), bytes.size()) == bytes.size();
    if (written) {
        (void)tud_cdc_write_flush();
    }
    m_io.unlock();
    return written && open(token);
}

Result UsbCdc::drain(uint32_t timeout_ms)
{
    const auto token = connection();
    const auto start = xTaskGetTickCount();
    while (open(token)) {
        if (m_io.tryLock()) {
            const bool idle = tud_cdc_write_available() == CFG_TUD_CDC_TX_BUFSIZE &&
                              !usbd_edpt_busy(kPort, kCdcIn);
            m_io.unlock();
            if (idle && open(token)) {
                return Result::Ok;
            }
        }
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) {
            return Result::Timeout;
        }
        vTaskDelay(1);
    }
    return Result::Io;
}

} // namespace

std::unique_ptr<ByteTransport> target_stm32h723::startUsbCdc()
{
    (void)core_os::deviceIdentity();
    auto usb = std::make_unique<UsbCdc>();
    return usb->start() ? std::move(usb) : nullptr;
}

uint32_t target_stm32h723::usbStackFreeBytes()
{
    return owner ? owner->stackFreeBytes() : 0;
}

extern "C" void OTG_HS_IRQHandler()
{
    const auto pending = USB1_OTG_HS->GINTSTS & USB1_OTG_HS->GINTMSK;
    if (owner && (pending & (USB_OTG_GINTSTS_USBRST | USB_OTG_GINTSTS_USBSUSP |
                             USB_OTG_GINTSTS_DISCINT)) != 0) {
        owner->invalidate();
    }
    tusb_int_handler(kPort, true);
}

extern "C" void tud_event_hook_cb(uint8_t, uint32_t, bool in_isr)
{
    if (owner) {
        owner->wakeFromEvent(in_isr);
    }
}

extern "C" void tud_mount_cb() { owner->mounted(true); }
extern "C" void tud_umount_cb() { owner->mounted(false); }
extern "C" void tud_suspend_cb(bool) { owner->suspend(); }
extern "C" void tud_resume_cb() { owner->resume(); }
extern "C" void tud_cdc_rx_cb(uint8_t) { owner->wakeRx(); }

extern "C" uint32_t tusb_time_millis_api()
{
    return static_cast<uint32_t>(core_os::nowUs() / 1000);
}

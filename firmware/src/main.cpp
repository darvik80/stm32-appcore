//******************************************************************************
//*
//*     kernel::rtos microkernel for STM32F407VET6 (ABI 4).
//*
//*     Two cooperating threads — zero application protocols in firmware:
//*
//*       prio 0  net-driver - lwIP 2.2 (NO_SYS=1, raw API), sole owner of USART3
//*                            (DMA RX) and the netlink link to the ESP32-C3 that
//*                            bridges 802.3 frames to Wi-Fi.
//*       prio 1  app-loop   - cooperative EventLoop hosting every applet as a
//*                            firmware-resident component: the uart console, the
//*                            web stack, iot and coap, plus the optional
//*                            store/site/rpc/mqtt, 500 ms PD12 heartbeat and
//*                            IWDG kick. Boot-loop breaker (safe mode) is decided
//*                            at reset.
//*
//******************************************************************************

#include <cstdint>
#include <cstdio>
#include <malloc.h>

#include "chip.h"   // __WFI, NVIC_SystemReset
#include "board/board.h"
#include "board/device_secrets.h"
#include "board/flash_config.h"

#include "applet_config.h"
#include "driver/pin.h"
#if defined(STM32H743xx)
#include "driver/usb_cdc_h743.h"
#endif
#include "iot/iot_config.h"
#include "kernel/boot_guard.h"
#include "kernel/boot_policy.h"
#include "kernel/kernel_runtime.h"
#include "kernel/rtos.h"
#include "log.h"
#include "net/lwip_net_driver.h"
#include "net/net_link.h"
#include "service/applet_component.h"
#include "service/heartbeat_service.h"
#include "service/led_service.h"
#include "service/lua_config.h"
#if LUA_SUPPORT
#include "service/lua_service.h"
#endif
#if SDCARD_SUPPORT
#include "storage/card_fs.h"
#include "storage/sd_card.h"
#endif
#include "storage/flash_fs.h"
#include "storage/w25q16.h"
#include "tls/mbedtls_port.h"

extern "C" {
extern char _sidata;
extern char _sdata;
extern char _edata;
extern char _estack;
extern char _sccmram;
extern char _eccmram;
}

//------------------------------------------------------------------------------
// LED and applet services.
//------------------------------------------------------------------------------
#if defined(STM32H743xx)
/* PD12 is QUADSPI IO1 on the H743 board. */
LedService g_led_heartbeat("heartbeat-led", Pin(Pin::Port::E, 1), false);
#else
LedService g_led_heartbeat("heartbeat-led", Pin(Pin::Port::D, 12), false);
#endif
LedService g_led_web("web-led", Pin(Pin::Port::A, 1), true);
HeartbeatService g_heartbeat("heartbeat", g_led_heartbeat, kernel::event_loop(), 500u);

extern const AppletModule uart_applet_info;
extern const AppletModule http_applet_info;
#if STORE_SUPPORT
extern const AppletModule store_applet_info;
#endif
#if SITE_SUPPORT
extern const AppletModule site_applet_info;
#endif
#if RPC_SUPPORT
extern const AppletModule rpc_applet_info;
#endif
extern const AppletModule iot_applet_info;
extern const AppletModule coap_applet_info;
#if MQTT_SUPPORT
extern const AppletModule mqtt_applet_info;
#endif
AppletComponent g_uart_component(uart_applet_info, kernel::module_loader(), kernel::api());
AppletComponent g_http_component(http_applet_info, kernel::module_loader(), kernel::api());
#if STORE_SUPPORT
AppletComponent g_store_component(store_applet_info, kernel::module_loader(), kernel::api());
#endif
#if SITE_SUPPORT
AppletComponent g_site_component(site_applet_info, kernel::module_loader(), kernel::api());
#endif
#if RPC_SUPPORT
AppletComponent g_rpc_component(rpc_applet_info, kernel::module_loader(), kernel::api());
#endif
AppletComponent g_iot_component(iot_applet_info, kernel::module_loader(), kernel::api());
AppletComponent g_coap_component(coap_applet_info, kernel::module_loader(), kernel::api());
#if MQTT_SUPPORT
AppletComponent g_mqtt_component(mqtt_applet_info, kernel::module_loader(), kernel::api());
#endif
#if LUA_SUPPORT
LuaService g_lua_service(kernel::api());
#endif

//------------------------------------------------------------------------------
// Thread stacks (8-byte aligned).
//------------------------------------------------------------------------------
alignas(8) uint32_t g_net_stack[8192 / sizeof(uint32_t)];
alignas(8) uint32_t g_app_stack[16384 / sizeof(uint32_t)];  // Lua and LittleFS reads share this stack

//------------------------------------------------------------------------------
// Synchronization & shared drivers.
//------------------------------------------------------------------------------
kernel::rtos::Event net_rx_event;   ///< USART3 burst end (ISR) and client requests
kernel::rtos::Event app_event;      ///< Network events, UART/SWD loader RX, EventLoop wake-up

CCMRAM_BSS net::LwipNetDriver g_lwip_net(net_rx_event, app_event);

namespace {

uint32_t          g_min_free_ram    = 0xFFFFFFFFu;
uint32_t          g_last_ram_scan   = 0;
uintptr_t         g_ram_paint_top   = 0;

void iwdg_init_8s() noexcept
{
    // LSI ~32 kHz / 256 = 125 Hz; reload 1000 -> ~8.0 s timeout.
    IWDG->KR  = 0x5555u; // enable PR/RLR write
    IWDG->PR  = 6u;      // prescaler /256
    IWDG->RLR = 1000u;
    IWDG->KR  = 0xAAAAu; // reload
    IWDG->KR  = 0xCCCCu; // start IWDG
}

void iwdg_kick() noexcept
{
    IWDG->KR = 0xAAAAu;
}

#if defined(STM32H743xx)
// User SRAM on STM32H743: AXI 512 + SRAM1 128 + SRAM2 128 + SRAM3 32 + SRAM4 64.
// Heap and the stacks measured below live in AXI only. SRAM1..SRAM4 are unused,
// so they count as free. DTCM is the CCM metric. ITCM 64 KiB and backup SRAM
// 4 KiB are outside both fields. ST "1 MB" is TCM 192 + user SRAM 864.
constexpr uint32_t  kAxiSramBytes    = 512u * 1024u;
constexpr uint32_t  kUnusedSramBytes = (128u + 128u + 32u + 64u) * 1024u;
constexpr uint32_t  kTotalSramBytes  = kAxiSramBytes + kUnusedSramBytes;
constexpr uint32_t  kTotalCcmBytes   = 128u * 1024u;  // DTCM, CPU-only
constexpr uint32_t  kFlashTotalBytes = 2048u * 1024u;
#else
constexpr uint32_t  kUnusedSramBytes = 0u;
constexpr uint32_t  kTotalSramBytes  = 128u * 1024u;
constexpr uint32_t  kTotalCcmBytes   = 64u * 1024u;
constexpr uint32_t  kFlashTotalBytes = 512u * 1024u;
#endif
constexpr uintptr_t kFlashOrigin     = 0x08000000u;

const DeviceSecrets::Values kSecrets = DeviceSecrets::get();

uint32_t rtos_now_ms() noexcept
{
    return kernel::rtos::ticks_ms();
}

uint32_t measure_flash_used_bytes() noexcept
{
    const uintptr_t text_end = reinterpret_cast<uintptr_t>(&_sidata);
    const uintptr_t data_len = reinterpret_cast<uintptr_t>(&_edata) -
                               reinterpret_cast<uintptr_t>(&_sdata);
    return static_cast<uint32_t>((text_end - kFlashOrigin) + data_len);
}

uintptr_t reserved_bottom() noexcept
{
    return (heap_limit_addr() + 3u) & ~static_cast<uintptr_t>(3u);
}

uintptr_t isr_stack_low_addr() noexcept
{
    const uintptr_t top = g_ram_paint_top;
    uintptr_t p = reserved_bottom();
    while (p < top && *reinterpret_cast<volatile uint32_t*>(p) == kernel::rtos::kStackPattern) {
        p += 4u;
    }
    return p;
}

uint32_t process_stack_unused_bytes() noexcept
{
    return kernel::rtos::total_stack_unused_bytes();
}

uint32_t measure_free_ram_bytes() noexcept
{
    const uintptr_t msp = static_cast<uintptr_t>(__get_MSP());
    const struct mallinfo mi = mallinfo();
    const uint32_t heap_free = (mi.fordblks > 0) ? static_cast<uint32_t>(mi.fordblks) : 0u;
    return static_cast<uint32_t>(msp - heap_break_addr()) + heap_free
         + process_stack_unused_bytes() + kUnusedSramBytes;
}

uint32_t measure_min_free_ram_bytes() noexcept
{
    return static_cast<uint32_t>(isr_stack_low_addr() - heap_peak_addr())
         + process_stack_unused_bytes() + kUnusedSramBytes;
}

void probe_w25q16()
{
    w25q16::init();
    w25q16::release_power_down();

    w25q16::JedecId id{};
    const bool id_ok = w25q16::read_jedec_id(id);
    uint8_t dev_mfr = 0, dev_id = 0, sr1 = 0;
    const bool dev_ok = w25q16::read_device_id(dev_mfr, dev_id);
    const bool sr_ok  = w25q16::read_status1(sr1);

    if (!id_ok) {
        LOG_WARN("flash", "W25Q16: SPI transfer timed out (CS=PA15, SCK=PB3)");
        return;
    }
    LOG_INFO("flash", "W25Q16 probe: JEDEC %02X %02X %02X, device %02X %02X, SR1 %02X",
             id.manufacturer, id.memory_type, id.capacity,
             dev_ok ? dev_mfr : 0, dev_ok ? dev_id : 0, sr_ok ? sr1 : 0);

    if (id.manufacturer == w25q16::kExpectedId.manufacturer &&
        id.memory_type  == w25q16::kExpectedId.memory_type &&
        id.capacity     == w25q16::kExpectedId.capacity) {
        LOG_INFO("flash", "W25Q16 found (2 MiB)");
    } else if (id.manufacturer == 0xFF && id.memory_type == 0xFF && id.capacity == 0xFF) {
        LOG_WARN("flash", "W25Q16 silent: MISO stays high. Check CS (PA15), SO (PB4), VCC");
    } else {
        LOG_WARN("flash", "W25Q16: unexpected JEDEC, expected EF 40 15");
    }
}

#if SDCARD_SUPPORT
void probe_card_fs()
{
    sdcard::CardInfo card{};
    const cardfs::Result r = cardfs::mount_or_format_blank(card);

    if (r == cardfs::Result::NoCard) {
        LOG_WARN("fs", "microSD: init failed at %s", sdcard::last_error());
        return;
    }
    if (card.sectors != 0) {
        LOG_INFO("sd", "microSD: %s, %lu MiB, CID mfr %02X product %.5s serial %08lX",
                 card.type == sdcard::CardType::SdHc ? "SDHC/SDXC" : "SD (byte addressed)",
                 static_cast<unsigned long>(card.sectors / 2048u),
                 card.manufacturer, card.product, static_cast<unsigned long>(card.serial));
    }
    switch (r) {
    case cardfs::Result::Mounted:
        LOG_INFO("fs", "LittleFS mounted on microSD");
        break;
    case cardfs::Result::Formatted:
        LOG_INFO("fs", "blank card: LittleFS formatted and mounted");
        break;
    case cardfs::Result::ForeignData:
        LOG_WARN("fs", "card holds other data (sector 0 has 0x55AA), not formatted; format it explicitly");
        return;
    case cardfs::Result::Failed:
        LOG_WARN("fs", "LittleFS mount/format failed at %s", sdcard::last_error());
        return;
    case cardfs::Result::NoCard:
        return;
    }

    uint32_t used = 0, total = 0;
    if (cardfs::usage(used, total)) {
        LOG_INFO("fs", "blocks used %lu of %lu (4 KiB each)",
                 static_cast<unsigned long>(used), static_cast<unsigned long>(total));
    }

    char buf[32] = {};
    uint32_t len = 0;
    unsigned boots = 0;
    if (cardfs::read_file("boot.txt", buf, sizeof buf - 1, len)) {
        std::sscanf(buf, "boots %u", &boots);
    }
    ++boots;

    char out[32];
    const int n = std::snprintf(out, sizeof out, "boots %u\n", boots);
    if (n > 0 && cardfs::write_file("boot.txt", out, static_cast<uint32_t>(n))) {
        LOG_INFO("fs", "boot counter %u (boot.txt)", boots);
    } else {
        LOG_WARN("fs", "boot counter: write failed");
    }
}
#endif

void probe_flash_fs()
{
    w25q16::JedecId id{};
    const bool answered = w25q16::read_jedec_id(id);
    const bool genuine  = answered &&
                          id.manufacturer == w25q16::kExpectedId.manufacturer &&
                          id.memory_type  == w25q16::kExpectedId.memory_type &&
                          id.capacity     == w25q16::kExpectedId.capacity;
    if (!genuine) {
        LOG_WARN("flash", "volume skipped: W25Q16 did not answer its JEDEC ID");
        return;
    }

    const LfsVolume::Result result = flashfs::mount_or_format();
    if (result == LfsVolume::Result::Mounted || result == LfsVolume::Result::Formatted) {
        uint32_t used = 0, total = 0;
        flashfs::usage(used, total);
        LOG_INFO("flash", "%s: %lu of %lu blocks used (4 KiB each)",
                 result == LfsVolume::Result::Formatted ? "blank W25Q16 formatted as /flash/"
                                                        : "volume mounted at /flash/",
                 static_cast<unsigned long>(used), static_cast<unsigned long>(total));
        return;
    }
    if (result == LfsVolume::Result::ForeignData) {
        LOG_WARN("flash", "W25Q16 holds other data, not formatted; POST /format/flash erases it");
    } else {
        LOG_WARN("flash", "W25Q16 volume failed to mount");
    }
}

} // namespace

int main()
{
    board_init();
    setvbuf(stdout, nullptr, _IONBF, 0);

    DeviceConfig cfg{};
    if (FlashConfig::load(cfg)) {
        Log::set_level(cfg.log_level);
    } else {
        Log::set_level(LogLevel::Info);
    }

#if defined(STM32H743xx)
    const uint32_t rcc_csr = RCC->RSR;
    RCC->RSR |= RCC_RSR_RMVF;
    const char* reset_reason =
        (rcc_csr & RCC_RSR_IWDG1RSTF) ? "IWDG" :
        (rcc_csr & RCC_RSR_SFTRSTF) ? "SW" :
        (rcc_csr & RCC_RSR_PORRSTF) ? "POR" :
        (rcc_csr & RCC_RSR_PINRSTF) ? "PIN" : "OTHER";
    const bool watchdog_reset = (rcc_csr & RCC_RSR_IWDG1RSTF) != 0u;
    LOG_INFO("app", "kernel::rtos microkernel (ABI %u) on STM32H743VIT6 @ 400 MHz (reset=%s)",
             static_cast<unsigned>(KERNEL_ABI), reset_reason);
#else
    const uint32_t rcc_csr = RCC->CSR;
    RCC->CSR |= RCC_CSR_RMVF;
    const char* reset_reason =
        (rcc_csr & RCC_CSR_WDGRSTF) ? "IWDG" :
        (rcc_csr & RCC_CSR_SFTRSTF) ? "SW" :
        (rcc_csr & RCC_CSR_PORRSTF) ? "POR" :
        (rcc_csr & RCC_CSR_PADRSTF) ? "PIN" : "OTHER";
    const bool watchdog_reset = (rcc_csr & RCC_CSR_WDGRSTF) != 0u;
    LOG_INFO("app", "kernel::rtos microkernel (ABI %u) on STM32F407VET6 @ 168 MHz (reset=%s)",
             static_cast<unsigned>(KERNEL_ABI), reset_reason);
#endif
    if (watchdog_reset) {
        LOG_WARN("app", "recovered from hardware watchdog (IWDG) reset");
    }
    kernel::boot_guard::begin();  // before autostart: decides normal vs safe mode
#if defined(STM32H743xx)
    {
        volatile uint32_t* crumb = reinterpret_cast<volatile uint32_t*>(BKPSRAM_BASE + 64u);
        if (crumb[0] == 0x53444352u && (crumb[1] != 0u || crumb[3] != 0u)) {
            LOG_WARN("sd", "last stuck sd stage %lu lba %lu app stage %lu off %lu",
                     static_cast<unsigned long>(crumb[1]),
                     static_cast<unsigned long>(crumb[2]),
                     static_cast<unsigned long>(crumb[3]),
                     static_cast<unsigned long>(crumb[4]));
        }
    }
#endif
    LOG_INFO("app", "prio0=net-driver, prio1=app-loop (2 threads, all applets built-in)");
#if defined(STM32H743xx)
    LOG_INFO("usb", "USB-C CDC log on PA11/PA12, configured=%u", usb_cdc_configured() ? 1u : 0u);
#endif
#if NETLINK_TRANSPORT_SPI
    LOG_INFO("app", "netlink SPI2 slave: 8 KiB RX ring, DMA TX stream");
#else
    LOG_INFO("app", "netlink USART3 rx: DMA burst-end interrupt");
#endif

    probe_w25q16();
#if SDCARD_SUPPORT
    probe_card_fs();
#else
    LOG_INFO("fs", "microSD: support disabled in this build");
#endif
    probe_flash_fs();

    kernel::BoardCallbacks kcb{};
    kcb.reboot = [](uint32_t delay_ms) { kernel::rtos::sleep_ms(delay_ms); NVIC_SystemReset(); };
    kcb.metrics = [](KernelMetrics* out) {
        const uint32_t now = rtos_now_ms();
        if (now - g_last_ram_scan >= 1000u) {
            g_last_ram_scan = now;
            const uint32_t mf = measure_min_free_ram_bytes();
            if (mf < g_min_free_ram) g_min_free_ram = mf;
        }
        out->uptime_s           = now / 1000u;
        out->cpu_permille       = kernel::rtos::cpu_permille();
        out->free_ram_bytes     = measure_free_ram_bytes();
        out->min_free_ram_bytes = g_min_free_ram;
        out->total_ram_bytes    = kTotalSramBytes;
        out->flash_used_bytes   = measure_flash_used_bytes();
        out->flash_total_bytes  = kFlashTotalBytes;
    };
    kcb.ccm_metrics = [](KernelCcmMetrics* out) {
        out->ccm_used_bytes    = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(&_eccmram) - reinterpret_cast<uintptr_t>(&_sccmram));
        out->ccm_total_bytes   = kTotalCcmBytes;
        out->crypto_pool_bytes = cogitor::tls::tls_pool_total_bytes();
    };
    kcb.wifi_ssid    = []() -> const char* { return kSecrets.wifi_ssid; };
    kcb.wifi_pass    = []() -> const char* { return kSecrets.wifi_pass; };
    kcb.upload_token = []() -> const char* {
#ifdef WEB_UPLOAD_TOKEN
        return WEB_UPLOAD_TOKEN;
#else
        return "";
#endif
    };
    kcb.iot_host    = []() -> const char* { return kSecrets.iot_host; };
    kcb.iot_product = []() -> const char* { return kSecrets.iot_product; };
    kcb.iot_device  = []() -> const char* { return kSecrets.iot_device; };
    kcb.iot_token   = []() -> const char* { return kSecrets.iot_token; };
    kcb.iot_dtls  = []() -> int { return IOT_COAP_DTLS_VALUE ? 1 : 0; };
    kcb.iot_mqtts = []() -> int { return IOT_MQTT_TLS_VALUE ? 1 : 0; };
    kcb.web_led   = &g_led_web;
    kcb.app_wake  = &app_event;
    kernel::init_runtime(kcb, g_lwip_net);

    g_lwip_net.set_wifi_creds(kSecrets.wifi_ssid, kSecrets.wifi_pass);
    g_lwip_net.set_link_cb(
        [](bool up, const char* ip, void*) {
            if (!up) {
                kernel::event_loop().post(
                    [](void*) { kernel::event_loop().emit(KERNEL_EVT_NET_DOWN, nullptr); },
                    nullptr);
                return;
            }
            static char ip_copy[16];
            std::snprintf(ip_copy, sizeof ip_copy, "%s", ip ? ip : "");
            kernel::event_loop().post(
                [](void* p) { kernel::event_loop().emit(KERNEL_EVT_NET_UP, p); },
                ip_copy);
        },
        nullptr);

    // On-demand built-ins: autostart.txt, the console and iot start them with
    // load(); iot and the transports keep an exact load/unload lifecycle.
#if RPC_SUPPORT
    g_rpc_component.publish_on_demand();
#endif
    g_iot_component.publish_on_demand();
    g_coap_component.publish_on_demand();
#if MQTT_SUPPORT
    g_mqtt_component.publish_on_demand();
#endif

    // Built-in services: LED drivers first, then the heartbeat that toggles one,
    // then the always-on uart and web components that applets see as running.
    {
        kernel::ServiceManager& services = kernel::service_manager();
        services.add(g_led_heartbeat);
        services.add(g_heartbeat, 1u << 0);
        services.add(g_led_web);
        services.add(g_uart_component);              // slot 3
        services.add(g_http_component);              // slot 4
#if STORE_SUPPORT
        services.add(g_store_component, 1u << 4);    // needs http
#endif
#if SITE_SUPPORT
        services.add(g_site_component, 1u << 4);     // needs http
#endif
#if LUA_SUPPORT
        services.add(g_lua_service);                 // !LUA, lazy interpreter
#endif
        services.bring_up();
        const int8_t failed = services.failed_index();
        if (failed >= 0) {
            LOG_WARN("svc", "service '%s' failed to start (slot %u)",
                     services.name(static_cast<uint8_t>(failed)),
                     static_cast<unsigned>(failed));
        } else {
            LOG_INFO("svc", "%u services running", static_cast<unsigned>(services.count()));
        }
    }

    // Paint unused SRAM between heap limit and MSP for ISR watermark tracking.
    {
        const uintptr_t top = static_cast<uintptr_t>(__get_MSP());
        volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(reserved_bottom());
        __disable_irq();
        for (; reinterpret_cast<uintptr_t>(p) < top; ++p) {
            *p = kernel::rtos::kStackPattern;
        }
        __enable_irq();
        g_ram_paint_top = top;
    }
    g_min_free_ram = measure_min_free_ram_bytes();
    iwdg_init_8s();

    kernel::rtos::create_thread(0, [](void*) { g_lwip_net.run(); }, nullptr,
                                g_net_stack, sizeof(g_net_stack));
    kernel::rtos::create_thread(1, [](void*) {
        kernel::load_autostart();
        kernel::event_loop().timer_add(
            kernel::boot_policy::kHealthyMs, false,
            [](void*) { kernel::boot_guard::mark_healthy(); },
            nullptr);

        for (;;) {
            iwdg_kick();
            g_lwip_net.drain_events(kernel::net_mux());
            g_lwip_net.pump_peer_logs();
            const uint32_t wait_ms = kernel::event_loop().step();
            if (wait_ms > 0) {
                const uint32_t cap = wait_ms > 50u ? 50u : wait_ms;
                app_event.wait(cap);
            }
        }
    }, nullptr, g_app_stack, sizeof(g_app_stack));

    kernel::rtos::start();   // never returns
}

//------------------------------------------------------------------------------
extern "C" void USART3_IRQHandler()
{
    net::NetLink::uart_isr();
    net_rx_event.signal_isr();
}

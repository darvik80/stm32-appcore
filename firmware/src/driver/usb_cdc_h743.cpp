#include "driver/usb_cdc_h743.h"

#include <stdint.h>
#include <string.h>

#include "chip.h"
#include "driver/pin.h"

namespace {

constexpr uint32_t kUsbBase = USB2_OTG_FS_PERIPH_BASE;
constexpr uint16_t kEp0Mps = 64;
constexpr uint16_t kBulkMps = 64;
constexpr uint8_t kEpNotify = 1;
constexpr uint8_t kEpData = 2;

USB_OTG_GlobalTypeDef* const kUsb = USB2_OTG_FS;

USB_OTG_DeviceTypeDef* device()
{
    return reinterpret_cast<USB_OTG_DeviceTypeDef*>(kUsbBase + USB_OTG_DEVICE_BASE);
}

USB_OTG_INEndpointTypeDef* in_ep(uint8_t ep)
{
    return reinterpret_cast<USB_OTG_INEndpointTypeDef*>(
        kUsbBase + USB_OTG_IN_ENDPOINT_BASE + static_cast<uint32_t>(ep) * 0x20u);
}

USB_OTG_OUTEndpointTypeDef* out_ep(uint8_t ep)
{
    return reinterpret_cast<USB_OTG_OUTEndpointTypeDef*>(
        kUsbBase + USB_OTG_OUT_ENDPOINT_BASE + static_cast<uint32_t>(ep) * 0x20u);
}

volatile uint32_t* fifo(uint8_t ep)
{
    return reinterpret_cast<volatile uint32_t*>(
        kUsbBase + USB_OTG_FIFO_BASE + static_cast<uint32_t>(ep) * 0x1000u);
}

enum class Ep0State : uint8_t { Idle, DataIn, DataOut, StatusIn, StatusOut };

volatile bool g_configured = false;
Ep0State g_ep0 = Ep0State::Idle;
uint8_t g_setup[8];
const uint8_t* g_tx = nullptr;
uint16_t g_tx_left = 0;
uint16_t g_tx_total = 0;
uint8_t g_rx[64];
uint16_t g_rx_need = 0;
uint16_t g_rx_got = 0;
uint8_t g_pending_addr = 0xFF;
uint8_t g_line_coding[7] = {0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08};
uint8_t g_config = 0;

constexpr uint32_t kTxCap = 8192u;
constexpr uint32_t kRxCap = 512u;
uint8_t g_tx_buf[kTxCap];
volatile uint32_t g_tx_head = 0;
volatile uint32_t g_tx_tail = 0;
volatile bool g_tx_busy = false;
uint8_t g_cdc_rx[kRxCap];
volatile uint32_t g_cdc_rx_head = 0;
volatile uint32_t g_cdc_rx_tail = 0;
void (*g_cdc_rx_wake)(void*) = nullptr;
void* g_cdc_rx_ctx = nullptr;

const uint8_t kDeviceDesc[] = {
    18, 0x01,
    0x00, 0x02,
    0xEF, 0x02, 0x01,
    64,
    0xFE, 0xCA, 0x11, 0x40,
    0x00, 0x01,
    1, 2, 3,
    1,
};

const uint8_t kConfigDesc[] = {
    9, 0x02, 75, 0, 2, 1, 0, 0x80, 50,
    8, 0x0B, 0, 2, 0x02, 0x02, 0x01, 0,
    9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x01, 0x00, 1,
    4, 0x24, 0x02, 0x02,
    5, 0x24, 0x06, 0, 1,
    7, 0x05, 0x81, 0x03, 8, 0, 16,
    9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 0x05, 0x02, 0x02, 64, 0, 0,
    7, 0x05, 0x82, 0x02, 64, 0, 0,
};

uint8_t g_string_buf[64];

bool wait_mask(volatile uint32_t& reg, uint32_t mask, bool set)
{
    for (uint32_t i = 0; i < 1000000u; ++i) {
        const bool now = (reg & mask) != 0u;
        if (now == set) return true;
    }
    return false;
}

void delay_ahb(uint32_t cycles)
{
    while (cycles-- != 0u) __NOP();
}

void fifo_write(uint8_t ep, const uint8_t* data, uint16_t len)
{
    volatile uint32_t* const dfifo = fifo(ep);
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    uint16_t i = 0;
    while (i < len) {
        uint32_t word = 0;
        const uint16_t left = static_cast<uint16_t>(len - i);
        const uint16_t chunk = left > 4u ? 4u : left;
        memcpy(&word, data + i, chunk);
        *dfifo = word;
        i = static_cast<uint16_t>(i + chunk);
    }
    __set_PRIMASK(primask);
}

void fifo_read(uint8_t* data, uint16_t len)
{
    volatile uint32_t* const dfifo = fifo(0);
    uint16_t i = 0;
    while (i < len) {
        const uint32_t word = *dfifo;
        const uint16_t left = static_cast<uint16_t>(len - i);
        const uint16_t chunk = left > 4u ? 4u : left;
        memcpy(data + i, &word, chunk);
        i = static_cast<uint16_t>(i + chunk);
    }
}

void ep0_stall()
{
    in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_STALL;
    out_ep(0)->DOEPCTL |= USB_OTG_DOEPCTL_STALL;
    g_ep0 = Ep0State::Idle;
}

void ep0_arm_setup()
{
    out_ep(0)->DOEPTSIZ = (3u << USB_OTG_DOEPTSIZ_STUPCNT_Pos) | (1u << 19) | 24u;
    out_ep(0)->DOEPCTL |= USB_OTG_DOEPCTL_CNAK | USB_OTG_DOEPCTL_EPENA;
}

void ep0_start_in(const uint8_t* data, uint16_t len, uint16_t req_len)
{
    if (len > req_len) len = req_len;
    g_tx = data;
    g_tx_left = len;
    g_tx_total = len;
    g_ep0 = Ep0State::DataIn;

    const uint16_t packet = len > kEp0Mps ? kEp0Mps : len;
    const uint32_t pktcnt = packet == 0u ? 1u : 1u;
    in_ep(0)->DIEPTSIZ = (pktcnt << 19) | packet;
    in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_SODDFRM | USB_OTG_DIEPCTL_CNAK;
    in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_EPENA;
    if (packet != 0u) fifo_write(0, data, packet);
    g_tx += packet;
    g_tx_left = static_cast<uint16_t>(len - packet);
}

void ep0_status_in()
{
    g_ep0 = Ep0State::StatusIn;
    in_ep(0)->DIEPTSIZ = (1u << 19);
    /* H743 errata 2.25.7: ZLP IN needs SNAK, delay, EPENA, delay, then CNAK. */
    in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_SNAK | USB_OTG_DIEPCTL_SODDFRM;
    delay_ahb(20);
    in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_EPENA;
    delay_ahb(15);
    in_ep(0)->DIEPCTL = (in_ep(0)->DIEPCTL | USB_OTG_DIEPCTL_CNAK) & ~USB_OTG_DIEPCTL_SNAK;
}

void ep0_status_out()
{
    g_ep0 = Ep0State::StatusOut;
    out_ep(0)->DOEPTSIZ = (1u << 19) | kEp0Mps;
    out_ep(0)->DOEPCTL |= USB_OTG_DOEPCTL_SODDFRM | USB_OTG_DOEPCTL_CNAK | USB_OTG_DOEPCTL_EPENA;
}

void cdc_rx_push(const uint8_t* data, uint16_t len)
{
    bool stored = false;
    for (uint16_t i = 0; i < len; ++i) {
        if (g_cdc_rx_head - g_cdc_rx_tail >= kRxCap) break;
        g_cdc_rx[g_cdc_rx_head & (kRxCap - 1u)] = data[i];
        ++g_cdc_rx_head;
        stored = true;
    }
    if (stored && g_cdc_rx_wake) g_cdc_rx_wake(g_cdc_rx_ctx);
}

void cdc_tx_kick()
{
    if (!g_configured || g_tx_busy) return;
    const uint32_t avail = g_tx_head - g_tx_tail;
    if (avail == 0u) return;

    uint8_t packet[kBulkMps];
    const uint16_t n = avail > kBulkMps ? kBulkMps : static_cast<uint16_t>(avail);
    for (uint16_t i = 0; i < n; ++i) {
        packet[i] = g_tx_buf[(g_tx_tail + i) & (kTxCap - 1u)];
    }
    g_tx_tail += n;
    g_tx_busy = true;
    in_ep(kEpData)->DIEPTSIZ = (1u << 19) | n;
    in_ep(kEpData)->DIEPCTL |= USB_OTG_DIEPCTL_CNAK;
    in_ep(kEpData)->DIEPCTL |= USB_OTG_DIEPCTL_EPENA;
    fifo_write(kEpData, packet, n);
}

void open_data_eps()
{
    in_ep(kEpNotify)->DIEPCTL =
        USB_OTG_DIEPCTL_USBAEP | USB_OTG_DIEPCTL_SD0PID_SEVNFRM |
        (1u << USB_OTG_DIEPCTL_TXFNUM_Pos) | (3u << USB_OTG_DIEPCTL_EPTYP_Pos) | 8u;
    in_ep(kEpData)->DIEPCTL =
        USB_OTG_DIEPCTL_USBAEP | USB_OTG_DIEPCTL_SD0PID_SEVNFRM |
        (2u << USB_OTG_DIEPCTL_TXFNUM_Pos) | (2u << USB_OTG_DIEPCTL_EPTYP_Pos) | kBulkMps;
    out_ep(kEpData)->DOEPCTL =
        USB_OTG_DOEPCTL_USBAEP | USB_OTG_DOEPCTL_SD0PID_SEVNFRM |
        (2u << 18) | kBulkMps;
    out_ep(kEpData)->DOEPTSIZ = (1u << 19) | kBulkMps;
    out_ep(kEpData)->DOEPCTL |= USB_OTG_DOEPCTL_CNAK | USB_OTG_DOEPCTL_EPENA;
    device()->DAINTMSK |= (1u << kEpNotify) | (1u << kEpData) | (1u << (16u + kEpData));
}

void on_setup()
{
    const uint8_t type = g_setup[0];
    const uint8_t req = g_setup[1];
    const uint16_t value = static_cast<uint16_t>(g_setup[2] | (g_setup[3] << 8));
    const uint16_t index = static_cast<uint16_t>(g_setup[4] | (g_setup[5] << 8));
    const uint16_t length = static_cast<uint16_t>(g_setup[6] | (g_setup[7] << 8));
    (void)index;

    if ((type & 0x60u) == 0u) {
        if (req == 0x06u) {
            const uint8_t kind = static_cast<uint8_t>(value >> 8);
            const uint8_t id = static_cast<uint8_t>(value);
            if (kind == 0x01u) {
                ep0_start_in(kDeviceDesc, sizeof(kDeviceDesc), length);
                return;
            }
            if (kind == 0x02u) {
                ep0_start_in(kConfigDesc, sizeof(kConfigDesc), length);
                return;
            }
            if (kind == 0x03u) {
                if (id == 0u) {
                    g_string_buf[0] = 4;
                    g_string_buf[1] = 3;
                    g_string_buf[2] = 0x09;
                    g_string_buf[3] = 0x04;
                    ep0_start_in(g_string_buf, 4, length);
                    return;
                }
                const char* text = id == 1u ? "embed" : id == 2u ? "STM32H743 USB-C" : "H743";
                const uint8_t n = static_cast<uint8_t>(strlen(text));
                g_string_buf[0] = static_cast<uint8_t>(2u + n * 2u);
                g_string_buf[1] = 3;
                for (uint8_t i = 0; i < n; ++i) {
                    g_string_buf[2u + i * 2u] = static_cast<uint8_t>(text[i]);
                    g_string_buf[3u + i * 2u] = 0;
                }
                ep0_start_in(g_string_buf, g_string_buf[0], length);
                return;
            }
        } else if (req == 0x05u) {
            g_pending_addr = static_cast<uint8_t>(value & 0x7Fu);
            device()->DCFG = (device()->DCFG & ~USB_OTG_DCFG_DAD) |
                             (static_cast<uint32_t>(g_pending_addr) << USB_OTG_DCFG_DAD_Pos);
            ep0_status_in();
            return;
        } else if (req == 0x09u) {
            g_config = static_cast<uint8_t>(value);
            g_configured = g_config != 0u;
            if (g_configured) {
                open_data_eps();
                cdc_tx_kick();
            }
            ep0_status_in();
            return;
        } else if (req == 0x08u) {
            g_rx[0] = g_config;
            ep0_start_in(g_rx, 1, length);
            return;
        } else if (req == 0x00u) {
            g_rx[0] = 0;
            g_rx[1] = 0;
            ep0_start_in(g_rx, 2, length);
            return;
        } else if (req == 0x0Au) {
            g_rx[0] = 0;
            ep0_start_in(g_rx, 1, length);
            return;
        }
    } else if ((type & 0x61u) == 0x21u) {
        if (req == 0x20u && length == 7u) {
            g_rx_need = 7;
            g_rx_got = 0;
            g_ep0 = Ep0State::DataOut;
            out_ep(0)->DOEPTSIZ = (1u << 19) | 7u;
            out_ep(0)->DOEPCTL |= USB_OTG_DOEPCTL_CNAK | USB_OTG_DOEPCTL_EPENA;
            return;
        }
        if (req == 0x21u) {
            ep0_start_in(g_line_coding, sizeof(g_line_coding), length);
            return;
        }
        if (req == 0x22u) {
            ep0_status_in();
            return;
        }
    }

    ep0_stall();
    ep0_arm_setup();
}

void on_rxflvl()
{
    const uint32_t status = kUsb->GRXSTSP;
    const uint8_t ep = static_cast<uint8_t>(status & USB_OTG_GRXSTSP_EPNUM);
    const uint16_t bytes = static_cast<uint16_t>((status & USB_OTG_GRXSTSP_BCNT) >> USB_OTG_GRXSTSP_BCNT_Pos);
    const uint8_t pkt = static_cast<uint8_t>((status & USB_OTG_GRXSTSP_PKTSTS) >> USB_OTG_GRXSTSP_PKTSTS_Pos);

    if (pkt == 6u) {
        uint8_t setup[8] = {};
        fifo_read(setup, bytes > 8u ? 8u : bytes);
        if (bytes >= 8u) memcpy(g_setup, setup, 8);
        return;
    }
    if (pkt == 4u) {
        on_setup();
        return;
    }
    if (pkt == 2u) {
        if (ep == 0u && g_ep0 == Ep0State::DataOut) {
            const uint16_t room = static_cast<uint16_t>(sizeof(g_rx) - g_rx_got);
            const uint16_t take = bytes < room ? bytes : room;
            fifo_read(g_rx + g_rx_got, take);
            if (bytes > take) {
                uint8_t dump[64];
                fifo_read(dump, static_cast<uint16_t>(bytes - take));
            }
            g_rx_got = static_cast<uint16_t>(g_rx_got + take);
        } else if (ep == kEpData) {
            uint8_t packet[64];
            uint16_t left = bytes;
            while (left != 0u) {
                const uint16_t chunk = left > sizeof(packet) ? static_cast<uint16_t>(sizeof(packet)) : left;
                fifo_read(packet, chunk);
                cdc_rx_push(packet, chunk);
                left = static_cast<uint16_t>(left - chunk);
            }
        } else {
            uint8_t dump[64];
            uint16_t left = bytes;
            while (left != 0u) {
                const uint16_t chunk = left > sizeof(dump) ? static_cast<uint16_t>(sizeof(dump)) : left;
                fifo_read(dump, chunk);
                left = static_cast<uint16_t>(left - chunk);
            }
        }
        return;
    }
    if (pkt == 3u && ep == 0u && g_ep0 == Ep0State::DataOut && g_rx_got >= g_rx_need) {
        memcpy(g_line_coding, g_rx, 7);
        ep0_status_in();
    }
}

void on_in(uint8_t ep)
{
    USB_OTG_INEndpointTypeDef* const ie = in_ep(ep);
    const uint32_t irq = ie->DIEPINT;
    ie->DIEPINT = irq;
    if ((irq & USB_OTG_DIEPINT_XFRC) == 0u) return;
    if (ep == kEpData) {
        g_tx_busy = false;
        cdc_tx_kick();
        return;
    }
    if (ep != 0u) return;

    if (g_ep0 == Ep0State::DataIn) {
        if (g_tx_left != 0u) {
            const uint16_t packet = g_tx_left > kEp0Mps ? kEp0Mps : g_tx_left;
            in_ep(0)->DIEPTSIZ = (1u << 19) | packet;
            in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_CNAK;
            in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_EPENA;
            fifo_write(0, g_tx, packet);
            g_tx += packet;
            g_tx_left = static_cast<uint16_t>(g_tx_left - packet);
            return;
        }
        if (g_tx_total != 0u && (g_tx_total % kEp0Mps) == 0u) {
            g_tx_total = 0;
            in_ep(0)->DIEPTSIZ = (1u << 19);
            in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_SNAK;
            delay_ahb(20);
            in_ep(0)->DIEPCTL |= USB_OTG_DIEPCTL_EPENA;
            delay_ahb(15);
            in_ep(0)->DIEPCTL = (in_ep(0)->DIEPCTL | USB_OTG_DIEPCTL_CNAK) & ~USB_OTG_DIEPCTL_SNAK;
            return;
        }
        ep0_status_out();
        return;
    }
    if (g_ep0 == Ep0State::StatusIn) {
        if (g_pending_addr != 0xFFu) {
            device()->DCFG = (device()->DCFG & ~USB_OTG_DCFG_DAD) |
                             (static_cast<uint32_t>(g_pending_addr) << USB_OTG_DCFG_DAD_Pos);
            g_pending_addr = 0xFF;
        }
        g_ep0 = Ep0State::Idle;
        ep0_arm_setup();
    }
}

void on_out(uint8_t ep)
{
    USB_OTG_OUTEndpointTypeDef* const oe = out_ep(ep);
    const uint32_t irq = oe->DOEPINT;
    oe->DOEPINT = irq;
    if (ep == kEpData && (irq & USB_OTG_DOEPINT_XFRC) != 0u) {
        oe->DOEPTSIZ = (1u << 19) | kBulkMps;
        oe->DOEPCTL |= USB_OTG_DOEPCTL_CNAK | USB_OTG_DOEPCTL_EPENA;
        return;
    }
    if (ep == 0u && (irq & USB_OTG_DOEPINT_XFRC) != 0u && g_ep0 == Ep0State::StatusOut) {
        g_ep0 = Ep0State::Idle;
        ep0_arm_setup();
    }
}

void flush_fifos()
{
    (void)wait_mask(kUsb->GRSTCTL, USB_OTG_GRSTCTL_AHBIDL, true);
    kUsb->GRSTCTL = USB_OTG_GRSTCTL_TXFFLSH | (0x10u << USB_OTG_GRSTCTL_TXFNUM_Pos);
    (void)wait_mask(kUsb->GRSTCTL, USB_OTG_GRSTCTL_TXFFLSH, false);
    kUsb->GRSTCTL = USB_OTG_GRSTCTL_RXFFLSH;
    (void)wait_mask(kUsb->GRSTCTL, USB_OTG_GRSTCTL_RXFFLSH, false);
}

void usb_reset()
{
    g_configured = false;
    g_tx_busy = false;
    g_config = 0;
    g_ep0 = Ep0State::Idle;
    g_pending_addr = 0xFF;
    device()->DCFG &= ~USB_OTG_DCFG_DAD;
    for (uint8_t ep = 0; ep < 4u; ++ep) {
        in_ep(ep)->DIEPCTL |= USB_OTG_DIEPCTL_SNAK;
        out_ep(ep)->DOEPCTL |= USB_OTG_DOEPCTL_SNAK;
    }
    device()->DAINTMSK = 0x10001u;
    device()->DOEPMSK = USB_OTG_DOEPMSK_XFRCM | USB_OTG_DOEPMSK_STUPM;
    device()->DIEPMSK = USB_OTG_DIEPMSK_XFRCM;

    kUsb->GRXFSIZ = 128u;
    kUsb->DIEPTXF0_HNPTXFSIZ = (32u << 16) | 128u;
    kUsb->DIEPTXF[0] = (16u << 16) | 160u;
    kUsb->DIEPTXF[1] = (64u << 16) | 176u;
    flush_fifos();

    in_ep(0)->DIEPCTL = USB_OTG_DIEPCTL_USBAEP;
    out_ep(0)->DOEPCTL = USB_OTG_DOEPCTL_USBAEP;
    ep0_arm_setup();
}

bool core_reset()
{
    if (!wait_mask(kUsb->GRSTCTL, USB_OTG_GRSTCTL_AHBIDL, true)) return false;
    kUsb->GRSTCTL |= USB_OTG_GRSTCTL_CSRST;
    return wait_mask(kUsb->GRSTCTL, USB_OTG_GRSTCTL_CSRST, false);
}

} // namespace

extern "C" bool usb_cdc_init(void)
{
    /* HSE 25 MHz / 5 = 5 MHz, PLL3 VCO 480 MHz, Q / 10 = 48 MHz for USB. */
    RCC->CR &= ~RCC_CR_PLL3ON;
    if (!wait_mask(RCC->CR, RCC_CR_PLL3RDY, false)) return false;
    RCC->PLLCKSELR = (RCC->PLLCKSELR & ~RCC_PLLCKSELR_DIVM3) | (5u << RCC_PLLCKSELR_DIVM3_Pos);
    RCC->PLLCFGR = (RCC->PLLCFGR & ~(RCC_PLLCFGR_PLL3RGE | RCC_PLLCFGR_PLL3VCOSEL))
                 | (2u << RCC_PLLCFGR_PLL3RGE_Pos)
                 | RCC_PLLCFGR_DIVQ3EN;
    RCC->PLL3DIVR = (95u << RCC_PLL3DIVR_N3_Pos) | (9u << RCC_PLL3DIVR_Q3_Pos);
    RCC->CR |= RCC_CR_PLL3ON;
    if (!wait_mask(RCC->CR, RCC_CR_PLL3RDY, true)) return false;

    RCC->D2CCIP2R = (RCC->D2CCIP2R & ~RCC_D2CCIP2R_USBSEL) | RCC_D2CCIP2R_USBSEL_1;

    PWR->CR3 |= PWR_CR3_USB33DEN;
    if (!wait_mask(PWR->CR3, PWR_CR3_USB33RDY, true)) return false;

    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOAEN;
    RCC->AHB1ENR |= RCC_AHB1ENR_USB2OTGFSEN;
    /* H743 drops the FS PHY clock in WFI unless the unused ULPI sleep clock is off. */
    RCC->AHB1LPENR |= RCC_AHB1LPENR_USB2OTGFSLPEN;
    RCC->AHB1LPENR &= ~RCC_AHB1LPENR_USB2OTGFSULPILPEN;
    (void)RCC->AHB1ENR;

    constexpr Pin dm{Pin::Port::A, 11};
    constexpr Pin dp{Pin::Port::A, 12};
    dm.configure_af(10, Pin::Speed::VeryHigh);
    dp.configure_af(10, Pin::Speed::VeryHigh);

    kUsb->GAHBCFG = 0;
    kUsb->GUSBCFG |= USB_OTG_GUSBCFG_PHYSEL;
    if (!core_reset()) return false;
    flush_fifos();

    kUsb->GUSBCFG = (kUsb->GUSBCFG & ~USB_OTG_GUSBCFG_TRDT) |
                    USB_OTG_GUSBCFG_PHYSEL | USB_OTG_GUSBCFG_FDMOD |
                    (6u << USB_OTG_GUSBCFG_TRDT_Pos);
    for (volatile uint32_t i = 0; i < 200000u; ++i) {
    }

    kUsb->GCCFG = USB_OTG_GCCFG_PWRDWN;
    kUsb->GCCFG &= ~USB_OTG_GCCFG_VBDEN;
    kUsb->GOTGCTL |= USB_OTG_GOTGCTL_BVALOEN | USB_OTG_GOTGCTL_BVALOVAL;

    device()->DCFG = (device()->DCFG & ~USB_OTG_DCFG_DSPD) | USB_OTG_DCFG_DSPD;
    device()->DCTL |= USB_OTG_DCTL_SDIS;

    kUsb->GINTSTS = 0xFFFFFFFFu;
    kUsb->GINTMSK = USB_OTG_GINTMSK_RXFLVLM | USB_OTG_GINTMSK_USBRST |
                    USB_OTG_GINTMSK_ENUMDNEM | USB_OTG_GINTMSK_IEPINT |
                    USB_OTG_GINTMSK_OEPINT;
    kUsb->GAHBCFG |= USB_OTG_GAHBCFG_GINT;

    NVIC_SetPriority(OTG_FS_IRQn, 6);
    NVIC_EnableIRQ(OTG_FS_IRQn);

    device()->DCTL &= ~USB_OTG_DCTL_SDIS;
    return true;
}

extern "C" bool usb_cdc_configured(void)
{
    return g_configured;
}

extern "C" void usb_cdc_write(const char *data, size_t len)
{
    if (data == nullptr || len == 0u) return;
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    for (size_t i = 0; i < len; ++i) {
        if (g_tx_head - g_tx_tail >= kTxCap) break;
        g_tx_buf[g_tx_head & (kTxCap - 1u)] = static_cast<uint8_t>(data[i]);
        ++g_tx_head;
    }
    cdc_tx_kick();
    __set_PRIMASK(primask);
}

extern "C" size_t usb_cdc_read(uint8_t *dst, size_t cap)
{
    size_t n = 0;
    while (n < cap && g_cdc_rx_head != g_cdc_rx_tail) {
        dst[n++] = g_cdc_rx[g_cdc_rx_tail & (kRxCap - 1u)];
        ++g_cdc_rx_tail;
    }
    return n;
}

extern "C" void usb_cdc_set_rx_wake(void (*cb)(void *ctx), void *ctx)
{
    g_cdc_rx_ctx = ctx;
    g_cdc_rx_wake = cb;
}

extern "C" void OTG_FS_IRQHandler(void)
{
    const uint32_t pending = kUsb->GINTSTS & kUsb->GINTMSK;
    if ((pending & USB_OTG_GINTSTS_USBRST) != 0u) {
        kUsb->GINTSTS = USB_OTG_GINTSTS_USBRST;
        usb_reset();
    }
    if ((pending & USB_OTG_GINTSTS_ENUMDNE) != 0u) {
        kUsb->GINTSTS = USB_OTG_GINTSTS_ENUMDNE;
        in_ep(0)->DIEPCTL = (in_ep(0)->DIEPCTL & ~USB_OTG_DIEPCTL_MPSIZ);
    }
    while ((kUsb->GINTSTS & USB_OTG_GINTSTS_RXFLVL) != 0u) {
        on_rxflvl();
    }
    if ((kUsb->GINTSTS & USB_OTG_GINTSTS_IEPINT) != 0u) {
        uint32_t bits = device()->DAINT & 0xFFFFu;
        for (uint8_t ep = 0; bits != 0u && ep < 8u; ++ep, bits >>= 1) {
            if ((bits & 1u) != 0u) on_in(ep);
        }
    }
    if ((kUsb->GINTSTS & USB_OTG_GINTSTS_OEPINT) != 0u) {
        uint32_t bits = (device()->DAINT >> 16) & 0xFFFFu;
        for (uint8_t ep = 0; bits != 0u && ep < 8u; ++ep, bits >>= 1) {
            if ((bits & 1u) != 0u) on_out(ep);
        }
    }
}

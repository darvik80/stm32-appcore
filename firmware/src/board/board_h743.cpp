#include "board/board.h"

#include "chip.h"
#include "driver/pin.h"
#include "driver/uart.h"

uint32_t SystemCoreClock = 64000000u;

namespace {

constexpr uint32_t kSysclkHz      = 400000000u;
constexpr uint32_t kApb2Hz        = 100000000u;
constexpr uint32_t kUartBaud      = 115200u;
constexpr uint8_t  kUart1Af       = 7;
constexpr uint8_t  kUart1IrqPrio  = 14;
constexpr uint32_t kConsoleRxCap  = 512u;

constexpr Uart kUart1{Uart::Instance::Usart1, kApb2Hz};

CCMRAM_BSS volatile uint8_t  g_console_rx_buf[kConsoleRxCap];
volatile uint32_t            g_console_rx_head = 0;
volatile uint32_t            g_console_rx_tail = 0;
void                       (*g_console_rx_wake)(void*) = nullptr;
void*                        g_console_rx_ctx          = nullptr;

/* PD12 is QUADSPI IO1 on this board, so the heartbeat line is PE1. */
constexpr Pin kLedHeartbeat{Pin::Port::E, 1};
constexpr Pin kLedWeb{Pin::Port::A, 1};
constexpr Pin kUart1Tx{Pin::Port::A, 9};
constexpr Pin kUart1Rx{Pin::Port::A, 10};

void wait_mask(volatile uint32_t& reg, uint32_t mask)
{
    while ((reg & mask) == 0u) {
    }
}

void init_clocks()
{
    PWR->CR3 |= PWR_CR3_LDOEN;
    PWR->D3CR = (PWR->D3CR & ~PWR_D3CR_VOS) | PWR_D3CR_VOS;
    wait_mask(PWR->D3CR, PWR_D3CR_VOSRDY);

    FLASH->ACR = (FLASH->ACR & ~(FLASH_ACR_LATENCY | FLASH_ACR_WRHIGHFREQ))
               | FLASH_ACR_LATENCY_4WS
               | FLASH_ACR_WRHIGHFREQ_1;
    while ((FLASH->ACR & FLASH_ACR_LATENCY) != FLASH_ACR_LATENCY_4WS) {
    }

    RCC->CR |= RCC_CR_HSEON;
    wait_mask(RCC->CR, RCC_CR_HSERDY);

    RCC->CR &= ~RCC_CR_PLL1ON;
    while (RCC->CR & RCC_CR_PLL1RDY) {
    }

    /* HSE 25 MHz / 5 = 5 MHz, * 160 = 800 MHz VCO, / 2 = 400 MHz. */
    RCC->PLLCKSELR = (5u << RCC_PLLCKSELR_DIVM1_Pos) | RCC_PLLCKSELR_PLLSRC_HSE;
    RCC->PLLCFGR = (2u << RCC_PLLCFGR_PLL1RGE_Pos)
                 | RCC_PLLCFGR_DIVP1EN
                 | RCC_PLLCFGR_DIVQ1EN
                 | RCC_PLLCFGR_DIVR1EN;
    RCC->PLL1DIVR = (159u)
                  | ((2u - 1u) << RCC_PLL1DIVR_P1_Pos)
                  | ((4u - 1u) << RCC_PLL1DIVR_Q1_Pos)
                  | ((2u - 1u) << RCC_PLL1DIVR_R1_Pos);

    RCC->CR |= RCC_CR_PLL1ON;
    wait_mask(RCC->CR, RCC_CR_PLL1RDY);

    RCC->D1CFGR = (0u << RCC_D1CFGR_D1CPRE_Pos) | (8u << RCC_D1CFGR_HPRE_Pos) | (4u << RCC_D1CFGR_D1PPRE_Pos);
    RCC->D2CFGR = (4u << RCC_D2CFGR_D2PPRE1_Pos) | (4u << RCC_D2CFGR_D2PPRE2_Pos);
    RCC->D3CFGR = (4u << RCC_D3CFGR_D3PPRE_Pos);

    RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_SW) | RCC_CFGR_SW_PLL1;
    while ((RCC->CFGR & RCC_CFGR_SWS) != (RCC_CFGR_SW_PLL1 << RCC_CFGR_SWS_Pos)) {
    }
    SystemCoreClock = kSysclkHz;
}

void init_leds()
{
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOAEN | RCC_AHB4ENR_GPIOEEN;
    kLedHeartbeat.configure(Pin::Mode::Output);
    kLedWeb.configure(Pin::Mode::Output);
    kLedWeb.write(true);
}

void init_uart()
{
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOAEN;
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    (void)RCC->APB2ENR;

    kUart1Tx.configure_af(kUart1Af, Pin::Speed::VeryHigh);
    kUart1Rx.configure_af(kUart1Af, Pin::Speed::VeryHigh, Pin::Pull::Up);

    kUart1.begin(kUartBaud, Uart::RxMode::Interrupt);
    NVIC_SetPriority(USART1_IRQn, kUart1IrqPrio);
    NVIC_EnableIRQ(USART1_IRQn);
}

} // namespace

extern "C" void USART1_IRQHandler(void)
{
    char c = 0;
    bool got = false;
    while (kUart1.read(c)) {
        if (g_console_rx_head - g_console_rx_tail < kConsoleRxCap) {
            g_console_rx_buf[g_console_rx_head & (kConsoleRxCap - 1u)] = static_cast<uint8_t>(c);
            ++g_console_rx_head;
        }
        got = true;
    }
    if (got && g_console_rx_wake) {
        g_console_rx_wake(g_console_rx_ctx);
    }
}

extern "C" void board_init(void)
{
    SCB->CPACR |= (3UL << (10 * 2)) | (3UL << (11 * 2));
    SCB->VTOR = 0x08000000u;

    init_clocks();
    init_leds();
    init_uart();
}

extern "C" void uart_write(const char *data, size_t len)
{
    kUart1.write(data, len);
}

extern "C" size_t uart_read(uint8_t *dst, size_t cap)
{
    size_t n = 0;
    while (n < cap && g_console_rx_head != g_console_rx_tail) {
        dst[n++] = g_console_rx_buf[g_console_rx_tail & (kConsoleRxCap - 1u)];
        ++g_console_rx_tail;
    }
    return n;
}

extern "C" void uart_set_rx_wake(void (*cb)(void *ctx), void *ctx)
{
    g_console_rx_ctx  = ctx;
    g_console_rx_wake = cb;
}

#include "driver/uart.h"

#include "chip.h"

USART_TypeDef* Uart::regs(Instance i) noexcept
{
    switch (i) {
        case Instance::Usart1: return USART1;
        case Instance::Usart2: return USART2;
        case Instance::Usart3: return USART3;
        case Instance::Uart4:  return UART4;
        case Instance::Uart5:  return UART5;
        case Instance::Usart6: return USART6;
    }
    return USART3;
}

void Uart::begin(uint32_t baud, RxMode rx) const noexcept
{
    USART_TypeDef* const u = regs(instance_);

    u->CR1 = 0;
    u->CR2 = 0;
    u->CR3 = 0;

    set_baud(baud);

    const uint32_t rx_enable =
        rx == RxMode::Interrupt ? USART_CR1_RXNEIE_RXFNEIE :
        rx == RxMode::Dma       ? USART_CR1_IDLEIE  : 0u;

    u->CR3 = rx == RxMode::Dma ? USART_CR3_DMAR : 0u;
    u->CR1 |= USART_CR1_TE | USART_CR1_RE | rx_enable | USART_CR1_UE;
}

void Uart::set_baud(uint32_t baud) const noexcept
{
    USART_TypeDef* const u   = regs(instance_);
    const uint32_t       div = (pclk_hz_ + baud / 2) / baud;
    const bool           over8 = div < 16;

    const uint32_t cr1 = u->CR1;
    u->CR1 = cr1 & ~USART_CR1_UE;
    u->BRR = over8 ? ((div / 8) << 4) | (div % 8) : div;
    u->CR1 = (cr1 & ~(USART_CR1_OVER8 | USART_CR1_UE))
           | (over8 ? USART_CR1_OVER8 : 0u)
           | (cr1 & USART_CR1_UE);
}

void Uart::write_byte(char c) const noexcept
{
    USART_TypeDef* const u = regs(instance_);
    for (uint32_t spins = 0; !(u->ISR & USART_ISR_TXE_TXFNF); ++spins) {
        if (spins > 1'000'000u) return;
    }
    u->TDR = static_cast<uint8_t>(c);
}

void Uart::write(const char* data, size_t len) const noexcept
{
    for (size_t i = 0; i < len; ++i)
        write_byte(data[i]);

    USART_TypeDef* const u = regs(instance_);
    for (uint32_t spins = 0; !(u->ISR & USART_ISR_TC); ++spins) {
        if (spins > 1'000'000u) return;
    }
}

bool Uart::read(char& out) const noexcept
{
    USART_TypeDef* const u  = regs(instance_);
    const uint32_t       sr = u->ISR;
    if (!(sr & (USART_ISR_RXNE_RXFNE | USART_ISR_ORE)))
        return false;

    const char byte = static_cast<char>(u->RDR);
    if (sr & USART_ISR_ORE)
        u->ICR = USART_ICR_ORECF;
    if (!(sr & USART_ISR_RXNE_RXFNE))
        return false;
    out = byte;
    return true;
}

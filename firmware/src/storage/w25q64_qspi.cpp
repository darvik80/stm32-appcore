#include "storage/w25q16.h"

#include <cstring>

#include "chip.h"
#include "driver/pin.h"

namespace w25q16 {
namespace {

constexpr Pin kClk{Pin::Port::B, 2};    // QUADSPI_CLK AF9
constexpr Pin kNcs{Pin::Port::B, 6};    // QUADSPI_BK1_NCS AF10
constexpr Pin kIo0{Pin::Port::D, 11};   // IO0 AF9
constexpr Pin kIo1{Pin::Port::D, 12};   // IO1 AF9
constexpr Pin kIo2{Pin::Port::E, 2};    // IO2 AF9
constexpr Pin kIo3{Pin::Port::D, 13};   // IO3 AF9

constexpr uint8_t kCmdReleasePowerDown = 0xAB;
constexpr uint8_t kCmdReadDeviceId     = 0x90;
constexpr uint8_t kCmdReadJedecId      = 0x9F;
constexpr uint8_t kCmdReadStatus1      = 0x05;
constexpr uint8_t kCmdReadData         = 0x03;
constexpr uint8_t kCmdWriteEnable      = 0x06;
constexpr uint8_t kCmdPageProgram      = 0x02;
constexpr uint8_t kCmdSectorErase4k    = 0x20;
constexpr uint8_t kStatusBusy          = 0x01;

constexpr uint32_t kSpinLimit = 1000000u;
constexpr uint32_t kIdlePolls = 400000u;

bool wait_not_busy()
{
    for (uint32_t i = 0; i < kSpinLimit; ++i) {
        if ((QUADSPI->SR & QUADSPI_SR_BUSY) == 0u)
            return true;
    }
    return false;
}

void abort_transfer()
{
    QUADSPI->CR |= QUADSPI_CR_ABORT;
    (void)wait_not_busy();
    QUADSPI->FCR = QUADSPI_FCR_CTCF | QUADSPI_FCR_CTEF;
}

bool command(uint8_t instr, const uint8_t* addr, uint8_t* rx, uint32_t rx_len,
             const uint8_t* tx, uint32_t tx_len)
{
    if (!wait_not_busy())
        return false;
    abort_transfer();

    const uint32_t data_len = rx_len ? rx_len : tx_len;
    uint32_t ccr = static_cast<uint32_t>(instr)
                 | QUADSPI_CCR_IMODE_0;
    if (addr) {
        ccr |= QUADSPI_CCR_ADMODE_0 | QUADSPI_CCR_ADSIZE_0 | QUADSPI_CCR_ADSIZE_1;
    }
    if (data_len) {
        ccr |= QUADSPI_CCR_DMODE_0;
        QUADSPI->DLR = data_len - 1u;
    }
    if (rx_len)
        ccr |= QUADSPI_CCR_FMODE_0;   // indirect read

    QUADSPI->CCR = ccr;
    if (addr) {
        const uint32_t a = (static_cast<uint32_t>(addr[0]) << 16)
                         | (static_cast<uint32_t>(addr[1]) << 8)
                         |  static_cast<uint32_t>(addr[2]);
        QUADSPI->AR = a;   // starts the transfer when an address is present
    }

    if (rx_len) {
        for (uint32_t i = 0; i < rx_len; ++i) {
            uint32_t spins = 0;
            while ((QUADSPI->SR & (QUADSPI_SR_FTF | QUADSPI_SR_TCF)) == 0u) {
                if (++spins > kSpinLimit) {
                    abort_transfer();
                    return false;
                }
            }
            rx[i] = *reinterpret_cast<volatile uint8_t*>(&QUADSPI->DR);
        }
    } else if (tx_len) {
        for (uint32_t i = 0; i < tx_len; ++i) {
            uint32_t spins = 0;
            while ((QUADSPI->SR & QUADSPI_SR_FTF) == 0u) {
                if (++spins > kSpinLimit) {
                    abort_transfer();
                    return false;
                }
            }
            *reinterpret_cast<volatile uint8_t*>(&QUADSPI->DR) = tx[i];
        }
    }

    uint32_t spins = 0;
    while ((QUADSPI->SR & QUADSPI_SR_TCF) == 0u) {
        if (++spins > kSpinLimit) {
            abort_transfer();
            return false;
        }
    }
    QUADSPI->FCR = QUADSPI_FCR_CTCF;
    return wait_not_busy();
}

void address_bytes(uint32_t addr, uint8_t* out)
{
    out[0] = static_cast<uint8_t>(addr >> 16);
    out[1] = static_cast<uint8_t>(addr >> 8);
    out[2] = static_cast<uint8_t>(addr);
}

bool wait_idle()
{
    for (uint32_t i = 0; i < kIdlePolls; ++i) {
        uint8_t sr = 0xFF;
        if (!read_status1(sr))
            return false;
        if ((sr & kStatusBusy) == 0u)
            return true;
    }
    return false;
}

bool write_enable()
{
    return command(kCmdWriteEnable, nullptr, nullptr, 0, nullptr, 0);
}

} // namespace

void init()
{
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOBEN | RCC_AHB4ENR_GPIODEN | RCC_AHB4ENR_GPIOEEN;
    RCC->AHB3ENR |= RCC_AHB3ENR_QSPIEN;
    (void)RCC->AHB3ENR;

    kClk.configure_af(9, Pin::Speed::VeryHigh);
    kNcs.configure_af(10, Pin::Speed::VeryHigh, Pin::Pull::Up);
    kIo0.configure_af(9, Pin::Speed::VeryHigh);
    kIo1.configure_af(9, Pin::Speed::VeryHigh);
    kIo2.configure_af(9, Pin::Speed::VeryHigh);
    kIo3.configure_af(9, Pin::Speed::VeryHigh);

    QUADSPI->CR = 0;
    // AHB 200 MHz / 20 = 10 MHz. FSIZE = 22 selects an 8 MiB device.
    QUADSPI->CR = (19u << QUADSPI_CR_PRESCALER_Pos);
    QUADSPI->DCR = (22u << QUADSPI_DCR_FSIZE_Pos);
    QUADSPI->CR |= QUADSPI_CR_EN;
}

bool release_power_down()
{
    return command(kCmdReleasePowerDown, nullptr, nullptr, 0, nullptr, 0);
}

bool read_jedec_id(JedecId& out)
{
    uint8_t id[3] = {0, 0, 0};
    if (!command(kCmdReadJedecId, nullptr, id, 3, nullptr, 0))
        return false;
    out = JedecId{id[0], id[1], id[2]};
    return true;
}

bool read_device_id(uint8_t& manufacturer, uint8_t& device)
{
    const uint8_t addr[3] = {0, 0, 0};
    uint8_t id[2] = {0, 0};
    if (!command(kCmdReadDeviceId, addr, id, 2, nullptr, 0))
        return false;
    manufacturer = id[0];
    device = id[1];
    return true;
}

bool read_status1(uint8_t& status)
{
    return command(kCmdReadStatus1, nullptr, &status, 1, nullptr, 0);
}

bool read_bytes(uint32_t addr, uint8_t* buf, uint32_t len)
{
    if (!buf || addr >= kCapacityBytes || len > kCapacityBytes - addr)
        return false;
    if (len == 0)
        return true;
    uint8_t a[3];
    address_bytes(addr, a);
    return command(kCmdReadData, a, buf, len, nullptr, 0);
}

bool page_program(uint32_t addr, const uint8_t* buf, uint32_t len)
{
    if (!buf || len == 0 || len > kPageBytes || addr >= kCapacityBytes)
        return false;
    if ((addr % kPageBytes) + len > kPageBytes)
        return false;
    if (!write_enable())
        return false;
    uint8_t a[3];
    address_bytes(addr, a);
    if (!command(kCmdPageProgram, a, nullptr, 0, buf, len))
        return false;
    return wait_idle();
}

bool erase_sector(uint32_t addr)
{
    if (addr % kSectorBytes != 0 || addr >= kCapacityBytes)
        return false;
    if (!write_enable())
        return false;
    uint8_t a[3];
    address_bytes(addr, a);
    if (!command(kCmdSectorErase4k, a, nullptr, 0, nullptr, 0))
        return false;
    return wait_idle();
}

} // namespace w25q16

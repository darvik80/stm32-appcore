#include "kernel/swd_log.h"

#include <stdint.h>

#include "chip.h"

namespace {

constexpr uint32_t kMagic = 0x474F4C53u;  // "SLOG"
constexpr uint32_t kCap = 8192u;

struct SwdLogBridge {
    uint32_t magic;
    uint32_t cap;
    volatile uint32_t head;
    volatile uint32_t tail;
    volatile uint32_t drops;
    uint32_t reserved;
    uint8_t data[kCap];
};

}  // namespace

extern "C" {
__attribute__((used))
SwdLogBridge g_swd_log_bridge = {kMagic, kCap, 0u, 0u, 0u, 0u, {}};
}

extern "C" void swd_log_write(const char *data, size_t len)
{
    if (data == nullptr || len == 0u) return;

    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    for (size_t i = 0; i < len; ++i) {
        const uint32_t head = g_swd_log_bridge.head;
        const uint32_t tail = g_swd_log_bridge.tail;
        if (head - tail >= kCap) {
            g_swd_log_bridge.drops = g_swd_log_bridge.drops + 1u;
            continue;
        }
        g_swd_log_bridge.data[head & (kCap - 1u)] = static_cast<uint8_t>(data[i]);
        __DMB();
        g_swd_log_bridge.head = head + 1u;
    }
    __set_PRIMASK(primask);
}

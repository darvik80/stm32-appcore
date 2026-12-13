#ifndef HEARTBEAT_SERVICE_H
#define HEARTBEAT_SERVICE_H

#include <cstdint>

#include "kernel/event_loop.h"
#include "led.h"
#include "service.h"

/**
 * @brief Periodic LED heartbeat driven by the kernel EventLoop.
 *
 * start() schedules a repeating timer and stop() cancels it, so the service
 * holds no timer while stopped. The led it drives is expected to be started
 * first; the dependency is declared in the ServiceManager table.
 */
class HeartbeatService final : public Service {
public:
    /**
     * @param[in] name       Stable label.
     * @param[in] led        Indicator to toggle.
     * @param[in] loop       Event loop that runs the timer.
     * @param[in] period_ms  Half-cycle length.
     */
    HeartbeatService(const char* name, Led& led, kernel::EventLoop& loop,
                     uint32_t period_ms) noexcept;

    const char* name() const override { return name_; }

    bool start() noexcept override;
    void stop() noexcept override;

private:
    static void on_tick(void* ctx) noexcept;

    const char* name_;
    Led& led_;
    kernel::EventLoop& loop_;
    uint32_t period_ms_;
    KernelTimerId timer_ = 0;
};

#endif // HEARTBEAT_SERVICE_H

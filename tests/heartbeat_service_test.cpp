//------------------------------------------------------------------------------
/**
 * @file heartbeat_service_test.cpp
 * @brief Host tests for HeartbeatService: the repeating EventLoop timer toggles
 *        the LED while running and is removed by stop().
 */
#include <doctest.h>

#include "kernel/event_loop.h"
#include "service/heartbeat_service.h"

namespace {

class FakeLed final : public Led {
public:
    void set(bool on) override
    {
        on_ = on;
        ++writes;
    }

    bool on() const override { return on_; }

    int writes = 0;

private:
    bool on_ = false;
};

uint32_t g_now = 0;

uint32_t clock_now(void*) { return g_now; }

kernel::EventLoop make_loop()
{
    kernel::EventLoop::Hooks hooks{};
    hooks.now_ms = &clock_now;
    return kernel::EventLoop(hooks);
}

} // namespace

TEST_CASE("HeartbeatService toggles the LED every period")
{
    g_now = 0;
    kernel::EventLoop loop = make_loop();
    FakeLed led;
    HeartbeatService heartbeat("heartbeat", led, loop, 500u);

    CHECK(heartbeat.start());
    CHECK(loop.active_timers() == 1u);
    CHECK(led.writes == 0);

    g_now = 499;
    loop.step();
    CHECK_FALSE(led.on());
    CHECK(led.writes == 0);

    g_now = 500;
    loop.step();
    CHECK(led.on());
    CHECK(led.writes == 1);

    g_now = 1000;
    loop.step();
    CHECK_FALSE(led.on());
    CHECK(led.writes == 2);

    heartbeat.stop();
    CHECK(loop.active_timers() == 0u);
    g_now = 2000;
    loop.step();
    CHECK(led.writes == 2);
}

TEST_CASE("HeartbeatService start and stop are idempotent")
{
    g_now = 0;
    kernel::EventLoop loop = make_loop();
    FakeLed led;
    HeartbeatService heartbeat("heartbeat", led, loop, 100u);

    CHECK(heartbeat.start());
    CHECK(heartbeat.start());
    CHECK(loop.active_timers() == 1u);

    heartbeat.stop();
    heartbeat.stop();
    CHECK(loop.active_timers() == 0u);

    CHECK(heartbeat.start());   // restart after stop schedules a fresh timer
    CHECK(loop.active_timers() == 1u);
}

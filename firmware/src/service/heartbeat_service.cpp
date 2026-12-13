#include "service/heartbeat_service.h"

HeartbeatService::HeartbeatService(const char* name, Led& led, kernel::EventLoop& loop,
                                   uint32_t period_ms) noexcept
    : name_(name), led_(led), loop_(loop), period_ms_(period_ms)
{
}

bool HeartbeatService::start() noexcept
{
    if (timer_ != 0) return true;
    timer_ = loop_.timer_add(period_ms_, true, &HeartbeatService::on_tick, this);
    return timer_ != 0;
}

void HeartbeatService::stop() noexcept
{
    if (timer_ != 0) {
        loop_.timer_cancel(timer_);
        timer_ = 0;
    }
}

void HeartbeatService::on_tick(void* ctx) noexcept
{
    auto* self = static_cast<HeartbeatService*>(ctx);
    self->led_.set(!self->led_.on());
}

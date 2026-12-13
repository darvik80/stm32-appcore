#include "kernel/service_manager.h"

#include "service.h"

namespace kernel {

namespace {

bool bit_set(uint32_t mask, uint8_t index) noexcept
{
    return ((mask >> index) & 1u) != 0;
}

} // namespace

bool ServiceManager::add(Service& svc, uint32_t deps) noexcept
{
    if (count_ >= kMaxServices) return false;
    if ((deps >> count_) != 0) return false;   // only earlier slots are addressable
    for (uint8_t i = 0; i < count_; ++i) {
        if (entries_[i].svc == &svc) return false;
    }

    Entry& e = entries_[count_];
    e.svc = &svc;
    e.deps = deps;
    e.state = State::Registered;
    ++count_;
    return true;
}

ServiceManager::State ServiceManager::state(uint8_t index) const noexcept
{
    return index < count_ ? entries_[index].state : State::Empty;
}

const char* ServiceManager::name(uint8_t index) const noexcept
{
    return index < count_ ? entries_[index].svc->name() : "";
}

Service* ServiceManager::service(uint8_t index) noexcept
{
    return index < count_ ? entries_[index].svc : nullptr;
}

bool ServiceManager::deps_running(uint32_t mask) const noexcept
{
    for (uint8_t i = 0; i < count_; ++i) {
        if (bit_set(mask, i) && entries_[i].state != State::Running) return false;
    }
    return true;
}

bool ServiceManager::bring_up() noexcept
{
    failed_ = -1;

    for (uint8_t i = 0; i < count_; ++i) {
        Entry& e = entries_[i];
        if (e.state == State::Running) continue;

        if (!deps_running(e.deps)) {
            failed_ = static_cast<int8_t>(i);
            e.state = State::Failed;
            unwind(i);
            return false;
        }
        if (!e.svc->init()) {
            failed_ = static_cast<int8_t>(i);
            e.state = State::Failed;
            unwind(i);
            return false;
        }
        e.state = State::Inited;

        if (!e.svc->start()) {
            failed_ = static_cast<int8_t>(i);
            e.state = State::Failed;
            e.svc->stop();   // start() may already hold resources
            unwind(i);
            return false;
        }
        e.state = State::Running;
    }
    return true;
}

void ServiceManager::shut_down() noexcept
{
    failed_ = -1;
    unwind(count_);
}

void ServiceManager::unwind(uint8_t up_to) noexcept
{
    for (uint8_t j = up_to; j > 0; --j) {
        Entry& e = entries_[j - 1];
        if (e.state == State::Inited || e.state == State::Running) {
            e.svc->stop();
            e.state = State::Registered;
        }
    }
}

bool ServiceManager::healthy() const noexcept
{
    for (uint8_t i = 0; i < count_; ++i) {
        const Entry& e = entries_[i];
        if (e.state != State::Running) return false;
        if (!e.svc->healthy()) return false;
    }
    return true;
}

} // namespace kernel

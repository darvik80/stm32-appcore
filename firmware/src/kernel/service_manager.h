#ifndef KERNEL_SERVICE_MANAGER_H
#define KERNEL_SERVICE_MANAGER_H

#include <cstdint>

class Service;

namespace kernel {

/**
 * @brief Static lifecycle manager for the firmware's built-in services.
 *
 * Services are added in dependency order: a slot's @c deps mask may name only
 * earlier slots, so the graph is acyclic by construction. bring_up() runs
 * init() then start() for every service in registration order and, on failure,
 * stops what it already started in reverse order. shut_down() stops everything
 * in reverse order and leaves the table registered, so bring_up() may run again.
 *
 * The table is fixed-size and heap-free: services are static objects owned by
 * the caller.
 */
class ServiceManager {
public:
    static constexpr uint8_t kMaxServices = 12;

    enum class State : uint8_t {
        Empty,       ///< Slot not used.
        Registered,  ///< Added, not running.
        Inited,      ///< init() succeeded, start() not called (transient).
        Running,     ///< start() succeeded.
        Failed,      ///< init() or start() failed; see failed_index().
    };

    /**
     * @brief Add @p svc to the next free slot.
     * @param[in] deps  Bit mask of earlier slots this service depends on.
     * @return false when the table is full, @p svc is already added, or @p deps
     *         names a slot that is not earlier than this one.
     */
    bool add(Service& svc, uint32_t deps = 0) noexcept;

    /**
     * @brief init() then start() every service in registration order.
     *
     * A service starts only when all its dependencies are Running. On failure
     * the failed slot is marked Failed, the service whose start() failed gets
     * stop(), and the services started before it are stopped in reverse order.
     * @return true when every service is Running.
     */
    bool bring_up() noexcept;

    /** @brief stop() all inited or running services in reverse order. */
    void shut_down() noexcept;

    uint8_t count() const noexcept { return count_; }
    State state(uint8_t index) const noexcept;
    const char* name(uint8_t index) const noexcept;
    Service* service(uint8_t index) noexcept;

    /** @brief true when every service is Running and reports healthy(). */
    bool healthy() const noexcept;

    /** @brief Index of the slot that failed the last bring_up(), or -1. */
    int8_t failed_index() const noexcept { return failed_; }

private:
    struct Entry {
        Service* svc = nullptr;
        uint32_t deps = 0;
        State    state = State::Empty;
    };

    bool deps_running(uint32_t mask) const noexcept;
    void unwind(uint8_t up_to) noexcept;

    Entry   entries_[kMaxServices]{};
    uint8_t count_  = 0;
    int8_t  failed_ = -1;
};

} // namespace kernel

#endif // KERNEL_SERVICE_MANAGER_H

#ifndef SERVICE_H
#define SERVICE_H

/**
 * @brief A named device capability that processes and routes call into.
 *
 * A service owns its hardware and its policy; callers never touch registers.
 * Instances are static objects wired explicitly at construction - no heap, no
 * registry, no runtime allocation. Implementations live in service/.
 *
 * Lifecycle hooks are driven by kernel::ServiceManager in dependency order:
 * init() prepares, start() activates, stop() must undo start() and is also
 * called after a failed start() (or after init() when a later service fails).
 */
class Service {
public:
    virtual ~Service() = default;

    /** @brief Stable label for logs and status reporting. */
    virtual const char* name() const = 0;

    /** @brief Prepare the service; false aborts bring-up. */
    virtual bool init() noexcept { return true; }

    /** @brief Activate the service; false aborts bring-up and unwinds. */
    virtual bool start() noexcept { return true; }

    /** @brief Deactivate and release runtime resources. Safe to call repeatedly. */
    virtual void stop() noexcept {}

    /** @brief Runtime health for status reporting; only meaningful while running. */
    virtual bool healthy() const noexcept { return true; }
};

#endif

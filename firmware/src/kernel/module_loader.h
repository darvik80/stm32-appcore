#ifndef KERNEL_MODULE_LOADER_H
#define KERNEL_MODULE_LOADER_H

/**
 * @file module_loader.h
 * @brief Lifecycle table for firmware-resident applet components.
 *
 * Every applet is linked into appcore; the loader keeps only names, states,
 * declared dependencies and the on-demand start/stop hooks. No image is read,
 * relocated or allocated, and no applet code is loaded at run time.
 */

#include <cstddef>
#include <cstdint>

#include "kernel/kernel_api.h"

namespace kernel {

class EventLoop;

/** @brief Starts an on-demand built-in; the loader calls it from load(). */
using BuiltinActivateFn   = int  (*)(const AppletModule* mod, void* ctx) noexcept;

/** @brief Stops an on-demand built-in; the loader calls it from unload(). */
using BuiltinDeactivateFn = void (*)(const AppletModule* mod, void* ctx) noexcept;

class ModuleLoader {
public:
    static constexpr uint32_t kMaxSlots = 12;
    static constexpr uint8_t  kMaxDepth = 6;
    static constexpr size_t   kNameCap  = 16;   ///< Longest applet name, including the NUL.

    struct Config {
        const KernelApi* kernel_api = nullptr;
        EventLoop*       loop       = nullptr;
    };

    ModuleLoader() noexcept = default;
    explicit ModuleLoader(const Config& cfg) noexcept;
    ~ModuleLoader();

    ModuleLoader(const ModuleLoader&) = delete;
    ModuleLoader& operator=(const ModuleLoader&) = delete;

    void configure(const Config& cfg) noexcept { cfg_ = cfg; }

    /** @brief Start @p name (and any declared dependencies that are not running). */
    bool load(const char* name, char* err, uint32_t err_cap) noexcept;

    /** @brief Stop @p name. Refused while another running applet depends on it. */
    bool unload(const char* name, char* err, uint32_t err_cap) noexcept;

    /** @brief Current state of applet @p name. */
    KernelAppletState state(const char* name) const noexcept;

    /** @brief Last error text recorded for @p name ("" when none). */
    const char* error(const char* name) const noexcept;

    /** @brief Resolve an exported symbol from a running applet. */
    void* get_function(const char* applet_name, const char* func_name) const noexcept;

    /** @brief Number of populated applet slots. */
    uint32_t count() const noexcept { return slot_count_; }

    /** @brief Inspect slot @p index. */
    bool info(uint32_t index, KernelAppletStatus* out) const noexcept;

    /**
     * @brief Expose a statically linked component under its applet name.
     *
     * The slot reports RUNNING so load(), state(), info() and get_function()
     * resolve it like any other applet; the component itself is owned by the
     * caller. Refused when the name is already running.
     */
    bool register_builtin(const AppletModule* mod, uint32_t mem_bytes = 0) noexcept;

    /**
     * @brief Expose a statically linked component that starts only on demand.
     *
     * The slot is created STOPPED. load() calls @p on_start and, on success,
     * marks it RUNNING; unload() calls @p on_stop and returns it to STOPPED.
     * Code and static state stay in firmware, so transports and optional
     * applets keep the runtime load/unload semantics without an image.
     */
    bool register_builtin_on_demand(const AppletModule* mod, uint32_t mem_bytes,
                                    BuiltinActivateFn on_start,
                                    BuiltinDeactivateFn on_stop, void* ctx) noexcept;

    /**
     * @brief Retire a statically linked component: the slot drops to STOPPED
     *        and keeps its name. Refused while dependents hold a reference.
     */
    bool unregister_builtin(const char* name) noexcept;

    /**
     * @brief Stop every on-demand component (in dependency-safe order).
     *        Permanent components without a deactivate hook are left running.
     */
    void unload_all() noexcept;

private:
    struct Slot {
        char                name[kNameCap]{};
        KernelAppletState   state     = KERNEL_APP_STOPPED;
        bool                loading   = false;
        bool                builtin   = false;     ///< Statically linked component.
        BuiltinActivateFn   activate   = nullptr;  ///< On-demand builtin: start entry point.
        BuiltinDeactivateFn deactivate = nullptr;  ///< On-demand builtin: stop entry point.
        void*               hook_ctx   = nullptr;  ///< Owner passed to the hooks (e.g. AppletComponent).
        uint32_t            mem_bytes = 0;
        const AppletModule* mod       = nullptr;
        uint32_t            deps_mask = 0;         ///< Bitmask of slots this applet holds a ref on.
        uint32_t            refcount  = 0;         ///< Number of running applets depending on this slot.
        char                error[48]{};
    };

    int  find_slot(const char* name) const noexcept;
    int  ensure_slot(const char* name) noexcept;
    bool ensure_loaded(const char* name, uint8_t depth, int& out_idx,
                       char* err, uint32_t err_cap) noexcept;
    void release_deps(uint32_t deps_mask) noexcept;
    void notify(const char* name) noexcept;

    Config   cfg_{};
    Slot     slots_[kMaxSlots]{};
    uint32_t slot_count_ = 0;
};

} // namespace kernel

#endif

#include "kernel/module_loader.h"

#include <cstdio>
#include <cstring>

#include "kernel/event_loop.h"

namespace kernel {

namespace {

void set_text(char* dst, uint32_t cap, const char* s) noexcept
{
    if (!dst || cap == 0) return;
    std::snprintf(dst, cap, "%s", s ? s : "");
}

bool valid_name(const char* s) noexcept
{
    if (!s) return false;
    size_t n = 0;
    for (; s[n] != '\0'; ++n) {
        const char c = s[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok || n + 1 >= ModuleLoader::kNameCap) return false;
    }
    return n > 0;
}

} // namespace

ModuleLoader::ModuleLoader(const Config& cfg) noexcept
    : cfg_(cfg)
{
}

ModuleLoader::~ModuleLoader()
{
    unload_all();
}

void ModuleLoader::notify(const char* name) noexcept
{
    if (cfg_.loop) cfg_.loop->emit(KERNEL_EVT_APP_CHG, name);
}

int ModuleLoader::find_slot(const char* name) const noexcept
{
    if (!name) return -1;
    for (uint32_t i = 0; i < slot_count_; ++i) {
        if (std::strcmp(slots_[i].name, name) == 0)
            return static_cast<int>(i);
    }
    return -1;
}

int ModuleLoader::ensure_slot(const char* name) noexcept
{
    const int idx = find_slot(name);
    if (idx >= 0) return idx;
    if (slot_count_ >= kMaxSlots) return -1;

    Slot& s = slots_[slot_count_];
    s = Slot{};
    std::snprintf(s.name, sizeof s.name, "%s", name);
    return static_cast<int>(slot_count_++);
}

void ModuleLoader::release_deps(uint32_t deps_mask) noexcept
{
    for (uint32_t i = 0; i < slot_count_; ++i) {
        if ((deps_mask & (1u << i)) != 0u && slots_[i].refcount > 0) {
            --slots_[i].refcount;
        }
    }
}

bool ModuleLoader::ensure_loaded(const char* name, uint8_t depth, int& out_idx,
                                 char* err, uint32_t err_cap) noexcept
{
    out_idx = -1;
    if (!valid_name(name)) {
        set_text(err, err_cap, "bad applet name");
        return false;
    }
    if (depth >= kMaxDepth) {
        set_text(err, err_cap, "dependency chain too deep");
        return false;
    }

    const int idx = find_slot(name);
    if (idx < 0) {
        set_text(err, err_cap, "component is not built in");
        return false;
    }
    Slot& s = slots_[idx];
    if (s.state == KERNEL_APP_RUNNING) {
        out_idx = idx;
        return true;
    }
    if (!s.builtin) {
        set_text(err, err_cap, "component is not built in");
        return false;
    }
    if (!s.activate) {
        set_text(err, err_cap, "built-in component");
        return false;
    }
    if (s.loading) {
        set_text(err, err_cap, "cyclic dependency");
        return false;
    }

    s.loading = true;

    uint32_t deps_mask = 0;
    KernelAppletState failure = KERNEL_APP_FAILED;
    char     why[48]   = "";
    bool     ok        = true;

    if (s.mod && s.mod->dep_count > 0 && s.mod->deps) {
        for (uint32_t d = 0; d < s.mod->dep_count; ++d) {
            int dep_idx = -1;
            if (!ensure_loaded(s.mod->deps[d], static_cast<uint8_t>(depth + 1u),
                               dep_idx, why, sizeof why)) {
                ok      = false;
                failure = KERNEL_APP_FAILED;
                break;
            }
            const uint32_t bit = 1u << static_cast<uint32_t>(dep_idx);
            if ((deps_mask & bit) == 0u) {
                deps_mask |= bit;
                ++slots_[dep_idx].refcount;
            }
        }
    }

    if (ok) {
        const int rc = s.activate(s.mod, s.hook_ctx);
        if (rc != 0) {
            std::snprintf(why, sizeof why, "init failed (%d)", rc);
            ok      = false;
            failure = KERNEL_APP_FAILED;
        }
    }

    s.loading = false;

    if (!ok) {
        release_deps(deps_mask);
        s.deps_mask = 0;
        s.state     = failure;
        set_text(s.error, sizeof s.error, why);
        set_text(err, err_cap, why);
        notify(s.name);
        return false;
    }

    s.deps_mask = deps_mask;
    s.state     = KERNEL_APP_RUNNING;
    s.error[0]  = '\0';
    out_idx     = idx;
    notify(s.name);
    return true;
}

bool ModuleLoader::load(const char* name, char* err, uint32_t err_cap) noexcept
{
    int idx = -1;
    return ensure_loaded(name, 0, idx, err, err_cap);
}

bool ModuleLoader::unload(const char* name, char* err, uint32_t err_cap) noexcept
{
    const int idx = find_slot(name);
    if (idx < 0 || slots_[idx].state != KERNEL_APP_RUNNING) {
        set_text(err, err_cap, "applet is not running");
        return false;
    }

    Slot& s = slots_[idx];
    if (!s.builtin) {
        set_text(err, err_cap, "component is not built in");
        return false;
    }
    if (!s.deactivate) {
        set_text(err, err_cap, "built-in component");
        return false;
    }
    if (s.refcount > 0) {
        set_text(err, err_cap, "applet is in use by a dependent");
        return false;
    }

    s.deactivate(s.mod, s.hook_ctx);

    release_deps(s.deps_mask);

    s.deps_mask = 0;
    s.state     = KERNEL_APP_STOPPED;
    s.error[0]  = '\0';
    notify(s.name);
    return true;
}

KernelAppletState ModuleLoader::state(const char* name) const noexcept
{
    const int idx = find_slot(name);
    return idx < 0 ? KERNEL_APP_STOPPED : slots_[idx].state;
}

const char* ModuleLoader::error(const char* name) const noexcept
{
    const int idx = find_slot(name);
    return idx < 0 ? "" : slots_[idx].error;
}

void* ModuleLoader::get_function(const char* applet_name, const char* func_name) const noexcept
{
    if (!applet_name || !func_name) return nullptr;
    const int idx = find_slot(applet_name);
    if (idx < 0) return nullptr;
    const Slot& s = slots_[idx];
    if (s.state != KERNEL_APP_RUNNING || !s.mod || !s.mod->get_function)
        return nullptr;
    return s.mod->get_function(func_name);
}

bool ModuleLoader::register_builtin(const AppletModule* mod, uint32_t mem_bytes) noexcept
{
    if (!mod || !mod->name || mod->abi != KERNEL_ABI || !valid_name(mod->name)) {
        return false;
    }

    const int idx = ensure_slot(mod->name);
    if (idx < 0) return false;

    Slot& s = slots_[idx];
    if (s.state == KERNEL_APP_RUNNING) return false;

    s.builtin   = true;
    s.activate   = nullptr;
    s.deactivate = nullptr;
    s.hook_ctx   = nullptr;
    s.mem_bytes = mem_bytes;
    s.mod       = mod;
    s.deps_mask = 0;
    s.state     = KERNEL_APP_RUNNING;
    s.error[0]  = '\0';
    notify(s.name);
    return true;
}

bool ModuleLoader::register_builtin_on_demand(const AppletModule* mod, uint32_t mem_bytes,
                                              BuiltinActivateFn on_start,
                                              BuiltinDeactivateFn on_stop,
                                              void* ctx) noexcept
{
    if (!mod || !mod->name || mod->abi != KERNEL_ABI || !on_start ||
        !valid_name(mod->name)) {
        return false;
    }

    const int idx = ensure_slot(mod->name);
    if (idx < 0) return false;

    Slot& s = slots_[idx];
    if (s.state == KERNEL_APP_RUNNING) return false;

    s.builtin    = true;
    s.activate   = on_start;
    s.deactivate = on_stop;
    s.hook_ctx   = ctx;
    s.mem_bytes  = mem_bytes;
    s.mod        = mod;
    s.deps_mask  = 0;
    s.state      = KERNEL_APP_STOPPED;
    s.error[0]   = '\0';
    return true;
}

bool ModuleLoader::unregister_builtin(const char* name) noexcept
{
    const int idx = find_slot(name);
    if (idx < 0) return false;

    Slot& s = slots_[idx];
    if (!s.builtin || s.refcount > 0) return false;

    s.builtin   = false;
    s.activate   = nullptr;
    s.deactivate = nullptr;
    s.hook_ctx   = nullptr;
    s.mem_bytes = 0;
    s.mod       = nullptr;
    s.deps_mask = 0;
    s.state     = KERNEL_APP_STOPPED;
    s.error[0]  = '\0';
    notify(s.name);
    return true;
}

bool ModuleLoader::info(uint32_t index, KernelAppletStatus* out) const noexcept
{
    if (index >= slot_count_ || !out) return false;
    const Slot& s = slots_[index];
    out->name      = s.name;
    out->state     = s.state;
    out->version   = s.mod ? s.mod->version : 0u;
    out->mem_bytes = s.mem_bytes;
    out->refcount  = s.refcount;
    out->error     = s.error;
    return true;
}

void ModuleLoader::unload_all() noexcept
{
    // Unload in waves: dependents (refcount == 0) first until no running
    // on-demand component remains. Permanent components have no deactivate hook.
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t i = 0; i < slot_count_; ++i) {
            if (slots_[i].state == KERNEL_APP_RUNNING && slots_[i].deactivate &&
                slots_[i].refcount == 0) {
                char err[32];
                if (unload(slots_[i].name, err, sizeof err))
                    progress = true;
            }
        }
    }
}

} // namespace kernel

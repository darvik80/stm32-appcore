#include "service/applet_component.h"

AppletComponent::AppletComponent(const AppletModule& mod, kernel::ModuleLoader& loader,
                                 const KernelApi* api, uint32_t mem_bytes) noexcept
    : mod_(mod), loader_(loader), api_(api), mem_bytes_(mem_bytes)
{
}

bool AppletComponent::init() noexcept
{
    if (registered_) return true;

    if (mod_.init && mod_.init(api_) != 0) return false;

    if (!loader_.register_builtin(&mod_, mem_bytes_)) {
        if (mod_.deinit) mod_.deinit();
        return false;
    }
    registered_ = true;
    return true;
}

void AppletComponent::stop() noexcept
{
    if (!registered_) return;
    if (loader_.state(mod_.name) == KERNEL_APP_RUNNING && mod_.deinit) {
        mod_.deinit();
    }
    loader_.unregister_builtin(mod_.name);
    registered_ = false;
}

bool AppletComponent::publish_on_demand() noexcept
{
    if (registered_) return true;

    if (!loader_.register_builtin_on_demand(&mod_, mem_bytes_, activate, deactivate, this)) {
        return false;
    }
    registered_ = true;
    return true;
}

int AppletComponent::activate(const AppletModule* mod, void* ctx) noexcept
{
    auto* self = static_cast<AppletComponent*>(ctx);
    if (!self || !mod) return -1;
    if (mod->init && mod->init(self->api_) != 0) return -1;
    return 0;
}

void AppletComponent::deactivate(const AppletModule* mod, void*) noexcept
{
    if (mod && mod->deinit) mod->deinit();
}

bool AppletComponent::healthy() const noexcept
{
    return registered_ && loader_.state(mod_.name) == KERNEL_APP_RUNNING;
}

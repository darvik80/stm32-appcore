#ifndef APPLET_COMPONENT_H
#define APPLET_COMPONENT_H

#include <cstdint>

#include "kernel/kernel_api.h"
#include "kernel/module_loader.h"
#include "service.h"

/**
 * @brief Firmware-resident component that also answers to an applet name.
 *
 * The module's code is linked into the image, but the loader table gets a
 * running slot for its name, so dynamic applets resolve its exports through
 * KernelAppletApi::get_function and console commands see it like any other
 * applet. init() runs the module entry point and then publishes the slot;
 * stop() runs deinit() and withdraws it.
 */
class AppletComponent final : public Service {
public:
    /**
     * @param[in] mod        Module descriptor compiled into the firmware.
     * @param[in] loader     Loader table that exposes @c mod.name to applets.
     * @param[in] api        KernelApi passed to the module entry point.
     * @param[in] mem_bytes  RAM footprint reported in the applet status.
     */
    AppletComponent(const AppletModule& mod, kernel::ModuleLoader& loader,
                    const KernelApi* api, uint32_t mem_bytes = 0) noexcept;

    const char* name() const override { return mod_.name; }

    bool init() noexcept override;
    void stop() noexcept override;
    bool healthy() const noexcept override;

    /**
     * @brief Publish as an on-demand applet instead of a service.
     *
     * The loader slot starts STOPPED; load() runs the module entry point and
     * unload() runs its deinit, so applets that are switched at run time keep
     * the console/autostart lifecycle while the code stays in firmware.
     */
    bool publish_on_demand() noexcept;

private:
    static int  activate(const AppletModule* mod, void* ctx) noexcept;
    static void deactivate(const AppletModule* mod, void* ctx) noexcept;

    const AppletModule&    mod_;
    kernel::ModuleLoader&  loader_;
    const KernelApi*       api_;
    uint32_t               mem_bytes_;
    bool                   registered_ = false;
};

#endif // APPLET_COMPONENT_H

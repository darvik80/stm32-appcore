#include "doctest.h"

#include <cstring>

#include "kernel/module_loader.h"
#include "service/applet_component.h"

namespace {

int g_component_inits   = 0;
int g_component_deinits = 0;
int g_component_init_rc = 0;

int component_init(const KernelApi*)
{
    ++g_component_inits;
    return g_component_init_rc;
}

void component_deinit()
{
    ++g_component_deinits;
}

const AppletModule kComponentMod = {
    KERNEL_ABI, "comp", KERNEL_VERSION(2, 0, 0),
    nullptr, 0,
    component_init, component_deinit, nullptr
};

} // namespace

TEST_SUITE("applet_component") {

TEST_CASE("the component publishes its applet name until stopped")
{
    g_component_inits = g_component_deinits = 0;
    g_component_init_rc = 0;

    kernel::ModuleLoader loader;
    KernelApi kapi{};
    kapi.abi = KERNEL_ABI;

    AppletComponent comp(kComponentMod, loader, &kapi, 512);
    CHECK(std::strcmp(comp.name(), "comp") == 0);
    CHECK(loader.state("comp") == KERNEL_APP_STOPPED);
    CHECK_FALSE(comp.healthy());

    REQUIRE(comp.init());
    CHECK(g_component_inits == 1);
    CHECK(loader.state("comp") == KERNEL_APP_RUNNING);
    CHECK(comp.healthy());

    KernelAppletStatus st{};
    REQUIRE(loader.info(0, &st));
    CHECK(st.state == KERNEL_APP_RUNNING);
    CHECK(st.mem_bytes == 512);

    comp.stop();
    CHECK(g_component_deinits == 1);
    CHECK(loader.state("comp") == KERNEL_APP_STOPPED);
    CHECK_FALSE(comp.healthy());

    comp.stop();   // idempotent while already stopped
    CHECK(g_component_deinits == 1);

    REQUIRE(comp.init());
    CHECK(loader.state("comp") == KERNEL_APP_RUNNING);
}

TEST_CASE("a builtin component stays out of unload_all")
{
    g_component_inits = g_component_deinits = 0;
    g_component_init_rc = 0;

    kernel::ModuleLoader loader;
    KernelApi kapi{};
    kapi.abi = KERNEL_ABI;

    AppletComponent comp(kComponentMod, loader, &kapi);
    REQUIRE(comp.init());
    loader.unload_all();
    CHECK(loader.state("comp") == KERNEL_APP_RUNNING);
    CHECK(g_component_deinits == 0);
}

TEST_CASE("a failing entry point leaves no slot behind")
{
    g_component_inits = g_component_deinits = 0;
    g_component_init_rc = -3;

    kernel::ModuleLoader loader;
    KernelApi kapi{};
    kapi.abi = KERNEL_ABI;

    AppletComponent comp(kComponentMod, loader, &kapi);
    CHECK_FALSE(comp.init());
    CHECK(g_component_inits == 1);
    CHECK(loader.count() == 0);
    CHECK_FALSE(comp.healthy());

    // A later retry after the fault clears is allowed.
    g_component_init_rc = 0;
    REQUIRE(comp.init());
    CHECK(loader.state("comp") == KERNEL_APP_RUNNING);
}

TEST_CASE("an on-demand component starts on load and stops on unload")
{
    g_component_inits = g_component_deinits = 0;
    g_component_init_rc = 0;

    kernel::ModuleLoader loader;
    KernelApi kapi{};
    kapi.abi = KERNEL_ABI;

    AppletComponent comp(kComponentMod, loader, &kapi, 256);
    REQUIRE(comp.publish_on_demand());
    CHECK(loader.state("comp") == KERNEL_APP_STOPPED);
    CHECK_FALSE(comp.healthy());

    CHECK(comp.publish_on_demand());   // idempotent
    CHECK(loader.count() == 1);

    char err[64] = "";
    REQUIRE(loader.load("comp", err, sizeof err));
    CHECK(g_component_inits == 1);
    CHECK(loader.state("comp") == KERNEL_APP_RUNNING);
    CHECK(comp.healthy());

    KernelAppletStatus st{};
    REQUIRE(loader.info(0, &st));
    CHECK(st.mem_bytes == 256);

    REQUIRE(loader.unload("comp", err, sizeof err));
    CHECK(g_component_deinits == 1);
    CHECK(loader.state("comp") == KERNEL_APP_STOPPED);
    CHECK_FALSE(comp.healthy());
}

} // namespace

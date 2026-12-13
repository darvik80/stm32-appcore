#include "doctest.h"

#include <cstring>

#include "kernel/event_loop.h"
#include "kernel/module_loader.h"

namespace {

struct FakeHttpApi {
    int (*register_route)(const char* path);
    int (*route_count)(void);
};

int g_http_inits   = 0;
int g_http_deinits = 0;
int g_routes       = 0;
int g_lazy_inits   = 0;
int g_lazy_deinits = 0;
int g_lazy_rc      = 0;
int g_site_inits   = 0;
int g_site_rc      = 0;

int lazy_activate(const AppletModule*, void*) noexcept
{
    ++g_lazy_inits;
    return g_lazy_rc;
}

void lazy_deactivate(const AppletModule*, void*) noexcept
{
    ++g_lazy_deinits;
}

int site_activate(const AppletModule*, void*) noexcept
{
    ++g_site_inits;
    return g_site_rc;
}

int fake_reg_route(const char*) { return ++g_routes; }
int fake_route_count()          { return g_routes; }

FakeHttpApi g_http_api{fake_reg_route, fake_route_count};

int http_init(const KernelApi*)
{
    ++g_http_inits;
    return 0;
}
void http_deinit() { ++g_http_deinits; g_routes = 0; }
void* http_get_fn(const char* name)
{
    if (std::strcmp(name, "http.v1") == 0) return &g_http_api;
    return nullptr;
}

const AppletModule kHttpMod = {
    KERNEL_ABI, "http", KERNEL_VERSION(1, 0, 0),
    nullptr, 0,
    http_init, http_deinit, http_get_fn
};

const char* const kSiteDeps[] = {"http"};
const AppletModule kSiteMod = {
    KERNEL_ABI, "site", KERNEL_VERSION(1, 0, 0),
    kSiteDeps, 1,
    nullptr, nullptr, nullptr
};

// Cyclic pair: a -> b -> a
const char* const kADeps[] = {"modb"};
const char* const kBDeps[] = {"moda"};
const AppletModule kModA = {KERNEL_ABI, "moda", 1, kADeps, 1, nullptr, nullptr, nullptr};
const AppletModule kModB = {KERNEL_ABI, "modb", 1, kBDeps, 1, nullptr, nullptr, nullptr};

// Wrong ABI
const AppletModule kOldAbi = {3u, "legacy", 1, nullptr, 0, nullptr, nullptr, nullptr};

struct TestRig {
    kernel::EventLoop    loop;
    kernel::ModuleLoader loader;

    TestRig()
    {
        g_http_inits = g_http_deinits = g_routes = 0;
        g_lazy_inits = g_lazy_deinits = 0;
        g_lazy_rc = g_site_inits = g_site_rc = 0;

        kernel::ModuleLoader::Config cfg{};
        cfg.loop = &loop;
        loader.configure(cfg);
    }

    bool on_demand(const AppletModule& mod, uint32_t mem = 0)
    {
        return loader.register_builtin_on_demand(&mod, mem, lazy_activate, lazy_deactivate, nullptr);
    }

    bool on_demand_site()
    {
        return loader.register_builtin_on_demand(&kSiteMod, 0, site_activate, lazy_deactivate, nullptr);
    }
};

} // namespace

TEST_SUITE("kernel_module_loader") {

TEST_CASE("loading a dependent starts its declared dependency and enforces refcount")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.on_demand(kHttpMod));
    REQUIRE(rig.on_demand(kSiteMod));

    REQUIRE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.state("site") == KERNEL_APP_RUNNING);
    CHECK(g_lazy_inits == 2);

    // Unloading "http" is refused while "site" depends on it.
    CHECK_FALSE(rig.loader.unload("http", err, sizeof err));
    CHECK(std::strstr(err, "in use") != nullptr);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);

    REQUIRE(rig.loader.unload("site", err, sizeof err));
    CHECK(rig.loader.state("site") == KERNEL_APP_STOPPED);

    REQUIRE(rig.loader.unload("http", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
    CHECK(g_lazy_deinits == 2);
}

TEST_CASE("an on-demand component is listed while stopped and loads later")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.on_demand(kHttpMod, 128));

    CHECK(rig.loader.count() == 1);
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
    KernelAppletStatus st{};
    REQUIRE(rig.loader.info(0, &st));
    CHECK(std::strcmp(st.name, "http") == 0);
    CHECK(st.state == KERNEL_APP_STOPPED);
    CHECK(st.mem_bytes == 128);

    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(rig.loader.count() == 1);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
}

TEST_CASE("cyclic dependencies are rejected cleanly")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.on_demand(kModA));
    REQUIRE(rig.on_demand(kModB));

    CHECK_FALSE(rig.loader.load("moda", err, sizeof err));
    CHECK(std::strstr(err, "cyclic") != nullptr);
    CHECK(rig.loader.state("moda") == KERNEL_APP_FAILED);
}

TEST_CASE("a failed start rolls back dependency refcount")
{
    TestRig rig;
    g_site_rc = -7;
    char err[64] = "";
    REQUIRE(rig.on_demand(kHttpMod));
    REQUIRE(rig.on_demand_site());

    CHECK_FALSE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.state("site") == KERNEL_APP_FAILED);
    CHECK(std::strstr(err, "init failed") != nullptr);
    CHECK(g_site_inits == 1);
    // "http" started as a dependency, but its refcount was rolled back.
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.unload("http", err, sizeof err));
}

TEST_CASE("names that are not built in are rejected")
{
    TestRig rig;
    char err[64] = "";

    CHECK_FALSE(rig.loader.load("ghost", err, sizeof err));
    CHECK(std::strstr(err, "not built in") != nullptr);
    CHECK(rig.loader.count() == 0);
}

TEST_CASE("a component with another ABI cannot be registered")
{
    TestRig rig;
    CHECK_FALSE(rig.loader.register_builtin(&kOldAbi));
    CHECK_FALSE(rig.on_demand(kOldAbi));
    CHECK(rig.loader.count() == 0);
}

TEST_CASE("a permanent builtin runs, resolves exports and refuses unload")
{
    TestRig rig;
    char err[64] = "";

    CHECK_FALSE(rig.loader.unregister_builtin("http"));
    REQUIRE(rig.loader.register_builtin(&kHttpMod, 4096));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.get_function("http", "http.v1") == &g_http_api);

    KernelAppletStatus st{};
    REQUIRE(rig.loader.info(0, &st));
    CHECK(std::strcmp(st.name, "http") == 0);
    CHECK(st.state == KERNEL_APP_RUNNING);
    CHECK(st.mem_bytes == 4096);
    CHECK(st.version == KERNEL_VERSION(1, 0, 0));

    // Already running: load is a no-op and nothing is called again.
    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(g_lazy_inits == 0);

    // Firmware code cannot be freed by an applet request.
    CHECK_FALSE(rig.loader.unload("http", err, sizeof err));
    CHECK(std::strstr(err, "built-in") != nullptr);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);

    // unload_all leaves permanent components alone.
    rig.loader.unload_all();
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);

    REQUIRE(rig.loader.unregister_builtin("http"));
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
    CHECK_FALSE(rig.loader.unregister_builtin("http"));
}

TEST_CASE("a dependent resolves a permanent builtin and holds a reference")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.loader.register_builtin(&kHttpMod));
    REQUIRE(rig.on_demand(kSiteMod));

    REQUIRE(rig.loader.load("site", err, sizeof err));
    CHECK(g_lazy_inits == 1);
    CHECK(rig.loader.get_function("http", "http.v1") == &g_http_api);

    CHECK_FALSE(rig.loader.unregister_builtin("http"));
    REQUIRE(rig.loader.unload("site", err, sizeof err));
    REQUIRE(rig.loader.unregister_builtin("http"));
}

TEST_CASE("a builtin cannot take a name that is already running")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.on_demand(kHttpMod));
    REQUIRE(rig.loader.load("http", err, sizeof err));

    CHECK_FALSE(rig.loader.register_builtin(&kHttpMod));
    CHECK_FALSE(rig.on_demand(kHttpMod));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
}

TEST_CASE("an on-demand builtin starts on load and stops on unload")
{
    TestRig rig;
    char err[64] = "";

    REQUIRE(rig.on_demand(kHttpMod, 512));
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);

    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(g_lazy_inits == 1);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.get_function("http", "http.v1") == &g_http_api);

    // Already running: the hook is not called a second time.
    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(g_lazy_inits == 1);

    REQUIRE(rig.loader.unload("http", err, sizeof err));
    CHECK(g_lazy_deinits == 1);
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);

    rig.loader.unload_all();
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
}

TEST_CASE("a failed on-demand builtin reports failure and can retry")
{
    TestRig rig;
    char err[64] = "";
    g_lazy_rc = -3;

    REQUIRE(rig.on_demand(kHttpMod));
    CHECK_FALSE(rig.loader.load("http", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_FAILED);
    CHECK(std::strstr(err, "init failed") != nullptr);
    CHECK(g_lazy_inits == 1);
    CHECK(g_lazy_deinits == 0);

    g_lazy_rc = 0;
    REQUIRE(rig.loader.load("http", err, sizeof err));
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);
    CHECK(g_lazy_inits == 2);
}

TEST_CASE("unload_all stops on-demand components in dependency order")
{
    TestRig rig;
    char err[64] = "";
    REQUIRE(rig.on_demand(kHttpMod));
    REQUIRE(rig.on_demand(kSiteMod));
    REQUIRE(rig.loader.load("site", err, sizeof err));
    CHECK(rig.loader.state("site") == KERNEL_APP_RUNNING);
    CHECK(rig.loader.state("http") == KERNEL_APP_RUNNING);

    rig.loader.unload_all();
    CHECK(rig.loader.state("site") == KERNEL_APP_STOPPED);
    CHECK(rig.loader.state("http") == KERNEL_APP_STOPPED);
    CHECK(g_lazy_deinits == 2);
}

} // namespace

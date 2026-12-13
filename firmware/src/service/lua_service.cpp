#include "service/lua_service.h"

#include <cstdio>
#include <cstring>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

namespace {

const KernelApi* g_api  = nullptr;
LuaService*      g_self = nullptr;
uint32_t         g_deadline_ms = 0;

uint32_t now_ms() noexcept
{
    return (g_api && g_api->sys && g_api->sys->now_ms) ? g_api->sys->now_ms() : 0u;
}

void copy_text(char* dst, size_t cap, const char* src) noexcept
{
    if (!dst || cap == 0) return;
    size_t n = 0;
    if (src) {
        while (src[n] && n + 1 < cap) {
            char c = src[n];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            dst[n] = c;
            ++n;
        }
    }
    dst[n] = '\0';
}

bool split_path(const char* in, KernelVolume& vol, const char*& path) noexcept
{
    if (!in || *in == '\0') return false;
    if (std::strncmp(in, "flash:", 6) == 0) {
        vol  = KERNEL_VOL_FLASH;
        path = in + 6;
    } else if (std::strncmp(in, "sd:", 3) == 0) {
        vol  = KERNEL_VOL_CARD;
        path = in + 3;
    } else {
        vol  = KERNEL_VOL_FLASH;
        path = in;
    }
    return *path != '\0';
}

const KernelFsApi* fs() noexcept
{
    return (g_api && g_api->fs) ? g_api->fs : nullptr;
}

const KernelAppletApi* applets() noexcept
{
    return (g_api && g_api->applet) ? g_api->applet : nullptr;
}

int push_error(lua_State* L, const char* msg) noexcept
{
    lua_pushnil(L);
    lua_pushstring(L, msg ? msg : "error");
    return 2;
}

const char* state_name(KernelAppletState st) noexcept
{
    switch (st) {
    case KERNEL_APP_STOPPED: return "stopped";
    case KERNEL_APP_RUNNING: return "running";
    case KERNEL_APP_FAILED:  return "failed";
    case KERNEL_APP_MISSING: return "missing";
    }
    return "unknown";
}

void log_write(lua_State* L, KernelLogLevel level) noexcept
{
    const char* msg = luaL_checkstring(L, 1);
    if (g_api && g_api->log && g_api->log->write) {
        g_api->log->write(level, "lua", msg);
    }
}

//--- kernel.sys -------------------------------------------------------------

int sys_now_ms(lua_State* L)
{
    lua_pushinteger(L, static_cast<lua_Integer>(now_ms()));
    return 1;
}

int sys_uptime_s(lua_State* L)
{
    const uint32_t s = (g_api && g_api->sys && g_api->sys->uptime_s) ? g_api->sys->uptime_s() : 0u;
    lua_pushinteger(L, static_cast<lua_Integer>(s));
    return 1;
}

int sys_reboot(lua_State* L)
{
    lua_Integer delay = luaL_optinteger(L, 1, 100);
    if (delay < 0) delay = 0;
    if (delay > 5000) delay = 5000;
    if (!g_api || !g_api->sys || !g_api->sys->reboot) return push_error(L, "reboot unavailable");
    g_api->sys->reboot(static_cast<uint32_t>(delay));
    lua_pushboolean(L, 1);
    return 1;
}

int sys_metrics(lua_State* L)
{
    if (!g_api || !g_api->sys || !g_api->sys->metrics) return push_error(L, "metrics unavailable");

    KernelMetrics m{};
    g_api->sys->metrics(&m);
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, static_cast<lua_Integer>(m.uptime_s));           lua_setfield(L, -2, "uptime_s");
    lua_pushinteger(L, static_cast<lua_Integer>(m.cpu_permille));       lua_setfield(L, -2, "cpu_permille");
    lua_pushinteger(L, static_cast<lua_Integer>(m.free_ram_bytes));     lua_setfield(L, -2, "free_ram_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(m.min_free_ram_bytes)); lua_setfield(L, -2, "min_free_ram_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(m.total_ram_bytes));    lua_setfield(L, -2, "total_ram_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(m.flash_used_bytes));   lua_setfield(L, -2, "flash_used_bytes");
    lua_pushinteger(L, static_cast<lua_Integer>(m.flash_total_bytes));  lua_setfield(L, -2, "flash_total_bytes");
    if (g_self) {
        lua_pushinteger(L, static_cast<lua_Integer>(g_self->pool().used()));
        lua_setfield(L, -2, "lua_used_bytes");
        lua_pushinteger(L, static_cast<lua_Integer>(g_self->pool().peak()));
        lua_setfield(L, -2, "lua_peak_bytes");
        lua_pushinteger(L, static_cast<lua_Integer>(LuaPool::capacity()));
        lua_setfield(L, -2, "lua_arena_bytes");
    }
    return 1;
}

//--- kernel.fs --------------------------------------------------------------

int fs_read(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!split_path(path, vol, path)) return push_error(L, "empty path");
    const KernelFsApi* f = fs();
    if (!f || !f->open_read) return push_error(L, "fs unavailable");

    uint32_t size = 0;
    if (!f->open_read(vol, path, &size)) return push_error(L, "open failed");
    if (size > LuaService::kMaxFsReadBytes) {
        f->close_read(vol);
        return push_error(L, "file too large");
    }

    luaL_checkstack(L, 2, "fs.read");
    const int base = lua_gettop(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    uint8_t chunk[192];
    uint32_t off = 0;
    while (off < size) {
        uint32_t want = size - off;
        if (want > sizeof chunk) want = sizeof chunk;
        const int n = f->read_at(vol, off, chunk, want);
        if (n <= 0) {
            f->close_read(vol);
            lua_settop(L, base);
            return push_error(L, "read failed");
        }
        luaL_addlstring(&b, reinterpret_cast<const char*>(chunk), static_cast<size_t>(n));
        off += static_cast<uint32_t>(n);
    }
    f->close_read(vol);
    luaL_pushresult(&b);
    return 1;
}

int fs_write(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* data = luaL_checklstring(L, 2, &len);
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!split_path(path, vol, path)) return push_error(L, "empty path");
    if (len > LuaService::kMaxFsWriteBytes) return push_error(L, "data too large");
    const KernelFsApi* f = fs();
    if (!f || !f->write_begin) return push_error(L, "fs unavailable");

    if (!f->write_begin(vol, path)) return push_error(L, "write_begin failed");
    size_t off = 0;
    while (off < len) {
        const size_t want = (len - off) < 192u ? (len - off) : 192u;
        if (!f->write_chunk(vol, reinterpret_cast<const uint8_t*>(data) + off,
                            static_cast<uint32_t>(want))) {
            if (f->write_abort) f->write_abort(vol);
            return push_error(L, "write failed");
        }
        off += want;
    }
    if (!f->write_end(vol)) {
        if (f->write_abort) f->write_abort(vol);
        return push_error(L, "write_end failed");
    }
    lua_pushboolean(L, 1);
    return 1;
}

struct ListCtx {
    lua_State* L;
    int        table;
    int        next;
};

int list_cb(const char* name, uint32_t, int is_dir, void* raw)
{
    auto* c = static_cast<ListCtx*>(raw);
    if (!name || std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) return 1;
    char item[96];
    std::snprintf(item, sizeof item, "%s%s", name, is_dir ? "/" : "");
    lua_pushstring(c->L, item);
    lua_rawseti(c->L, c->table, c->next++);
    return 1;
}

int fs_list(lua_State* L)
{
    const char* path = luaL_optstring(L, 1, "");
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (path[0] != '\0') {
        if (!split_path(path, vol, path)) return push_error(L, "empty path");
    }
    const KernelFsApi* f = fs();
    if (!f || !f->list_dir) return push_error(L, "fs unavailable");

    luaL_checkstack(L, 2, "fs.list");
    lua_newtable(L);
    ListCtx ctx{L, lua_gettop(L), 1};
    if (!f->list_dir(vol, path, list_cb, &ctx)) {
        lua_pop(L, 1);
        return push_error(L, "list failed");
    }
    return 1;
}

int fs_exists(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!split_path(path, vol, path)) return push_error(L, "empty path");
    const KernelFsApi* f = fs();
    if (!f || !f->stat) return push_error(L, "fs unavailable");
    KernelFileStat st{};
    lua_pushboolean(L, f->stat(vol, path, &st) ? 1 : 0);
    return 1;
}

int fs_remove(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!split_path(path, vol, path)) return push_error(L, "empty path");
    const KernelFsApi* f = fs();
    if (!f || !f->remove) return push_error(L, "fs unavailable");
    lua_pushboolean(L, f->remove(vol, path) ? 1 : 0);
    return 1;
}

int fs_usage(lua_State* L)
{
    KernelVolume vol = KERNEL_VOL_FLASH;
    const char* arg = luaL_optstring(L, 1, "flash");
    if (!split_path(arg, vol, arg)) return push_error(L, "empty path");
    const KernelFsApi* f = fs();
    if (!f || !f->usage) return push_error(L, "fs unavailable");
    uint32_t used = 0, total = 0, block = 0;
    if (!f->usage(vol, &used, &total, &block)) return push_error(L, "usage unavailable");
    lua_pushinteger(L, static_cast<lua_Integer>(used));
    lua_pushinteger(L, static_cast<lua_Integer>(total));
    lua_pushinteger(L, static_cast<lua_Integer>(block));
    return 3;
}

//--- kernel.log -------------------------------------------------------------

int log_debug(lua_State* L) { log_write(L, KERNEL_LOG_DEBUG); return 0; }
int log_info(lua_State* L)  { log_write(L, KERNEL_LOG_INFO);  return 0; }
int log_warn(lua_State* L)  { log_write(L, KERNEL_LOG_WARN);  return 0; }
int log_error(lua_State* L) { log_write(L, KERNEL_LOG_ERROR); return 0; }

//--- kernel.hw / kernel.gpio ------------------------------------------------

bool led_api() noexcept
{
    return g_api && g_api->hw && g_api->hw->led_get && g_api->hw->led_set;
}

int hw_led(lua_State* L)
{
    if (!led_api()) return push_error(L, "led unavailable");
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        g_api->hw->led_set(0, lua_toboolean(L, 1));
    }
    lua_pushboolean(L, g_api->hw->led_get(0) ? 1 : 0);
    return 1;
}

int hw_board(lua_State* L)
{
    if (!g_api || !g_api->hw || !g_api->hw->board_info) return push_error(L, "board info unavailable");
    KernelBoardInfo info{};
    g_api->hw->board_info(&info);
    lua_createtable(L, 0, 5);
    lua_pushstring(L, info.app_name ? info.app_name : ""); lua_setfield(L, -2, "app_name");
    lua_pushstring(L, info.version ? info.version : "");   lua_setfield(L, -2, "version");
    lua_pushstring(L, info.vendor ? info.vendor : "");     lua_setfield(L, -2, "vendor");
    lua_pushstring(L, info.model ? info.model : "");       lua_setfield(L, -2, "model");
    lua_pushstring(L, info.chip ? info.chip : "");         lua_setfield(L, -2, "chip");
    return 1;
}

bool line_known(const char* name) noexcept
{
    return name && std::strcmp(name, "led") == 0;
}

int gpio_get(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    if (!line_known(name)) return push_error(L, "unknown line");
    if (!led_api()) return push_error(L, "led unavailable");
    lua_pushboolean(L, g_api->hw->led_get(0) ? 1 : 0);
    return 1;
}

int gpio_set(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    if (!line_known(name)) return push_error(L, "unknown line");
    if (!led_api()) return push_error(L, "led unavailable");
    g_api->hw->led_set(0, lua_toboolean(L, 2));
    lua_pushboolean(L, g_api->hw->led_get(0) ? 1 : 0);
    return 1;
}

int gpio_lines(lua_State* L)
{
    lua_createtable(L, 1, 0);
    lua_pushstring(L, "led");
    lua_rawseti(L, -2, 1);
    return 1;
}

//--- kernel.net -------------------------------------------------------------

int net_up(lua_State* L)
{
    if (!g_api || !g_api->net || !g_api->net->is_up) return push_error(L, "net unavailable");
    lua_pushboolean(L, g_api->net->is_up() ? 1 : 0);
    return 1;
}

int net_ip(lua_State* L)
{
    if (!g_api || !g_api->net || !g_api->net->ip) return push_error(L, "net unavailable");
    const char* ip = g_api->net->ip();
    lua_pushstring(L, ip ? ip : "");
    return 1;
}

int net_status(lua_State* L)
{
    if (!g_api || !g_api->netctl || !g_api->netctl->status) return push_error(L, "net status unavailable");
    KernelNetCtlStatus s{};
    if (!g_api->netctl->status(&s)) return push_error(L, "net status unavailable");
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, static_cast<lua_Integer>(s.baud));       lua_setfield(L, -2, "baud");
    lua_pushinteger(L, static_cast<lua_Integer>(s.tx_frames));  lua_setfield(L, -2, "tx_frames");
    lua_pushinteger(L, static_cast<lua_Integer>(s.rx_frames));  lua_setfield(L, -2, "rx_frames");
    lua_pushinteger(L, static_cast<lua_Integer>(s.crc_errors)); lua_setfield(L, -2, "crc_errors");
    lua_pushinteger(L, static_cast<lua_Integer>(s.rssi));       lua_setfield(L, -2, "rssi");
    lua_pushboolean(L, s.ready ? 1 : 0);                        lua_setfield(L, -2, "ready");
    lua_pushboolean(L, s.associated ? 1 : 0);                   lua_setfield(L, -2, "associated");
    lua_pushboolean(L, s.has_ip ? 1 : 0);                       lua_setfield(L, -2, "has_ip");
    lua_pushstring(L, reinterpret_cast<const char*>(s.ip));     lua_setfield(L, -2, "ip");
    return 1;
}

//--- kernel.config (never exposes credentials) ------------------------------

int config_get(lua_State* L)
{
    const char* key = luaL_checkstring(L, 1);
    if (!g_api || !g_api->config) return push_error(L, "config unavailable");
    const KernelConfigApi* c = g_api->config;

    if (std::strcmp(key, "wifi_ssid") == 0) {
        lua_pushstring(L, c->wifi_ssid ? c->wifi_ssid() : "");
    } else if (std::strcmp(key, "iot_host") == 0) {
        lua_pushstring(L, c->iot_host ? c->iot_host() : "");
    } else if (std::strcmp(key, "iot_product") == 0) {
        lua_pushstring(L, c->iot_product ? c->iot_product() : "");
    } else if (std::strcmp(key, "iot_device") == 0) {
        lua_pushstring(L, c->iot_device ? c->iot_device() : "");
    } else if (std::strcmp(key, "iot_dtls") == 0) {
        lua_pushboolean(L, (c->iot_dtls && c->iot_dtls()) ? 1 : 0);
    } else if (std::strcmp(key, "iot_mqtts") == 0) {
        lua_pushboolean(L, (c->iot_mqtts && c->iot_mqtts()) ? 1 : 0);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

//--- kernel.applets ---------------------------------------------------------

int applets_list(lua_State* L)
{
    const KernelAppletApi* a = applets();
    if (!a || !a->count || !a->info) return push_error(L, "applet api unavailable");
    const uint32_t count = a->count();
    luaL_checkstack(L, 4, "applets.list");
    lua_createtable(L, static_cast<int>(count), 0);
    int n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        KernelAppletStatus st{};
        if (!a->info(i, &st)) continue;
        lua_createtable(L, 0, 2);
        lua_pushstring(L, st.name ? st.name : "");
        lua_setfield(L, -2, "name");
        lua_pushstring(L, state_name(st.state));
        lua_setfield(L, -2, "state");
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int applets_state(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const KernelAppletApi* a = applets();
    if (!a || !a->state) return push_error(L, "applet api unavailable");
    lua_pushstring(L, state_name(a->state(name)));
    return 1;
}

int applets_start(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const KernelAppletApi* a = applets();
    if (!a || !a->load) return push_error(L, "applet api unavailable");
    char err[64] = "";
    if (!a->load(name, err, sizeof err)) return push_error(L, err[0] ? err : "start failed");
    lua_pushboolean(L, 1);
    return 1;
}

int applets_stop(lua_State* L)
{
    const char* name = luaL_checkstring(L, 1);
    const KernelAppletApi* a = applets();
    if (!a || !a->unload) return push_error(L, "applet api unavailable");
    if (std::strcmp(name, "uart") == 0) return push_error(L, "uart hosts this console and cannot stop");
    char err[64] = "";
    if (!a->unload(name, err, sizeof err)) return push_error(L, err[0] ? err : "stop failed");
    lua_pushboolean(L, 1);
    return 1;
}

//--- print ------------------------------------------------------------------

int lua_print(lua_State* L)
{
    const int top = lua_gettop(L);
    luaL_checkstack(L, 2, "print");
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= top; ++i) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, nullptr);
        size_t len = 0;
        const char* s = lua_tolstring(L, -1, &len);
        if (s && len > 240u) len = 240u;
        if (s) luaL_addlstring(&b, s, len);
        lua_pop(L, 1);
    }
    luaL_pushresult(&b);
    const char* msg = lua_tostring(L, -1);
    if (g_api && g_api->log && g_api->log->write) {
        g_api->log->write(KERNEL_LOG_INFO, "lua", msg ? msg : "");
    }
    return 0;
}

//--- state setup ------------------------------------------------------------

void add_lib(lua_State* L, const char* name, const luaL_Reg* fns)
{
    lua_createtable(L, 0, 0);
    luaL_setfuncs(L, fns, 0);
    lua_setfield(L, -2, name);
}

int setup_state(lua_State* L)
{
    static const luaL_Reg libs[] = {
        {LUA_GNAME,       luaopen_base},
        {LUA_COLIBNAME,   luaopen_coroutine},
        {LUA_TABLIBNAME,  luaopen_table},
        {LUA_STRLIBNAME,  luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8},
        {nullptr, nullptr},
    };
    for (const luaL_Reg* lib = libs; lib->func; ++lib) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }

    // No access to the newlib stdio layer from scripts.
    lua_pushnil(L); lua_setglobal(L, "dofile");
    lua_pushnil(L); lua_setglobal(L, "loadfile");

    lua_pushcfunction(L, lua_print);
    lua_setglobal(L, "print");

    static const luaL_Reg sys_fns[] = {
        {"now_ms", sys_now_ms}, {"uptime_s", sys_uptime_s},
        {"metrics", sys_metrics}, {"reboot", sys_reboot}, {nullptr, nullptr},
    };
    static const luaL_Reg log_fns[] = {
        {"debug", log_debug}, {"info", log_info}, {"warn", log_warn},
        {"error", log_error}, {nullptr, nullptr},
    };
    static const luaL_Reg fs_fns[] = {
        {"read", fs_read}, {"write", fs_write}, {"list", fs_list}, {"exists", fs_exists},
        {"remove", fs_remove}, {"usage", fs_usage}, {nullptr, nullptr},
    };
    static const luaL_Reg hw_fns[] = {
        {"led", hw_led}, {"board", hw_board}, {nullptr, nullptr},
    };
    static const luaL_Reg gpio_fns[] = {
        {"get", gpio_get}, {"set", gpio_set}, {"lines", gpio_lines}, {nullptr, nullptr},
    };
    static const luaL_Reg net_fns[] = {
        {"up", net_up}, {"ip", net_ip}, {"status", net_status}, {nullptr, nullptr},
    };
    static const luaL_Reg config_fns[] = {
        {"get", config_get}, {nullptr, nullptr},
    };
    static const luaL_Reg applet_fns[] = {
        {"list", applets_list}, {"state", applets_state},
        {"start", applets_start}, {"stop", applets_stop}, {nullptr, nullptr},
    };

    lua_createtable(L, 0, 8);
    add_lib(L, "sys", sys_fns);
    add_lib(L, "log", log_fns);
    add_lib(L, "fs", fs_fns);
    add_lib(L, "hw", hw_fns);
    add_lib(L, "gpio", gpio_fns);
    add_lib(L, "net", net_fns);
    add_lib(L, "config", config_fns);
    add_lib(L, "applets", applet_fns);
    lua_setglobal(L, "kernel");
    return 0;
}

void timeout_hook(lua_State* L, lua_Debug*)
{
    if (static_cast<uint32_t>(now_ms() - g_deadline_ms) >= LuaService::kTimeoutMs) {
        luaL_error(L, "script exceeded %d ms", static_cast<int>(LuaService::kTimeoutMs));
    }
}

void* lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) noexcept
{
    return static_cast<LuaPool*>(ud)->alloc(ptr, osize, nsize);
}

} // namespace

struct LuaService::Reader {
    const KernelFsApi* fs = nullptr;
    KernelVolume       vol = KERNEL_VOL_FLASH;
    uint32_t           size = 0;
    uint32_t           off = 0;
    bool               failed = false;
    char               buf[192];

    static const char* read(lua_State*, void* ud, size_t* len) noexcept
    {
        auto* r = static_cast<Reader*>(ud);
        if (r->off >= r->size) {
            *len = 0;
            return nullptr;
        }
        uint32_t want = r->size - r->off;
        if (want > sizeof r->buf) want = sizeof r->buf;
        const int n = r->fs->read_at(r->vol, r->off, reinterpret_cast<uint8_t*>(r->buf), want);
        if (n <= 0) {
            r->failed = true;
            *len = 0;
            return nullptr;
        }
        r->off += static_cast<uint32_t>(n);
        *len = static_cast<size_t>(n);
        return r->buf;
    }
};

LuaService::LuaService(const KernelApi* api) noexcept
    : api_(api)
{
    g_api  = api;
    g_self = this;
}

LuaService::~LuaService()
{
    close_state();
    if (g_self == this) g_self = nullptr;
}

bool lua_console_command(const char* arg, char* out, size_t cap, void*) noexcept
{
    return g_self && g_self->command(arg, out, static_cast<uint32_t>(cap));
}

bool LuaService::init() noexcept
{
    if (!api_ || !api_->sys || !api_->log) return false;
    ready_ = true;
    return true;
}

void LuaService::stop() noexcept
{
    close_state();
    ready_ = false;
}

bool LuaService::healthy() const noexcept
{
    return ready_;
}

void LuaService::set_last(const char* msg) noexcept
{
    copy_text(last_, sizeof last_, msg && *msg ? msg : "none");
}

bool LuaService::create_state() noexcept
{
    pool_.reset();
    state_ = lua_newstate(lua_alloc, &pool_);
    if (!state_) {
        set_last("lua arena exhausted");
        return false;
    }

    lua_pushcfunction(state_, setup_state);
    const int rc = lua_pcall(state_, 0, 0, 0);
    if (rc != LUA_OK) {
        const char* msg = lua_tostring(state_, -1);
        set_last(msg ? msg : "state setup failed");
        lua_settop(state_, 0);
        close_state();
        return false;
    }
    lua_gc(state_, LUA_GCCOLLECT, 0);
    return true;
}

void LuaService::close_state() noexcept
{
    if (state_) {
        lua_close(state_);
        state_ = nullptr;
    }
    pool_.reset();
}

bool LuaService::run_status(char* out, uint32_t cap) noexcept
{
    std::snprintf(out, cap,
                  "!OK loaded=%d used=%lu peak=%lu arena=%lu runs=%lu last=\"%s\"\n",
                  state_ ? 1 : 0,
                  static_cast<unsigned long>(pool_.used()),
                  static_cast<unsigned long>(pool_.peak()),
                  static_cast<unsigned long>(LuaPool::capacity()),
                  static_cast<unsigned long>(runs_), last_);
    return true;
}

bool LuaService::run_file(const char* path, char* out, uint32_t cap) noexcept
{
    KernelVolume vol = KERNEL_VOL_FLASH;
    if (!split_path(path, vol, path) || std::strlen(path) > 80) {
        copy_text(out, cap, "usage: !LUA run [flash:|sd:]<path>");
        return false;
    }
    const KernelFsApi* f = fs();
    if (!f || !f->open_read || !f->read_at || !f->close_read) {
        copy_text(out, cap, "fs unavailable");
        return false;
    }

    KernelFileStat st{};
    if (!f->stat || !f->stat(vol, path, &st) || st.is_dir) {
        copy_text(out, cap, "script not found");
        return false;
    }
    if (st.size > kMaxScriptBytes) {
        copy_text(out, cap, "script too large");
        return false;
    }

    if (!state_ && !create_state()) {
        copy_text(out, cap, last_);
        return false;
    }

    uint32_t size = 0;
    if (!f->open_read(vol, path, &size)) {
        copy_text(out, cap, "open failed");
        return false;
    }

    Reader r;
    r.fs   = f;
    r.vol  = vol;
    r.size = size;

    char chunk[96];
    std::snprintf(chunk, sizeof chunk, "@%s", path);
    int rc = lua_load(state_, &Reader::read, &r, chunk, nullptr);
    f->close_read(vol);

    if (r.failed) {
        set_last("script read failed");
        copy_text(out, cap, last_);
        lua_settop(state_, 0);
        return false;
    }
    if (rc != LUA_OK) {
        const char* msg = lua_tostring(state_, -1);
        set_last(msg);
        copy_text(out, cap, last_);
        lua_settop(state_, 0);
        return false;
    }

    const uint32_t started = now_ms();
    g_deadline_ms = started;
    lua_sethook(state_, timeout_hook, LUA_MASKCOUNT, 2000);
    rc = lua_pcall(state_, 0, 0, 0);
    lua_sethook(state_, nullptr, 0, 0);
    const uint32_t elapsed = now_ms() - started;

    if (rc != LUA_OK) {
        const char* msg = lua_tostring(state_, -1);
        set_last(msg);
        if (msg) {
            char reason[160];
            copy_text(reason, sizeof reason, msg);
            std::snprintf(out, cap, "%s", reason);
        } else {
            copy_text(out, cap, "script error");
        }
        lua_settop(state_, 0);
        lua_gc(state_, LUA_GCCOLLECT, 0);
        return false;
    }

    lua_settop(state_, 0);
    lua_gc(state_, LUA_GCCOLLECT, 0);
    ++runs_;
    set_last("ok");
    std::snprintf(out, cap, "!OK %s %lums\n", path, static_cast<unsigned long>(elapsed));
    return true;
}

bool LuaService::command(const char* arg, char* out, uint32_t cap) noexcept
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!ready_) {
        copy_text(out, cap, "lua service is not running");
        return false;
    }

    char args[128];
    copy_text(args, sizeof args, arg ? arg : "");
    char* p = args;
    while (*p == ' ') ++p;
    if (*p == '\0' || std::strcmp(p, "status") == 0) return run_status(out, cap);

    char* verb = p;
    while (*p && *p != ' ') ++p;
    if (*p) *p++ = '\0';
    while (*p == ' ') ++p;

    if (std::strcmp(verb, "stop") == 0) {
        close_state();
        set_last("stopped");
        std::snprintf(out, cap, "!OK\n");
        return true;
    }
    if (std::strcmp(verb, "run") == 0) {
        if (*p == '\0') {
            copy_text(out, cap, "usage: !LUA run [flash:|sd:]<path>");
            return false;
        }
        return run_file(p, out, cap);
    }

    copy_text(out, cap, "usage: !LUA [run <path>|stop|status]");
    return false;
}

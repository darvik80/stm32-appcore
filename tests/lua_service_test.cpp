#include "doctest.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "kernel/kernel_api.h"
#include "service/lua_service.h"

namespace {

struct FakeKernel {
    std::map<std::string, std::string> files;
    std::vector<std::string>           logs;
    std::vector<std::string>           loaded;
    std::vector<std::string>           unloaded;
    std::string                        open_path;
    std::string                        write_path;
    std::string                        write_buf;
    bool                               writing = false;
    bool                               led = false;
    bool                               rebooted = false;
    uint32_t                           reboot_delay = 0;
    uint32_t                           now_value = 1234;
    uint32_t                           now_step = 0;

    KernelApi api{};
    KernelSysApi sys{};
    KernelLogApi log{};
    KernelHwApi hw{};
    KernelConfigApi config{};
    KernelFsApi fs{};
    KernelAppletApi applet{};
    KernelNetApi net{};
    KernelNetCtlApi netctl{};

    static FakeKernel* s;

    FakeKernel()
    {
        s = this;

        sys.now_ms = []() -> uint32_t {
            const uint32_t v = s->now_value;
            s->now_value += s->now_step;
            return v;
        };
        sys.uptime_s = []() -> uint32_t { return 77u; };
        sys.reboot = [](uint32_t delay) {
            s->rebooted = true;
            s->reboot_delay = delay;
        };
        sys.metrics = [](KernelMetrics* out) {
            out->uptime_s = 77;
            out->free_ram_bytes = 40000;
            out->total_ram_bytes = 131072;
        };

        log.write = [](KernelLogLevel, const char* tag, const char* msg) {
            s->logs.push_back(std::string(tag ? tag : "") + "|" + (msg ? msg : ""));
        };
        log.level = []() -> KernelLogLevel { return KERNEL_LOG_INFO; };

        hw.led_get = [](uint8_t) -> int { return s->led ? 1 : 0; };
        hw.led_set = [](uint8_t, int on) { s->led = on != 0; };
        hw.board_info = [](KernelBoardInfo* out) {
            out->app_name = "stm32-appcore";
            out->version = "0.2.0";
            out->vendor = "cogitor";
            out->model = "STM32F407VET6";
            out->chip = "STM32F407";
        };

        config.wifi_ssid = []() -> const char* { return "lab"; };
        config.wifi_pass = []() -> const char* { return "wifi-secret"; };
        config.upload_token = []() -> const char* { return "upload-secret"; };
        config.iot_host = []() -> const char* { return "mqtt.example"; };
        config.iot_product = []() -> const char* { return "prod"; };
        config.iot_device = []() -> const char* { return "dev"; };
        config.iot_token = []() -> const char* { return "iot-secret"; };
        config.iot_dtls = []() -> int { return 1; };
        config.iot_mqtts = []() -> int { return 0; };

        fs.mounted = [](KernelVolume) -> int { return 1; };
        fs.usage = [](KernelVolume, uint32_t* u, uint32_t* t, uint32_t* bs) -> int {
            *u = 2; *t = 100; if (bs) *bs = 4096;
            return 1;
        };
        fs.stat = [](KernelVolume, const char* path, KernelFileStat* out) -> int {
            const auto it = s->files.find(path ? path : "");
            if (it == s->files.end()) return 0;
            out->size = static_cast<uint32_t>(it->second.size());
            out->is_dir = 0;
            return 1;
        };
        fs.list_dir = [](KernelVolume, const char*, KernelDirCb cb, void* ctx) -> int {
            for (const auto& kv : s->files) {
                if (!cb(kv.first.c_str(), static_cast<uint32_t>(kv.second.size()), 0, ctx)) break;
            }
            return 1;
        };
        fs.remove = [](KernelVolume, const char* path) -> int {
            return s->files.erase(path ? path : "") > 0 ? 1 : 0;
        };
        fs.open_read = [](KernelVolume, const char* path, uint32_t* size) -> int {
            const auto it = s->files.find(path ? path : "");
            if (it == s->files.end()) return 0;
            s->open_path = it->first;
            if (size) *size = static_cast<uint32_t>(it->second.size());
            return 1;
        };
        fs.read_at = [](KernelVolume, uint32_t off, uint8_t* dst, uint32_t cap) -> int {
            const std::string& data = s->files[s->open_path];
            if (off >= data.size()) return 0;
            uint32_t n = static_cast<uint32_t>(data.size() - off);
            if (n > cap) n = cap;
            std::memcpy(dst, data.data() + off, n);
            return static_cast<int>(n);
        };
        fs.close_read = [](KernelVolume) { s->open_path.clear(); };
        fs.write_begin = [](KernelVolume, const char* path) -> int {
            if (s->writing) return 0;
            s->writing = true;
            s->write_path = path ? path : "";
            s->write_buf.clear();
            return 1;
        };
        fs.write_chunk = [](KernelVolume, const uint8_t* data, uint32_t len) -> int {
            if (!s->writing) return 0;
            s->write_buf.append(reinterpret_cast<const char*>(data), len);
            return 1;
        };
        fs.write_end = [](KernelVolume) -> int {
            if (!s->writing) return 0;
            s->files[s->write_path] = s->write_buf;
            s->writing = false;
            return 1;
        };
        fs.write_abort = [](KernelVolume) { s->writing = false; s->write_buf.clear(); };

        applet.count = []() -> uint32_t { return 3u; };
        applet.info = [](uint32_t i, KernelAppletStatus* out) -> int {
            static const char* names[] = {"uart", "http", "iot"};
            if (i >= 3) return 0;
            out->name = names[i];
            out->state = (i == 2) ? KERNEL_APP_STOPPED : KERNEL_APP_RUNNING;
            return 1;
        };
        applet.state = [](const char* name) -> KernelAppletState {
            if (name && std::strcmp(name, "iot") == 0) return KERNEL_APP_STOPPED;
            return KERNEL_APP_RUNNING;
        };
        applet.load = [](const char* name, char*, uint32_t) -> int {
            s->loaded.push_back(name ? name : "");
            return 1;
        };
        applet.unload = [](const char* name, char*, uint32_t) -> int {
            s->unloaded.push_back(name ? name : "");
            return 1;
        };
        applet.get_function = [](const char*, const char*) -> void* { return nullptr; };

        net.is_up = []() -> int { return 1; };
        net.ip = []() -> const char* { return "192.168.1.5"; };

        netctl.status = [](KernelNetCtlStatus* out) -> int {
            out->ready = 1;
            out->associated = 1;
            out->has_ip = 1;
            out->baud = 921600;
            out->rssi = -52;
            out->tx_frames = 10;
            out->rx_frames = 20;
            std::snprintf(reinterpret_cast<char*>(out->ip), sizeof out->ip, "192.168.1.5");
            return 1;
        };

        api.abi     = KERNEL_ABI;
        api.sys     = &sys;
        api.log     = &log;
        api.hw      = &hw;
        api.config  = &config;
        api.fs      = &fs;
        api.net     = &net;
        api.applet  = &applet;
        api.netctl  = &netctl;
    }

    std::string run(LuaService& svc, const char* arg)
    {
        char out[512] = {};
        svc.command(arg, out, sizeof out);
        return out;
    }
};

FakeKernel* FakeKernel::s = nullptr;

} // namespace

TEST_SUITE("lua_service") {

TEST_CASE("status reports the lazy state")
{
    FakeKernel fk;
    REQUIRE(fk.api.sys != nullptr);
    LuaService svc(&fk.api);
    REQUIRE(svc.init());

    const std::string st = fk.run(svc, "status");
    CHECK(st.rfind("!OK loaded=0", 0) == 0);
    CHECK(st.find("arena=24576") != std::string::npos);
}

TEST_CASE("a script uses the kernel bindings and print goes to the log")
{
    FakeKernel fk;
    fk.files["apps/t.lua"] =
        "assert(kernel.sys.uptime_s() == 77)\n"
        "assert(kernel.hw.board().chip == 'STM32F407')\n"
        "assert(kernel.gpio.set('led', true) == true)\n"
        "assert(kernel.fs.write('out.txt', 'abc'))\n"
        "assert(kernel.fs.read('out.txt') == 'abc')\n"
        "assert(kernel.fs.exists('out.txt') == true)\n"
        "assert(#kernel.fs.list() >= 2)\n"
        "assert(kernel.net.status().ready == true)\n"
        "assert(kernel.applets.state('iot') == 'stopped')\n"
        "assert(kernel.applets.start('iot') == true)\n"
        "assert(kernel.config.get('iot_host') == 'mqtt.example')\n"
        "assert(kernel.config.get('iot_token') == nil)\n"
        "assert(kernel.config.get('wifi_pass') == nil)\n"
        "assert(io == nil and os == nil and package == nil and debug == nil)\n"
        "assert(dofile == nil and loadfile == nil)\n"
        "print('hi', 7)\n";

    LuaService svc(&fk.api);
    REQUIRE(svc.init());
    const std::string out = fk.run(svc, "run flash:apps/t.lua");
    CAPTURE(out);
    CHECK(out.rfind("!OK apps/t.lua", 0) == 0);
    CHECK(fk.led);
    CHECK(fk.files["out.txt"] == "abc");
    REQUIRE(fk.logs.size() == 1);
    CHECK(fk.logs[0] == "lua|hi\t7");
    REQUIRE(fk.loaded.size() == 1);
    CHECK(fk.loaded[0] == "iot");
    CHECK(svc.pool().used() > 0);

    const std::string st = fk.run(svc, "status");
    CHECK(st.find("loaded=1") != std::string::npos);
    CHECK(st.find("runs=1") != std::string::npos);
    CHECK(st.find("last=\"ok\"") != std::string::npos);
}

TEST_CASE("syntax and runtime errors come back as single-line reasons")
{
    FakeKernel fk;
    fk.files["bad.lua"] = "x = = 1\n";
    fk.files["boom.lua"] = "error('boom')\n";

    LuaService svc(&fk.api);
    REQUIRE(svc.init());

    const std::string bad = fk.run(svc, "run bad.lua");
    CHECK(bad.empty() == false);
    CHECK(bad[0] != '!');
    CHECK(bad.find('\n') == std::string::npos);
    CHECK(bad.find("bad.lua") != std::string::npos);

    const std::string boom = fk.run(svc, "run boom.lua");
    CHECK(boom.find("boom") != std::string::npos);
    CHECK(boom.find('\n') == std::string::npos);

    const std::string st = fk.run(svc, "status");
    CHECK(st.find("last=\"") != std::string::npos);
}

TEST_CASE("missing scripts, empty run arguments and oversized files are refused")
{
    FakeKernel fk;
    fk.files["big.lua"] = std::string(LuaService::kMaxScriptBytes + 1, ' ');

    LuaService svc(&fk.api);
    REQUIRE(svc.init());

    CHECK(fk.run(svc, "run nope.lua").find("not found") != std::string::npos);
    CHECK(fk.run(svc, "run").find("usage") != std::string::npos);
    CHECK(fk.run(svc, "run big.lua").find("too large") != std::string::npos);
    CHECK(fk.run(svc, "frobnicate").find("usage") != std::string::npos);
}

TEST_CASE("an endless script is stopped by the deadline hook")
{
    FakeKernel fk;
    fk.files["loop.lua"] = "while true do end\n";
    fk.now_step = 5000;

    LuaService svc(&fk.api);
    REQUIRE(svc.init());

    const std::string out = fk.run(svc, "run loop.lua");
    CAPTURE(out);
    CHECK(out.find("exceeded") != std::string::npos);
    CHECK(out.find("2000") != std::string::npos);
}

TEST_CASE("Lua cannot stop the uart applet that hosts the console")
{
    FakeKernel fk;
    fk.files["stop.lua"] =
        "local ok, err = kernel.applets.stop('uart')\n"
        "assert(ok == nil)\n"
        "assert(string.find(err, 'hosts this console'))\n";

    LuaService svc(&fk.api);
    REQUIRE(svc.init());
    const std::string out = fk.run(svc, "run stop.lua");
    CAPTURE(out);
    CHECK(out.rfind("!OK", 0) == 0);
    CHECK(fk.unloaded.empty());
}

TEST_CASE("stop closes the interpreter and status reflects it")
{
    FakeKernel fk;
    fk.files["s.lua"] = "local x = 1\n";

    LuaService svc(&fk.api);
    REQUIRE(svc.init());
    CHECK(fk.run(svc, "run s.lua").rfind("!OK", 0) == 0);
    CHECK(svc.state_open());
    CHECK(fk.run(svc, "stop") == "!OK\n");
    CHECK_FALSE(svc.state_open());
    CHECK(fk.run(svc, "status").rfind("!OK loaded=0", 0) == 0);
}

TEST_CASE("the service refuses commands before init")
{
    FakeKernel fk;
    LuaService svc(&fk.api);
    char out[64] = {};
    CHECK_FALSE(svc.command("status", out, sizeof out));
    CHECK(std::string(out).find("not running") != std::string::npos);
}

} // TEST_SUITE

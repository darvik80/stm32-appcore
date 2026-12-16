/**
 * @file rpc_applet.cpp
 * @brief Applet "rpc" (ABI 4): the operator console over the IoT RPC.
 *
 * `iot` forwards `cmd {line}` here: the console line protocol of the built-in
 * uart applet, without the commands that stream data or reboot. Replies are
 * the console replies.
 *
 * Commands go through the same kernel::UartLoader that backs `uart`, so the
 * filtering and the reply text are the console's own.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "applet_util.h"
#include "console_net_hooks.h"
#include "kernel/kernel_api.h"
#include "kernel/uart_loader.h"
#include "rpc/rpc_api.h"

namespace {

constexpr char     kSelf[]        = "rpc";
constexpr size_t   kLineMax       = 300;     ///< Longest accepted line (the loader adds '!' and '\n').
constexpr size_t   kReplyCap      = 512;     ///< Reply text kept from the loader.

const KernelApi*        g_k             = nullptr;
const KernelConsoleApi* g_console       = nullptr;
const KernelAppletApi*  g_kernel_applet = nullptr;

// Copy of the kernel applet table with one change: the applets whose code is on the
// call stack of a `cmd` request may not be unloaded from inside it.
KernelAppletApi g_applet{};

// The loader is built in place: applets get no static constructors.
alignas(8) unsigned char g_loader_mem[sizeof(kernel::UartLoader)];
kernel::UartLoader*      g_loader = nullptr;

char     g_reply[kReplyCap];
size_t   g_reply_len     = 0;

bool protected_from_console(const char* name) noexcept
{
    return std::strcmp(name, "rpc") == 0 || std::strcmp(name, "iot") == 0 ||
           std::strcmp(name, "coap") == 0 || std::strcmp(name, "mqtt") == 0;
}

int guarded_unload(const char* name, char* err, uint32_t cap)
{
    if (name && protected_from_console(name)) {
        if (err && cap > 0) {
            applet_util::Text t(err, cap);
            t.add(name);
            if (std::strcmp(name, "coap") == 0 || std::strcmp(name, "mqtt") == 0) {
                t.add(" use transport.set, not console");
            } else {
                t.add(" is stopped with the applet RPC, not from the console");
            }
        }
        return 0;
    }
    return g_kernel_applet->unload(name, err, cap);
}

void tx_hook(const char* data, size_t len, void*)
{
    const size_t room = sizeof g_reply - 1 - g_reply_len;
    const size_t n = len < room ? len : room;
    std::memcpy(g_reply + g_reply_len, data, n);
    g_reply_len += n;
    g_reply[g_reply_len] = '\0';
}

bool boot_hook(const char* arg, char* out, size_t cap, void*)
{
    return g_console->boot_command(arg, out, static_cast<uint32_t>(cap)) != 0;
}

bool wifi_hook(const char* arg, char* out, size_t cap, void*)
{
    return console_net::wifi(g_k, arg, out, cap);
}

char to_upper(char c) noexcept
{
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

bool is_space(char c) noexcept
{
    return c == ' ' || c == '\t';
}

// The first word after an optional '!', upper-cased, copied into word (cap bytes).
// Returns the pointer to the rest of the line, or nullptr when the word does not fit.
const char* first_word(const char* line, char* word, size_t cap) noexcept
{
    const char* p = (*line == '!') ? line + 1 : line;
    size_t n = 0;
    while (p[n] && !is_space(p[n])) {
        if (n + 1 >= cap) return nullptr;
        word[n] = to_upper(p[n]);
        ++n;
    }
    word[n] = '\0';
    return p + n;
}

// The `cmd` filter: a command that finishes inside one call.
bool command_allowed(const char* line) noexcept
{
    char word[8];
    if (!first_word(line, word, sizeof word)) return false;
    return std::strcmp(word, "PING") == 0 || std::strcmp(word, "LS") == 0 ||
           std::strcmp(word, "APPS") == 0 || std::strcmp(word, "START") == 0 ||
           std::strcmp(word, "STOP") == 0 || std::strcmp(word, "BOOT") == 0 ||
           std::strcmp(word, "WIFI") == 0;
}

void copy_reply(char* out, uint32_t cap, const char* text) noexcept
{
    const size_t len = std::strlen(text);
    const size_t n = len < cap - 1 ? len : cap - 1;
    std::memcpy(out, text, n);
    out[n] = '\0';
}

// Feed one "[!]<line>" to the loader and copy its reply. The caller has checked the line.
int run_line(const char* line, char* out, uint32_t cap) noexcept
{
    const size_t len = std::strlen(line);
    if (len == 0 || len > kLineMax) return -1;

    char buf[kLineMax + 3];
    size_t n = 0;
    if (line[0] != '!') buf[n++] = '!';
    std::memcpy(buf + n, line, len);
    n += len;
    buf[n++] = '\n';

    g_reply_len = 0;
    g_reply[0]  = '\0';
    g_loader->feed(reinterpret_cast<const uint8_t*>(buf), n);
    copy_reply(out, cap, g_reply);
    return 0;
}

int rpc_exec(const char* line, char* out, uint32_t cap) noexcept
{
    if (!g_loader || !line || !out || cap == 0) return -1;
    out[0] = '\0';
    if (std::strlen(line) == 0 || std::strlen(line) > kLineMax) return -1;

    if (!command_allowed(line)) {
        copy_reply(out, cap, "!ERR command not allowed over RPC\n");
        return 0;
    }
    return run_line(line, out, cap);
}

const RpcApiV1 g_rpc_v1 = {
    3u,
    rpc_exec,
};

//--- AppletModule lifecycle ---

int rpc_init(const KernelApi* k)
{
    if (!k || !k->console || !k->fs || !k->applet || !k->sys) return -1;

    g_k             = k;
    g_console       = k->console;
    g_kernel_applet = k->applet;
    g_applet        = *k->applet;
    g_applet.unload = guarded_unload;

    g_loader = new (g_loader_mem) kernel::UartLoader();
    kernel::UartLoader::Hooks h{};
    h.tx     = tx_hook;          // no set_quiet and no reboot: both are refused above
    h.boot   = boot_hook;
    h.wifi   = k->netctl ? wifi_hook : nullptr;
    h.fs     = k->fs;
    h.applet = &g_applet;
    g_loader->set_hooks(h);
    return 0;
}

void rpc_deinit()
{
    g_loader        = nullptr;
    g_kernel_applet = nullptr;
    g_console       = nullptr;
    g_k             = nullptr;
}

void* rpc_get_function(const char* name)
{
    if (name && std::strcmp(name, RPC_API_V1_NAME) == 0) {
        return const_cast<RpcApiV1*>(&g_rpc_v1);
    }
    return nullptr;
}

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    kSelf,
    KERNEL_VERSION(1, 0, 0),
    nullptr,
    0u,
    rpc_init,
    rpc_deinit,
    rpc_get_function,
};

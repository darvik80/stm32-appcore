#ifndef CONSOLE_NET_HOOKS_H
#define CONSOLE_NET_HOOKS_H

/**
 * @file console_net_hooks.h
 * @brief Shared !WIFI handlers for uart and rpc consoles.
 */

#include <cstdio>
#include <cstdint>
#include <cstring>

#include "applet_util.h"
#include "kernel/kernel_api.h"

namespace console_net {

inline void add_int(applet_util::Text& t, int32_t v) noexcept
{
    if (v < 0) {
        t.add("-");
        t.add_uint(static_cast<uint32_t>(-(v + 1)) + 1u);
    } else {
        t.add_uint(static_cast<uint32_t>(v));
    }
}

inline bool wifi(const KernelApi* k, const char* arg, char* out, size_t cap) noexcept
{
    const KernelNetCtlApi* nc = k ? k->netctl : nullptr;
    if (!nc || !out || cap == 0) return false;

    const char* cmd = (arg && *arg) ? arg : "status";
    const bool want_connect    = std::strcmp(cmd, "connect") == 0;
    const bool want_disconnect = std::strcmp(cmd, "disconnect") == 0;
    if (!want_connect && !want_disconnect && std::strcmp(cmd, "status") != 0) {
        applet_util::Text t(out, cap);
        t.add("usage: !WIFI [status|connect|disconnect]\n");
        return false;
    }
    if (want_connect && nc->wifi_connect() == 0) {
        applet_util::Text t(out, cap);
        t.add("wifi connect failed\n");
        return false;
    }
    if (want_disconnect && nc->wifi_disconnect() == 0) {
        applet_util::Text t(out, cap);
        t.add("wifi disconnect failed\n");
        return false;
    }

    KernelNetCtlStatus s{};
    if (!nc->status || !nc->status(&s)) {
        applet_util::Text t(out, cap);
        t.add("status unavailable\n");
        return false;
    }

    applet_util::Text t(out, cap);
    t.add("!OK ready=").add_uint(s.ready)
     .add(" wifi=").add(s.associated ? "up" : "down")
     .add(" ssid=\"").add(reinterpret_cast<const char*>(s.ssid)).add("\"")
     .add(" rssi=");
    add_int(t, s.rssi);
    t.add(" ip=").add(reinterpret_cast<const char*>(s.ip))
     .add(" baud=").add_uint(s.baud)
     .add(" seq=").add_uint(s.tx_frames).add("/").add_uint(s.rx_frames)
     .add(" err=").add_uint(s.crc_errors)
     .add("\n");
    return t.ok();
}

} // namespace console_net

#endif

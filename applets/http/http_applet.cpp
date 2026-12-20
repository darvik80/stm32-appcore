/**
 * @file http_applet.cpp
 * @brief Applet "http" (ABI 4): event-driven HTTP/1.1 server over KernelNetApi.
 *
 * Depends ONLY on the microkernel's `net`, `loop`, `hw`, `config`, and `log` APIs —
 * no HTTP parsing lives in the network driver or firmware core.
 *
 * Exports `http.v1` (HttpApi) via `get_function("http.v1")` so dependent applets
 * (`site`, `store`, custom REST modules) register route handlers and stream bodies
 * without intermediate ring-buffer copies.
 */

#include <cstdint>
#include <cstring>

#include "applet_util.h"
#include "http/http_api.h"
#include "kernel/kernel_api.h"
#include "web/web_router.h"

namespace {

constexpr uint16_t kHttpPort     = 80u;
constexpr uint8_t  kMaxConns     = 4u;    ///< Leaves socket slots free for IoT/CoAP/MQTT.
constexpr uint8_t  kMaxHandlers  = 8u;
constexpr size_t   kLineCap      = 160u;
constexpr size_t   kPathCap      = 64u;
constexpr size_t   kTokenCap     = 64u;
constexpr size_t   kHdrValCap    = 48u;
constexpr size_t   kRangeCap     = 48u;
constexpr size_t   kStreamChunk  = 4096u;
constexpr size_t   kBodyScratch  = 320u;

enum class ConnState : uint8_t {
    Free,
    Headers,
    Body,
    Stream,
};

struct HandlerSlot {
    bool          active = false;
    HttpHandlerId id     = 0;
    char          method[8]{};
    char          prefix[32]{};
    size_t        prefix_len = 0;
    HttpHandler   cb{};
};

struct ConnSlot {
    ConnState    state          = ConnState::Free;
    KernelSocket sock           = KERNEL_INVALID_SOCKET;
    bool         got_req_line   = false;
    char         line[kLineCap]{};
    size_t       line_len       = 0;
    bool         line_overflow  = false;

    char         method[8]{};
    char         path[kPathCap]{};
    char         upload_token[kTokenCap]{};
    char         forwarded_host[kHdrValCap]{};
    char         real_ip[kHdrValCap]{};
    char         range[kRangeCap]{};
    bool         keep_alive     = false;
    uint32_t     content_length = 0;
    uint32_t     body_received  = 0;
    int8_t       handler_idx    = -1;

    HttpStreamSource stream_src{};
    uint32_t         stream_off = 0;
    uint32_t         stream_len = 0;
};

const KernelApi*  g_k          = nullptr;
KernelSocket      g_listener   = KERNEL_INVALID_SOCKET;
KernelEventSubId  g_net_up_sub = 0;
KernelTimerId     g_stream_timer = 0;
HandlerSlot       g_handlers[kMaxHandlers]{};
HttpHandlerId     g_next_hid   = 1;
ConnSlot          g_conns[kMaxConns]{};
uint8_t           g_stream_buf[kStreamChunk];
char              g_body_scratch[kBodyScratch];

void log_info(const char* msg) noexcept
{
    if (g_k && g_k->log && g_k->log->write) {
        g_k->log->write(KERNEL_LOG_INFO, "http", msg);
    }
}

char ascii_lower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool starts_with_ci(const char* s, const char* prefix) noexcept
{
    while (*prefix) {
        if (*s == '\0' || ascii_lower(*s) != ascii_lower(*prefix)) return false;
        ++s;
        ++prefix;
    }
    return true;
}

void copy_trimmed(const char* src, char* dst, size_t cap) noexcept
{
    if (cap == 0) return;
    while (*src == ' ' || *src == '\t') ++src;
    size_t n = std::strlen(src);
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == '\t')) --n;
    if (n >= cap) n = cap - 1;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

bool parse_u32(const char* s, uint32_t& out) noexcept
{
    while (*s == ' ' || *s == '\t') ++s;
    if (*s < '0' || *s > '9') return false;
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') {
        const uint32_t d = static_cast<uint32_t>(*s - '0');
        if (v > (0xFFFFFFFFu - d) / 10u) return false;
        v = v * 10u + d;
        ++s;
    }
    out = v;
    return true;
}

ConnSlot* find_conn(KernelSocket sock) noexcept
{
    for (uint8_t i = 0; i < kMaxConns; ++i) {
        if (g_conns[i].state != ConnState::Free && g_conns[i].sock == sock)
            return &g_conns[i];
    }
    return nullptr;
}

ConnSlot* alloc_conn(KernelSocket sock) noexcept
{
    for (uint8_t i = 0; i < kMaxConns; ++i) {
        if (g_conns[i].state == ConnState::Free) {
            ConnSlot& c = g_conns[i];
            c = ConnSlot{};
            c.state       = ConnState::Headers;
            c.sock        = sock;
            c.handler_idx = -1;
            return &c;
        }
    }
    return nullptr;
}

void release_conn(ConnSlot& c, bool close_sock) noexcept
{
    const KernelSocket s = c.sock;
    void (*done)(void*) = nullptr;
    void* done_ctx = nullptr;
    if (c.state == ConnState::Stream) {
        done     = c.stream_src.done;
        done_ctx = c.stream_src.ctx;
    }
    c.state       = ConnState::Free;
    c.sock        = KERNEL_INVALID_SOCKET;
    c.handler_idx = -1;
    c.stream_src  = {};
    c.stream_off  = 0;
    c.stream_len  = 0;
    if (done) done(done_ctx);
    if (close_sock && s != KERNEL_INVALID_SOCKET && g_k && g_k->net && g_k->net->close) {
        g_k->net->close(s);
    }
}

void finish_conn(ConnSlot& c, bool ok) noexcept
{
    if (!ok || !c.keep_alive) {
        release_conn(c, true);
        return;
    }
    void (*done)(void*) = nullptr;
    void* done_ctx = nullptr;
    if (c.state == ConnState::Stream) {
        done     = c.stream_src.done;
        done_ctx = c.stream_src.ctx;
    }
    const KernelSocket s = c.sock;
    c = ConnSlot{};
    c.sock        = s;
    c.state       = ConnState::Headers;
    c.handler_idx = -1;
    if (done) done(done_ctx);
}

bool send_all(KernelSocket sock, const uint8_t* data, uint32_t len) noexcept
{
    if (!g_k || !g_k->net || !g_k->net->send) return false;
    uint32_t off = 0;
    while (off < len) {
        const uint32_t chunk = (len - off > kStreamChunk) ? static_cast<uint32_t>(kStreamChunk) : (len - off);
        const int32_t sent = g_k->net->send(sock, data + off, chunk);
        if (sent <= 0) return false;
        off += static_cast<uint32_t>(sent);
    }
    return true;
}

size_t format_head(char* buf, size_t cap, const char* status, const char* ctype,
                   const char* content_encoding, const char* extra, uint32_t body_len,
                   bool keep_alive) noexcept
{
    applet_util::Text t(buf, cap);
    t.add("HTTP/1.1 ").add(status).add("\r\nContent-Type: ").add(ctype);
    if (content_encoding && content_encoding[0] != '\0') {
        t.add("\r\nContent-Encoding: ").add(content_encoding);
    }
    if (extra && extra[0] != '\0') {
        t.add("\r\n").add(extra);
        // extra already ends with CRLF. A second CRLF here would end the headers
        // before Content-Length.
        const size_t n = std::strlen(extra);
        if (n >= 2 && extra[n - 2] == '\r' && extra[n - 1] == '\n') {
            t.add("Content-Length: ").add_uint(body_len)
             .add(keep_alive ? "\r\nConnection: keep-alive\r\n\r\n" : "\r\nConnection: close\r\n\r\n");
            return t.ok() ? t.size() : 0u;
        }
    }
    t.add("\r\nContent-Length: ").add_uint(body_len)
     .add(keep_alive ? "\r\nConnection: keep-alive\r\n\r\n" : "\r\nConnection: close\r\n\r\n");
    return t.ok() ? t.size() : 0u;
}

int api_respond_hdr(HttpConnId conn, const char* status, const char* ctype,
                    const char* content_encoding, const char* extra,
                    const char* body, uint32_t len)
{
    char hdr[256];
    ConnSlot* slot = find_conn(conn);
    const bool keep = slot && slot->keep_alive;
    const size_t hlen = format_head(hdr, sizeof hdr, status, ctype, content_encoding, extra, len, keep);
    if (hlen == 0) {
        if (slot) release_conn(*slot, true);
        return 0;
    }

    bool ok = send_all(conn, reinterpret_cast<const uint8_t*>(hdr), static_cast<uint32_t>(hlen));
    if (ok && len > 0 && body) {
        ok = send_all(conn, reinterpret_cast<const uint8_t*>(body), len);
    }

    if (ConnSlot* c = find_conn(conn)) {
        finish_conn(*c, ok);
    } else if (g_k && g_k->net && g_k->net->close) {
        g_k->net->close(conn);
    }
    return ok ? 1 : 0;
}

int api_respond(HttpConnId conn, const char* status, const char* ctype,
                const char* content_encoding, const char* body, uint32_t len)
{
    return api_respond_hdr(conn, status, ctype, content_encoding, nullptr, body, len);
}

bool any_stream() noexcept
{
    for (uint8_t i = 0; i < kMaxConns; ++i) {
        if (g_conns[i].state == ConnState::Stream) return true;
    }
    return false;
}

void on_stream_timer(void*) noexcept;

void arm_stream_timer() noexcept
{
    if (g_stream_timer > 0 || !g_k || !g_k->loop || !g_k->loop->timer_add) return;
    g_stream_timer = g_k->loop->timer_add(1, 1, on_stream_timer, nullptr);
}

void disarm_stream_timer() noexcept
{
    if (g_stream_timer <= 0 || !g_k || !g_k->loop || !g_k->loop->timer_cancel) return;
    g_k->loop->timer_cancel(g_stream_timer);
    g_stream_timer = 0;
}

// One chunk, then back to the event loop. A second browser request (the MP4
// index sits at the end of the file) must be answered while the first range
// is still going out.
bool stream_step(ConnSlot& c) noexcept
{
    if (c.state != ConnState::Stream) return false;
    if (c.stream_off >= c.stream_len) {
        finish_conn(c, true);
        return false;
    }

    const uint32_t want = (c.stream_len - c.stream_off > kStreamChunk)
                              ? static_cast<uint32_t>(kStreamChunk)
                              : (c.stream_len - c.stream_off);
    const int n = c.stream_src.read(c.stream_src.ctx, c.stream_off, g_stream_buf, want);
    if (n <= 0) {
        if (g_k && g_k->log && g_k->log->write) {
            char msg[64];
            applet_util::Text t(msg, sizeof msg);
            t.add("stream read failed at ").add_uint(c.stream_off).add(" of ").add_uint(c.stream_len);
            g_k->log->write(KERNEL_LOG_WARN, "http", msg);
        }
        release_conn(c, true);
        return false;
    }
    if (!send_all(c.sock, g_stream_buf, static_cast<uint32_t>(n))) {
        release_conn(c, true);
        return false;
    }
    c.stream_off += static_cast<uint32_t>(n);
    if (c.stream_off >= c.stream_len) {
        finish_conn(c, true);
        return false;
    }
    return true;
}

void on_stream_timer(void*) noexcept
{
    for (uint8_t i = 0; i < kMaxConns; ++i) {
        if (g_conns[i].state == ConnState::Stream) stream_step(g_conns[i]);
    }
    if (!any_stream()) disarm_stream_timer();
}

int api_respond_stream_hdr(HttpConnId conn, const char* status, const char* ctype,
                           const char* content_encoding, const char* extra, uint32_t len,
                           const HttpStreamSource* src)
{
    ConnSlot* slot = find_conn(conn);
    char hdr[256];
    const bool keep = slot && slot->keep_alive;
    const size_t hlen = format_head(hdr, sizeof hdr, status, ctype, content_encoding, extra, len, keep);
    if (!slot || hlen == 0 || (len > 0 && (!src || !src->read))) {
        if (src && src->done) src->done(src->ctx);
        if (slot) release_conn(*slot, true);
        return 0;
    }

    const bool ok = send_all(conn, reinterpret_cast<const uint8_t*>(hdr), static_cast<uint32_t>(hlen));
    slot = find_conn(conn);
    if (!ok || !slot) {
        if (src && src->done) src->done(src->ctx);
        if (slot) release_conn(*slot, true);
        return 0;
    }
    if (len == 0) {
        if (src && src->done) src->done(src->ctx);
        finish_conn(*slot, true);
        return 1;
    }

    slot->stream_src = *src;
    slot->stream_off = 0;
    slot->stream_len = len;
    slot->state      = ConnState::Stream;
    stream_step(*slot);
    if (any_stream()) arm_stream_timer();
    return 1;
}

int api_respond_stream(HttpConnId conn, const char* status, const char* ctype,
                       const char* content_encoding, uint32_t len,
                       const HttpStreamSource* src)
{
    return api_respond_stream_hdr(conn, status, ctype, content_encoding, nullptr, len, src);
}

HttpHandlerId api_register_handler(const char* method, const char* prefix,
                                   const HttpHandler* handler)
{
    if (!method || !prefix || !handler || !handler->on_headers) return 0;
    const size_t mlen = std::strlen(method);
    const size_t plen = std::strlen(prefix);
    if (mlen == 0 || mlen >= sizeof(HandlerSlot::method) || plen >= sizeof(HandlerSlot::prefix))
        return 0;

    for (uint8_t i = 0; i < kMaxHandlers; ++i) {
        if (!g_handlers[i].active) {
            HandlerSlot& h = g_handlers[i];
            h.active     = true;
            h.id         = g_next_hid++;
            if (g_next_hid <= 0) g_next_hid = 1;
            std::memcpy(h.method, method, mlen + 1);
            std::memcpy(h.prefix, prefix, plen + 1);
            h.prefix_len = plen;
            h.cb         = *handler;
            return h.id;
        }
    }
    return 0;
}

void api_unregister_handler(HttpHandlerId id)
{
    if (id <= 0) return;
    for (uint8_t i = 0; i < kMaxHandlers; ++i) {
        if (g_handlers[i].active && g_handlers[i].id == id) {
            // Abort any in-flight body transfers belonging to this handler.
            for (uint8_t c = 0; c < kMaxConns; ++c) {
                if (g_conns[c].state == ConnState::Body && g_conns[c].handler_idx == static_cast<int8_t>(i)) {
                    release_conn(g_conns[c], true);
                } else if (g_conns[c].state == ConnState::Stream) {
                    release_conn(g_conns[c], true);
                }
            }
            g_handlers[i].active = false;
            g_handlers[i].id     = 0;
            return;
        }
    }
}

const HttpApi g_http_api = {
    api_register_handler,
    api_unregister_handler,
    api_respond,
    api_respond_stream,
    api_respond_hdr,
    api_respond_stream_hdr,
};

bool parse_request_line(ConnSlot& c, const char* line) noexcept
{
    // "<METHOD> <TARGET> HTTP/1.x"
    const char* sp1 = line;
    while (*sp1 && *sp1 != ' ') ++sp1;
    const size_t mlen = static_cast<size_t>(sp1 - line);
    if (*sp1 != ' ' || mlen == 0 || mlen >= sizeof c.method) return false;
    std::memcpy(c.method, line, mlen);
    c.method[mlen] = '\0';

    const char* p = sp1 + 1;
    while (*p == ' ') ++p;
    const char* p_end = p;
    while (*p_end && *p_end != ' ' && *p_end != '?') ++p_end;
    const size_t plen = static_cast<size_t>(p_end - p);
    if (plen == 0 || p[0] != '/' || plen >= sizeof c.path) return false;
    std::memcpy(c.path, p, plen);
    c.path[plen] = '\0';
    c.keep_alive = std::strstr(line, "HTTP/1.1") != nullptr;
    return true;
}

void parse_header_line(ConnSlot& c, const char* line) noexcept
{
    if (starts_with_ci(line, "content-length:")) {
        uint32_t v = 0;
        if (parse_u32(line + 15, v)) c.content_length = v;
    } else if (starts_with_ci(line, "x-upload-token:")) {
        copy_trimmed(line + 15, c.upload_token, sizeof c.upload_token);
    } else if (starts_with_ci(line, "x-forwarded-host:")) {
        copy_trimmed(line + 17, c.forwarded_host, sizeof c.forwarded_host);
    } else if (starts_with_ci(line, "x-real-ip:")) {
        copy_trimmed(line + 10, c.real_ip, sizeof c.real_ip);
    } else if (starts_with_ci(line, "range:")) {
        copy_trimmed(line + 6, c.range, sizeof c.range);
    } else if (starts_with_ci(line, "connection:")) {
        for (const char* p = line; *p; ++p) {
            if (starts_with_ci(p, "close")) {
                c.keep_alive = false;
                break;
            }
            if (starts_with_ci(p, "keep-alive")) c.keep_alive = true;
        }
    }
}

bool method_matches(const HandlerSlot& h, const char* method) noexcept
{
    return (h.method[0] == '*' && h.method[1] == '\0') || std::strcmp(h.method, method) == 0;
}

bool prefix_matches(const HandlerSlot& h, const char* path) noexcept
{
    return h.prefix_len == 0 || std::strncmp(path, h.prefix, h.prefix_len) == 0;
}

void log_outcome(const ConnSlot& c, const char* outcome) noexcept
{
    char msg[192];
    applet_util::Text t(msg, sizeof msg);
    t.add(c.method).add(" ").add(c.path).add(" -> ").add(outcome)
     .add(" (fwd-host=").add(c.forwarded_host[0] ? c.forwarded_host : "-")
     .add(", real-ip=").add(c.real_ip[0] ? c.real_ip : "-").add(")");
    log_info(msg);
}

void dispatch_headers(ConnSlot& c) noexcept
{
    const bool is_get = (std::strcmp(c.method, "GET") == 0);

    // 1. Dynamic built-in GET routes (API, LED, IP) always belong to WebRouter.
    if (is_get && WebRouter::is_dynamic(c.path)) {
        WebRouter::Status st{};
        st.led = (g_k && g_k->hw && g_k->hw->led_get) ? (g_k->hw->led_get(0) != 0) : false;
        if (g_k && g_k->net && g_k->net->ip) st.ip = g_k->net->ip();
        if (g_k && g_k->net && g_k->net->link_speed) st.uart_baud = g_k->net->link_speed();

        KernelNetCtlStatus ns{};
        if (g_k && g_k->netctl && g_k->netctl->status && g_k->netctl->status(&ns)) {
            st.associated = ns.associated != 0;
            st.link_ready = ns.ready != 0;
            st.rssi       = ns.rssi;
            st.channel    = ns.channel;
            st.crc_errors = ns.crc_errors;
            st.ssid       = reinterpret_cast<const char*>(ns.ssid);
        } else if (g_k && g_k->config && g_k->config->wifi_ssid) {
            st.ssid = g_k->config->wifi_ssid();
        }

        KernelPeerMem pm{};
        if (g_k && g_k->netctl && g_k->netctl->peer_mem && g_k->netctl->peer_mem(&pm)) {
            st.c3_heap_free     = pm.heap_free;
            st.c3_heap_min_free = pm.heap_min_free;
            st.c3_heap_valid    = pm.valid != 0;
        }

        if (g_k && g_k->sys && g_k->sys->metrics) {
            KernelMetrics m{};
            g_k->sys->metrics(&m);
            st.uptime_s     = m.uptime_s;
            st.heap_free    = m.free_ram_bytes;
            st.cpu_permille = m.cpu_permille > 1000u ? 1000u : static_cast<uint16_t>(m.cpu_permille);
        }
        if (g_k && g_k->applet && g_k->applet->info) {
            const uint32_t n = g_k->applet->count ? g_k->applet->count() : 0u;
            st.apps_total = static_cast<uint16_t>(n);
            for (uint32_t i = 0; i < n && i < 32u; ++i) {
                KernelAppletStatus a{};
                if (g_k->applet->info(i, &a) && a.state == KERNEL_APP_RUNNING)
                    ++st.apps_running;
            }
        }

        const WebRouter::Response r = WebRouter::dispatch(c.path, st,
                                                          g_body_scratch, sizeof g_body_scratch);
        if (r.action != WebRouter::Action::None && g_k && g_k->hw && g_k->hw->led_set) {
            g_k->hw->led_set(0, WebRouter::apply(r.action, st.led) ? 1 : 0);
        }
        const int sent = api_respond(c.sock, r.status, r.ctype, r.content_encoding, r.body, r.len);
        log_outcome(c, sent ? "served" : "send failed");
        return;
    }

    // 2. Offer to registered applet handlers in longest-prefix order.
    HttpRequest req{};
    req.conn           = c.sock;
    req.method         = c.method;
    req.path           = c.path;
    req.content_length = c.content_length;
    req.upload_token   = c.upload_token;
    req.forwarded_host = c.forwarded_host;
    req.real_ip        = c.real_ip;
    req.range          = c.range;

    bool tried[kMaxHandlers]{};
    for (uint8_t step = 0; step < kMaxHandlers; ++step) {
        int8_t best = -1;
        size_t best_len = 0;
        for (uint8_t i = 0; i < kMaxHandlers; ++i) {
            if (tried[i] || !g_handlers[i].active) continue;
            if (!method_matches(g_handlers[i], c.method) || !prefix_matches(g_handlers[i], c.path))
                continue;
            if (best < 0 || g_handlers[i].prefix_len >= best_len) {
                best     = static_cast<int8_t>(i);
                best_len = g_handlers[i].prefix_len;
            }
        }
        if (best < 0) break;
        tried[best] = true;

        const HttpHeaderAction act = g_handlers[best].cb.on_headers(&req, g_handlers[best].cb.ctx);
        if (act == HTTP_HANDLED) {
            if (is_get) log_outcome(c, "served by applet");
            // A streamed body stays open until the last chunk. Close only when
            // the handler finished the response itself.
            if (c.state != ConnState::Free && c.state != ConnState::Stream &&
                !(c.state == ConnState::Headers && !c.got_req_line)) {
                release_conn(c, true);
            }
            return;
        }
        if (act == HTTP_READ_BODY) {
            c.handler_idx   = best;
            c.body_received = 0;
            c.state         = ConnState::Body;
            if (c.content_length == 0) {
                const auto on_done = g_handlers[best].cb.on_complete;
                void* const hctx   = g_handlers[best].cb.ctx;
                if (on_done) on_done(c.sock, hctx);
                if (c.state != ConnState::Free) release_conn(c, true);
            }
            return;
        }
    }

    // 3. Unhandled request -> minimal plain-text 404 (HTML 404 belongs to `site`).
    char text[96];
    applet_util::Text t(text, sizeof text);
    t.add("404 Not Found: ").add(c.method).add(" ").add(c.path).add("\n");
    const int sent = api_respond(c.sock, "404 Not Found", "text/plain; charset=utf-8",
                                 nullptr, text, static_cast<uint32_t>(t.size()));
    log_outcome(c, sent ? "404" : "send failed");
}

void feed_body(ConnSlot& c, const uint8_t* data, uint32_t len) noexcept
{
    if (c.state != ConnState::Body || c.handler_idx < 0 || c.handler_idx >= kMaxHandlers) return;
    HandlerSlot& h = g_handlers[c.handler_idx];
    if (!h.active) {
        release_conn(c, true);
        return;
    }

    const uint32_t rem  = c.content_length - c.body_received;
    const uint32_t take = (len < rem) ? len : rem;
    if (take > 0 && h.cb.on_body) {
        if (!h.cb.on_body(c.sock, data, take, h.cb.ctx)) {
            if (c.state != ConnState::Free) release_conn(c, true);
            return;
        }
    }
    c.body_received += take;
    if (c.body_received >= c.content_length && c.state == ConnState::Body) {
        if (h.cb.on_complete) h.cb.on_complete(c.sock, h.cb.ctx);
        if (c.state == ConnState::Body) release_conn(c, true);
    }
}

void on_client_recv(KernelSocket sock, const uint8_t* data, uint32_t len, void*)
{
    ConnSlot* c = find_conn(sock);
    if (!c || !data || len == 0) return;
    if (c->state == ConnState::Stream) return;

    uint32_t i = 0;
    while (i < len && c->state == ConnState::Headers) {
        const char ch = static_cast<char>(data[i++]);
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (c->line_overflow) {
                c->line_overflow = false;
                c->line_len      = 0;
                if (!c->got_req_line) {
                    api_respond(sock, "414 URI Too Long", "text/plain", nullptr, "uri too long\n", 13);
                    return;
                }
                continue;   // Skip overlong non-essential header (e.g. User-Agent / Cookie).
            }
            c->line[c->line_len] = '\0';
            if (!c->got_req_line) {
                if (c->line_len == 0) continue;   // Ignore leading blank lines per RFC 7230.
                if (!parse_request_line(*c, c->line)) {
                    api_respond(sock, "400 Bad Request", "text/plain", nullptr, "bad request\n", 12);
                    return;
                }
                c->got_req_line = true;
            } else if (c->line_len == 0) {
                dispatch_headers(*c);
                break;
            } else {
                parse_header_line(*c, c->line);
            }
            c->line_len = 0;
            continue;
        }

        if (!c->line_overflow) {
            if (c->line_len + 1 < kLineCap) {
                c->line[c->line_len++] = ch;
            } else {
                c->line_overflow = true;
            }
        }
    }

    if (i < len && c->state == ConnState::Body) {
        feed_body(*c, data + i, len - i);
    }
}

void on_client_close(KernelSocket sock, int, void*)
{
    ConnSlot* c = find_conn(sock);
    if (!c) return;
    if (c->state == ConnState::Body && c->handler_idx >= 0 && c->handler_idx < kMaxHandlers) {
        HandlerSlot& h = g_handlers[c->handler_idx];
        if (h.active && h.cb.on_abort) {
            h.cb.on_abort(sock, h.cb.ctx);
        }
    }
    release_conn(*c, false);
}

void on_server_accept(KernelSocket, KernelSocket client, void*)
{
    ConnSlot* c = alloc_conn(client);
    if (!c) {
        if (g_k && g_k->net && g_k->net->close) g_k->net->close(client);
        return;
    }
    KernelNetCallbacks cb{};
    cb.on_recv  = on_client_recv;
    cb.on_close = on_client_close;
    g_k->net->set_callbacks(client, &cb, nullptr);
}

void try_listen() noexcept
{
    if (g_listener != KERNEL_INVALID_SOCKET || !g_k || !g_k->net) return;
    if (!g_k->net->is_up || !g_k->net->is_up()) return;

    KernelNetCallbacks cb{};
    cb.on_accept = on_server_accept;
    g_listener = g_k->net->listen(kHttpPort, &cb, nullptr);
    if (g_listener != KERNEL_INVALID_SOCKET) {
        char msg[96];
        applet_util::Text t(msg, sizeof msg);
        t.add("listening on http://").add(g_k->net->ip ? g_k->net->ip() : "").add(":80/");
        log_info(msg);
    }
}

void on_net_up(KernelEvent, const void*, void*)
{
    try_listen();
}

int mod_init(const KernelApi* k)
{
    if (!k || !k->net || !k->loop) return -1;
    g_k          = k;
    g_listener   = KERNEL_INVALID_SOCKET;
    g_net_up_sub = 0;
    for (uint8_t i = 0; i < kMaxHandlers; ++i) g_handlers[i] = HandlerSlot{};
    for (uint8_t i = 0; i < kMaxConns; ++i)    g_conns[i]    = ConnSlot{};

    g_net_up_sub = k->loop->on_event(KERNEL_EVT_NET_UP, on_net_up, nullptr);
    try_listen();
    return 0;
}

void mod_deinit()
{
    for (uint8_t i = 0; i < kMaxConns; ++i) {
        if (g_conns[i].state != ConnState::Free) {
            release_conn(g_conns[i], true);
        }
    }
    if (g_listener != KERNEL_INVALID_SOCKET && g_k && g_k->net && g_k->net->close) {
        g_k->net->close(g_listener);
        g_listener = KERNEL_INVALID_SOCKET;
    }
    disarm_stream_timer();
    if (g_net_up_sub > 0 && g_k && g_k->loop && g_k->loop->off_event) {
        g_k->loop->off_event(g_net_up_sub);
        g_net_up_sub = 0;
    }
    for (uint8_t i = 0; i < kMaxHandlers; ++i) g_handlers[i] = HandlerSlot{};
    g_k = nullptr;
}

void* mod_get_function(const char* name)
{
    if (name && std::strcmp(name, HTTP_API_NAME) == 0) {
        return const_cast<HttpApi*>(&g_http_api);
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
    "http",
    KERNEL_VERSION(1, 0, 0),
    nullptr,
    0,
    mod_init,
    mod_deinit,
    mod_get_function,
};

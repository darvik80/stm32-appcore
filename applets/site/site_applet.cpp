/**
 * @file site_applet.cpp
 * @brief Applet "site" (ABI 4): serves the web site.
 *
 * HTML and pictures come from /flash/site/. A .mp4 comes from the microSD
 * volume, /fs/site/<name>, so the small on-board flash keeps only the page.
 * The original fireplace file stores moov after mdat, so the browser asks
 * for that tail with Range. One LittleFS reader is open per volume; a later
 * request switches the reader and the paused stream reopens on its next chunk.
 *
 * Depends on the `http` applet (via `http.v1`) and the kernel's `fs` API.
 *   GET /          -> site/index.html (or .gz)
 *   GET /<name>    -> site/<name> (or .gz)
 * Missing files return HTTP_DECLINE so `http` answers its 404 page.
 */

#include <cstdint>
#include <cstring>

#include "applet_util.h"
#include "http/http_api.h"
#include "kernel/kernel_api.h"
#include "web/file_name.h"
#include "web/static_files.h"
#include "web/assets/not_found_page.h"

namespace {

constexpr char   kSiteDir[]   = "site/";
constexpr char   kGzSuffix[]  = ".gz";
constexpr char   kHomePage[]  = "index.html";
constexpr char   k404Raw[]    = "site/404.html";
constexpr char   k404Gz[]     = "site/404.html.gz";
constexpr size_t kPathCap     = 64;
constexpr uint8_t kStreamSlots = 4;

const KernelApi* g_k       = nullptr;
const HttpApi*   g_http    = nullptr;
HttpHandlerId    g_handler = 0;

struct SiteRead {
    bool         used = false;
    KernelVolume vol  = KERNEL_VOL_FLASH;
    uint32_t     base = 0;
    char         path[kPathCap]{};
};

SiteRead g_reads[kStreamSlots]{};

struct OpenReader {
    bool         open = false;
    KernelVolume vol  = KERNEL_VOL_FLASH;
    char         path[kPathCap]{};
};

OpenReader g_open{};

bool is_mp4(const char* name) noexcept
{
    const size_t n = std::strlen(name);
    return n > 4 && std::strcmp(name + n - 4, ".mp4") == 0;
}

bool any_reader_user(KernelVolume vol) noexcept
{
    for (uint8_t i = 0; i < kStreamSlots; ++i) {
        if (g_reads[i].used && g_reads[i].vol == vol) return true;
    }
    return false;
}

void close_reader() noexcept
{
    if (!g_open.open || !g_k || !g_k->fs || !g_k->fs->close_read) return;
    g_k->fs->close_read(g_open.vol);
    g_open.open = false;
    g_open.path[0] = '\0';
}

bool ensure_reader(KernelVolume vol, const char* path) noexcept
{
    if (!g_k || !g_k->fs || !g_k->fs->open_read || !path) return false;
    if (g_open.open && g_open.vol == vol && std::strcmp(g_open.path, path) == 0) return true;
    close_reader();
    uint32_t size = 0;
    if (!g_k->fs->open_read(vol, path, &size)) return false;
    g_open.open = true;
    g_open.vol  = vol;
    std::memcpy(g_open.path, path, std::strlen(path) + 1);
    return true;
}

SiteRead* alloc_read(KernelVolume vol, const char* path, uint32_t base) noexcept
{
    for (uint8_t i = 0; i < kStreamSlots; ++i) {
        if (g_reads[i].used) continue;
        SiteRead& r = g_reads[i];
        r.used = true;
        r.vol  = vol;
        r.base = base;
        std::memcpy(r.path, path, std::strlen(path) + 1);
        return &r;
    }
    return nullptr;
}

int read_site_file(void* ctx, uint32_t off, uint8_t* dst, uint32_t cap)
{
    auto* r = static_cast<SiteRead*>(ctx);
    if (!r || !r->used || !g_k || !g_k->fs || !g_k->fs->read_at) return -1;
    if (!ensure_reader(r->vol, r->path)) return -1;
    return g_k->fs->read_at(r->vol, r->base + off, dst, cap);
}

void done_site_file(void* ctx)
{
    auto* r = static_cast<SiteRead*>(ctx);
    if (!r || !r->used) return;
    const KernelVolume vol = r->vol;
    r->used = false;
    r->path[0] = '\0';
    if (!any_reader_user(vol) && g_open.open && g_open.vol == vol) close_reader();
}

bool parse_u32(const char*& s, uint32_t& out) noexcept
{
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

// 1 = usable single range, 0 = absent or ignored, -1 = unsatisfiable.
int resolve_range(const char* range, uint32_t size, uint32_t& start, uint32_t& end) noexcept
{
    start = 0;
    end   = size == 0 ? 0 : size - 1;
    if (!range || range[0] == '\0') return 0;
    const char* s = range;
    while (*s == ' ' || *s == '\t') ++s;
    if (std::strncmp(s, "bytes=", 6) != 0) return 0;
    s += 6;
    if (std::strchr(s, ',') != nullptr) return 0;
    if (size == 0) return -1;

    if (*s == '-') {
        ++s;
        uint32_t suffix = 0;
        if (!parse_u32(s, suffix) || *s != '\0' || suffix == 0) return 0;
        start = suffix >= size ? 0 : size - suffix;
        end   = size - 1;
        return 1;
    }

    uint32_t first = 0;
    if (!parse_u32(s, first) || *s != '-') return 0;
    ++s;
    if (first >= size) return -1;
    if (*s == '\0') {
        start = first;
        end   = size - 1;
        return 1;
    }
    uint32_t last = 0;
    if (!parse_u32(s, last) || *s != '\0' || last < first) return 0;
    if (last >= size) last = size - 1;
    start = first;
    end   = last;
    return 1;
}

bool file_size(KernelVolume vol, const char* path, uint32_t& size) noexcept
{
    size = 0;
    if (!g_k || !g_k->fs || !g_k->fs->stat) return false;
    KernelFileStat st{};
    if (!g_k->fs->stat(vol, path, &st) || st.is_dir) return false;
    size = st.size;
    return true;
}

int send_file(HttpConnId conn, const char* status, const char* ctype, const char* encoding,
              KernelVolume vol, const char* path, uint32_t size, const char* range) noexcept
{
    uint32_t start = 0;
    uint32_t end   = size == 0 ? 0 : size - 1;
    const int kind = resolve_range(range, size, start, end);

    char extra[96];
    applet_util::Text xt(extra, sizeof extra);
    xt.add("Accept-Ranges: bytes\r\n");
    const char* use_status = status;
    uint32_t base = 0;
    uint32_t len  = size;
    if (kind < 0) {
        xt.add("Content-Range: bytes */").add_uint(size).add("\r\n");
        if (!xt.ok() || !g_http->respond_hdr) return 0;
        return g_http->respond_hdr(conn, "416 Range Not Satisfiable", "text/plain", nullptr,
                                   extra, "range\n", 6);
    }
    if (kind > 0) {
        use_status = "206 Partial Content";
        base = start;
        len  = end - start + 1;
        xt.add("Content-Range: bytes ").add_uint(start).add("-").add_uint(end)
          .add("/").add_uint(size).add("\r\n");
    }
    if (!xt.ok()) return 0;

    SiteRead* slot = alloc_read(vol, path, base);
    if (!slot || !g_http->respond_stream_hdr) {
        if (slot) done_site_file(slot);
        return 0;
    }
    HttpStreamSource src{slot, read_site_file, done_site_file};
    return g_http->respond_stream_hdr(conn, use_status, ctype, encoding, extra, len, &src);
}

HttpHeaderAction on_get(const HttpRequest* req, void*)
{
    if (!req || !req->path || req->path[0] != '/') return HTTP_DECLINE;

    const char* rel = (req->path[1] == '\0') ? kHomePage : req->path + 1;
    if (!valid_file_name(rel)) return HTTP_DECLINE;

    const size_t rel_len = std::strlen(rel);
    const size_t dir_len = sizeof(kSiteDir) - 1;
    if (dir_len + rel_len + sizeof(kGzSuffix) >= kPathCap) return HTTP_DECLINE;

    char raw[kPathCap];
    std::memcpy(raw, kSiteDir, dir_len);
    std::memcpy(raw + dir_len, rel, rel_len + 1);

    char gz[kPathCap];
    std::memcpy(gz, raw, dir_len + rel_len);
    std::memcpy(gz + dir_len + rel_len, kGzSuffix, sizeof kGzSuffix);

    uint32_t    size     = 0;
    const char* encoding = nullptr;
    KernelVolume vol     = KERNEL_VOL_FLASH;
    const char*  path    = raw;
    if (is_mp4(rel)) {
        // Video lives on the card. The on-board flash copy is ignored.
        vol = KERNEL_VOL_CARD;
        if (!file_size(KERNEL_VOL_CARD, raw, size)) return HTTP_DECLINE;
    } else if (file_size(KERNEL_VOL_FLASH, raw, size)) {
        encoding = static_files::has_gz_suffix(rel) ? "gzip" : nullptr;
    } else if (file_size(KERNEL_VOL_FLASH, gz, size)) {
        path     = gz;
        encoding = "gzip";
    } else {
        // Serve custom /flash/site/404.html(.gz) if present, else built-in HTML 404.
        if (file_size(KERNEL_VOL_FLASH, k404Raw, size)) {
            send_file(req->conn, "404 Not Found", "text/html; charset=utf-8", nullptr,
                      KERNEL_VOL_FLASH, k404Raw, size, nullptr);
        } else if (file_size(KERNEL_VOL_FLASH, k404Gz, size)) {
            send_file(req->conn, "404 Not Found", "text/html; charset=utf-8", "gzip",
                      KERNEL_VOL_FLASH, k404Gz, size, nullptr);
        } else {
            g_http->respond(req->conn, "404 Not Found", "text/html; charset=utf-8",
                            "gzip", reinterpret_cast<const char*>(not_found_page::data),
                            not_found_page::size);
        }
        return HTTP_HANDLED;
    }

    const int sent = send_file(req->conn, "200 OK", static_files::content_type_for(rel), encoding,
                               vol, path, size, req->range);
    if (!sent && g_k->log && g_k->log->write) {
        char msg[96];
        applet_util::Text t(msg, sizeof msg);
        t.add("send failed: ").add(req->path);
        g_k->log->write(KERNEL_LOG_WARN, "site", msg);
    }
    return HTTP_HANDLED;
}

const char* const kDeps[] = {"http"};

int mod_init(const KernelApi* k)
{
    if (!k || !k->fs || !k->applet) return -1;
    g_http = static_cast<const HttpApi*>(k->applet->get_function("http", HTTP_API_NAME));
    if (!g_http || !g_http->respond_stream_hdr || !g_http->respond_hdr) return -2;
    g_k = k;
    for (uint8_t i = 0; i < kStreamSlots; ++i) g_reads[i] = SiteRead{};
    g_open = OpenReader{};

    HttpHandler h{};
    h.on_headers = on_get;
    g_handler = g_http->register_handler("GET", "/", &h);
    return g_handler > 0 ? 0 : -3;
}

void mod_deinit()
{
    if (g_http && g_handler > 0) {
        g_http->unregister_handler(g_handler);
        g_handler = 0;
    }
    close_reader();
    g_http = nullptr;
    g_k    = nullptr;
}

} // namespace

#ifndef APPLET_MODULE_SYMBOL
#define APPLET_MODULE_SYMBOL applet_info
#endif

extern const AppletModule APPLET_MODULE_SYMBOL;
__attribute__((used, section(".applet_info")))
const AppletModule APPLET_MODULE_SYMBOL = {
    KERNEL_ABI,
    "site",
    KERNEL_VERSION(1, 0, 0),
    kDeps,
    1,
    mod_init,
    mod_deinit,
    nullptr,
};

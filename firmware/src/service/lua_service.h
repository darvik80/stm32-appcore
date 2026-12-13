#ifndef SERVICE_LUA_SERVICE_H
#define SERVICE_LUA_SERVICE_H

/**
 * @file lua_service.h
 * @brief Lua 5.4 scripting for the operator console (`!LUA`).
 *
 * The interpreter runs only when the console asks for it and always inside the
 * app-loop thread. Scripts are read through KernelFsApi, executed under a time
 * limit and an instruction hook, and talk to the firmware through a `kernel`
 * table (sys, log, fs, hw, gpio, net, config, applets). No io/os/package/debug
 * libraries are opened, and the config binding never exposes credentials.
 *
 * Memory comes from LuaPool, a fixed 24 KiB arena; the newlib heap is unused.
 */

#include <cstddef>
#include <cstdint>

#include "kernel/kernel_api.h"
#include "service.h"
#include "service/lua_config.h"
#include "service/lua_pool.h"

struct lua_State;

class LuaService final : public Service {
public:
    static constexpr uint32_t kTimeoutMs      = LUA_TIMEOUT_MS;
    static constexpr uint32_t kMaxScriptBytes = LUA_MAX_SCRIPT_BYTES;
    static constexpr uint32_t kMaxFsReadBytes = LUA_MAX_FS_READ_BYTES;
    static constexpr uint32_t kMaxFsWriteBytes = LUA_MAX_FS_WRITE_BYTES;

    explicit LuaService(const KernelApi* api) noexcept;
    ~LuaService() override;

    const char* name() const override { return "lua"; }
    bool init() noexcept override;
    void stop() noexcept override;
    bool healthy() const noexcept override;

    /**
     * @brief Console backend for `!LUA [run <path>|stop|status]`.
     *
     * On success writes a complete "!OK ...\n" line into @p out and returns
     * true. On failure writes a bare reason (the loader adds "!ERR ") and
     * returns false.
     */
    bool command(const char* arg, char* out, uint32_t cap) noexcept;

    /** @brief Lexically opened state (created on the first run). */
    bool state_open() const noexcept { return state_ != nullptr; }

    const LuaPool& pool() const noexcept { return pool_; }

private:
    struct Reader;

    bool   create_state() noexcept;
    void   close_state() noexcept;
    bool   run_file(const char* path, char* out, uint32_t cap) noexcept;
    bool   run_status(char* out, uint32_t cap) noexcept;
    void   set_last(const char* msg) noexcept;

    const KernelApi* api_ = nullptr;
    LuaPool          pool_;
    lua_State*       state_ = nullptr;
    bool             ready_ = false;
    uint32_t         runs_ = 0;
    uint32_t         deadline_ms_ = 0;
    char             last_[80] = "none";
};

/** @brief UartLoader hook; safe to call when the service is absent. */
bool lua_console_command(const char* arg, char* out, size_t cap, void* ctx) noexcept;

#endif // SERVICE_LUA_SERVICE_H

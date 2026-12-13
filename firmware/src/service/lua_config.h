#ifndef SERVICE_LUA_CONFIG_H
#define SERVICE_LUA_CONFIG_H

/**
 * @file lua_config.h
 * @brief Compile-time knobs for the Lua service.
 *
 * CMake passes LUA_SUPPORT; the remaining values have reference defaults and
 * can be overridden with -D in the compiler flags.
 */

#ifndef LUA_SUPPORT
#define LUA_SUPPORT 1
#endif

#ifndef LUA_POOL_BYTES
#define LUA_POOL_BYTES (24u * 1024u)
#endif

#ifndef LUA_TIMEOUT_MS
#define LUA_TIMEOUT_MS 2000u
#endif

#ifndef LUA_MAX_SCRIPT_BYTES
#define LUA_MAX_SCRIPT_BYTES (16u * 1024u)
#endif

#ifndef LUA_MAX_FS_READ_BYTES
#define LUA_MAX_FS_READ_BYTES (16u * 1024u)
#endif

#ifndef LUA_MAX_FS_WRITE_BYTES
#define LUA_MAX_FS_WRITE_BYTES (32u * 1024u)
#endif

#endif // SERVICE_LUA_CONFIG_H

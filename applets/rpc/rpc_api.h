#ifndef RPC_API_H
#define RPC_API_H

/**
 * @file rpc_api.h
 * @brief Extended C API ("rpc.v1") exported by the `rpc` applet.
 *
 * `iot` forwards the `cmd` RPC method here: operator console commands. Lines
 * that stream data or reboot are refused.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RPC_API_V1_NAME "rpc.v1"

typedef struct {
    uint32_t version;   /* 3 */

    /**
     * @brief Run one console command, e.g. "!APPS" or "APPS" (the '!' is optional).
     * @param line  NUL-terminated command, no newline.
     * @param out   Receives the reply text (NUL-terminated, truncated to cap-1).
     * @return 0 when the command was run (the reply may still be "!ERR ..."), -1 on bad input.
     */
    int (*exec)(const char* line, char* out, uint32_t cap);
} RpcApiV1;

#ifdef __cplusplus
}
#endif

#endif /* RPC_API_H */

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Copy console bytes into the SWD log ring read by OpenOCD. */
void swd_log_write(const char *data, size_t len);

#ifdef __cplusplus
}
#endif

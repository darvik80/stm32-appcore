#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Start USB CDC on the board USB-C port (PA11 DM, PA12 DP). */
bool usb_cdc_init(void);

/** True after the host has set a USB configuration. */
bool usb_cdc_configured(void);

/** Queue bytes for the USB-C CDC serial port. Drops data only when the queue is full. */
void usb_cdc_write(const char *data, size_t len);

/** Take bytes received from the USB-C CDC serial port. */
size_t usb_cdc_read(uint8_t *dst, size_t cap);

/** Called from the USB interrupt when CDC bytes arrive. */
void usb_cdc_set_rx_wake(void (*cb)(void *ctx), void *ctx);

#ifdef __cplusplus
}
#endif

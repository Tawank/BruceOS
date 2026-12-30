#pragma once

#include "core_sdk/process.h"
#include "core_sdk/result.h"

/* Public declarations live in core_sdk/uart.h. The declaration below is
 * core-internal: a core service (GPS, cellular) binds a UART it has already
 * configured as a board/extmod HAL device, so the UART core is the single owner
 * of the controllers and apps can share them through the same serialization. */

typedef struct hal_device hal_device_t;

/* Open (if needed) and reference-count the controller of an already-configured
 * HAL UART device, returning a handle usable with the uart__* functions. Unlike
 * uart__open() this needs no permission and is not tied to a process; the caller
 * releases it with uart__close(). */
bruce_result_t uart__bind_device(const hal_device_t *device, int rx_buffer, bruce_uart_id_t *out);

/* Release a handle from uart__bind_device(). Closes the controller once its last
 * handle (bound or app) is gone. No permission or process-ownership check. */
bruce_result_t uart__unbind(bruce_uart_id_t uart);

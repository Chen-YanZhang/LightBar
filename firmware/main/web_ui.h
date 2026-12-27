// web_ui.h - built-in HTTP server: web console (overview/update/provisioning/
// Matter pairing/help/advanced) + REST API + OTA upload + pairing QR.
//
// Start is idempotent and safe before Wi-Fi is up (it listens once an interface
// has an address). No authentication/TLS: trusted LAN only. Endpoints and
// fields: docs/HTTP_API.md. See docs/ARCHITECTURE.md 8, docs/CODE_MAP.md.

#pragma once
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the HTTP server (idempotent). Safe to call before Wi-Fi is up; it just
 * starts listening once an interface has an address. */
esp_err_t web_ui_start(void);

/* FreeRTOS handle of the HTTP server task (NULL if not seen yet). */
void *web_ui_task_handle(void);

#ifdef __cplusplus
}
#endif

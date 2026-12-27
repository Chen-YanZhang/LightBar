// app_matter.h - Matter API for LightBar (C++ implementation in app_matter.cpp).
//
// Covers: bring-up of the light endpoint; setup payload (permanent code and the
// device-generated temporary pairing window); attribute shadow / data-model
// readbacks used by /api/status (diagnostics); WiFi provisioning / factory-reset
// jobs posted to the Matter task; and lb_matter_sync_target() - the single entry
// point for pushing a locally changed light target into the Matter data model.
// Shadows must mirror the data model; see docs/ARCHITECTURE.md 5.2.
//
// Pairing-window calls from the HTTP task must hold the CHIP stack lock (handled
// inside app_matter.cpp). No BLE: pairing is IP/on-network only.
// See docs/ARCHITECTURE.md 5 and docs/CODE_MAP.md.

#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Create the Matter node and the light endpoint and start the stack. Returns
 * false when the node, the endpoint or the stack itself could not be started. */
bool lightbar_matter_start(void);

/* Onboarding codes for the provisioning page: the 11-digit manual setup code and
 * the base38 QR payload. Both need the Matter stack to be initialised. */
esp_err_t lb_matter_setup_code(char *manual, size_t manual_len, char *qr, size_t qr_len);

/* True once the node has at least one fabric. */
bool lb_matter_commissioned(void);

/* Join a Wi-Fi network through CHIP's own commissioning driver instead of poking
 * esp_wifi directly. Doing it directly leaves the Matter stack holding no
 * configured network, which floods the log with "Failed to get configured
 * network" and loses the credentials on the next reconnect. */
esp_err_t lb_matter_wifi_connect(const char *ssid, const char *password);

/* Erase the Wi-Fi provisioning stored inside the Matter stack. */
esp_err_t lb_matter_wifi_forget(void);

/* Full Matter factory reset (fabrics, credentials, Wi-Fi provision) followed by
 * a restart. Runs on the CHIP task; returns once the job is queued. */
esp_err_t lb_matter_factory_reset(void);

/* Stop the Matter stack from retrying a network that cannot be reached. Without
 * this a failed join spins every 100 ms forever, which starves the HTTP server
 * and makes every Wi-Fi scan fail with "STA is connecting". */
esp_err_t lb_matter_wifi_station_pause(void);

/* One source of truth: after anything changes lightbar_out outside Matter (web
 * console, sun curve), call this so OnOff / CurrentLevel / ColorTemperatureMireds
 * are updated in the Matter data model and Home Assistant sees the change. */
esp_err_t lb_matter_sync_target(void);

/* Called by lightbar_out when diagnostic drive changes: updates Mode Select
 * CurrentMode and publishes the physical light state (or the real target). */
void lb_matter_report_diag(void);

/* What the Matter data model currently holds (the shadows our attribute
 * callbacks maintain). Compare with /api/status.light - the physical target -
 * to tell "we never published it" apart from "the controller did not show it". */
void lb_matter_get_shadow(bool *on, uint8_t *level, uint16_t *mireds);

/* Same, but read straight out of the Matter data model (what a controller's
 * subscription reports), so a stale shadow cannot mask a stale publish. */
void lb_matter_get_model(bool *on, uint8_t *level, uint16_t *mireds);

/* Read ColorMode (0x0008) and EnhancedColorMode (0x4001) straight out of the
 * Matter data model for /api/status diagnostics. */
void lb_matter_get_color_modes(uint8_t *cm, uint8_t *ecm);

/* Multi-admin: open a commissioning window using a freshly generated random
 * passcode (shown to the user), so another ecosystem can be added without
 * revealing the permanent setup code. Returns ESP_ERR_INVALID_STATE when a
 * window is already open - whoever opened it owns the code. */
esp_err_t lb_matter_open_pairing_window(uint16_t seconds, char *manual, size_t manual_len, char *qr,
                                        size_t qr_len, uint32_t *remaining_s);
int lb_matter_pairing_state(uint32_t *remaining_s, int *ours);
esp_err_t lb_matter_close_pairing_window(void);
const char *lb_matter_pairing_qr(void);
const char *lb_matter_pairing_manual(void);

/* FreeRTOS handle of the CHIP/Matter task (NULL if not captured yet). */
void *lb_matter_task_handle(void);

#ifdef __cplusplus
}
#endif

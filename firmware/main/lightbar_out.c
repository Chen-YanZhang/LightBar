// lightbar_out.c - output stage: target, safety-gated apply, register mapping,
// diagnostic drive, current ceiling and acoustic tuning (see lightbar_out.h).
//
// Data path: all sources (Matter, web, CLI, sun policy) only change s_target via
// lightbar_out_set(); lightbar_out_apply() is the single place that writes
// DISPLAY_BRT / USER_CONFIG1 / LED_CURR_CONFIG, and it refuses to write when the
// safety gate is closed or s_inhibit is set. Register-level details are in
// tps92390.h.
//
// PCB3_3 limits: EN is hardwired, so apply() can only make the output dark by
// writing BRT=0 - it cannot disable the boost or clear an ALL_LED_FAULT latch;
// string re-enable requires a VBUS power cycle. See docs/HARDWARE_COMPAT.md.
// Diagnostic mode bypasses CCT mixing and ordinary level/level_cap; it is still
// subject to the safety gate, over-temperature and critical faults.
// See docs/ARCHITECTURE.md 4.4 and docs/CODE_MAP.md.

#include "lightbar_out.h"
#include "lightbar_mix.h"
#include "tps92390.h"
#include "tps_bus.h"
#include "safety_sm.h"
#include "app_matter.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "lb-out";

/* Documented reset of USER_CONFIG1 (Table 7-16): spread-spectrum pseudo-random
 * off, SPREAD_MOD_FREQ 0, SPREAD_RANGE 2 (5.3 %), SLOPE_SELECT 5 (200 ms),
 * dither off, ADV_SLOPE_EN on, reserved bit0 = 1. We only switch BRT_MODE to 2
 * (DISPLAY_BRT register instead of the grounded PWM pin). */
static lb_tuning_t s_tune = { .slope = 5, .dither = 0, .ss_range = 2, .ss_mod = 0, .ss_pseudo = 0 };

/* Composed from the tuning fields; with the defaults above this is exactly
 * 0x08A3 | BRT_MODE(2) = 0x0AA3. */
static uint16_t uc1_value(void)
{
    uint16_t v = TPS_UC1_RESERVED0 | TPS_UC1_ADV_SLOPE_EN | TPS_UC1_BRT_MODE(2u);
    v |= TPS_UC1_SLOPE_SELECT((unsigned)s_tune.slope);
    v |= TPS_UC1_DITHER_SELECT((unsigned)s_tune.dither);
    v |= TPS_UC1_SPREAD_RANGE((unsigned)s_tune.ss_range);
    v |= TPS_UC1_SPREAD_MOD_FREQ((unsigned)s_tune.ss_mod);
    if (s_tune.ss_pseudo) {
        v |= TPS_UC1_SPREAD_PSEUDO_EN;
    }
    return v;
}
#define LB_UC1_VALUE uc1_value()

static lb_target_t s_target = {
    .on = false,
    .level = 200,
    .mireds = LB_CT_WARM_MIREDS,
};
static portMUX_TYPE s_target_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_current_code = LB_LED_CURRENT_LEVEL;
static uint8_t s_level_cap = 254;
static bool s_gate_warned;
static bool s_inhibit;
static lb_diag_drive_t s_diag; /* diagnostic per-channel drive, volatile (never persisted) */
/* Per chip: USER_CONFIG1 + LED_CURR_CONFIG known to be programmed. Cleared by
 * lightbar_out_note_chip_reset() when the monitor sees a reset fingerprint. */
static bool s_configured[2];
static uint16_t s_brt_goal[2]; /* last DISPLAY_BRT written per chip - lets the monitor tell "stuck" from "off" */
/* Catching up after a failed apply(). apply() notes what it could not do, and
 * the monitor calls it again on its next pass while lightbar_out_retry_pending():
 *  - s_apply_fail_streak: apply() calls in a row that could not write a chip
 *    which answers (saturates); retried while it is 1..APPLY_RETRY_MAX;
 *  - s_skipped[i]: chip i was not answering when apply() ran, so it was not
 *    written; retried on the monitor pass after the one that sees it answer. */
#define APPLY_RETRY_MAX 5
static uint8_t s_apply_fail_streak;
static bool s_skipped[2];

bool lightbar_out_channel_requested(int idx)
{
    return (idx >= 0 && idx < 2) && s_brt_goal[idx] > 0;
}

bool lightbar_out_retry_pending(void)
{
    if (s_inhibit) {
        return false; /* apply() refuses anyway (OTA, factory reset) */
    }
    for (int i = 0; i < 2; i++) {
        if (s_skipped[i] && tps_bus_chip(i)->ack) {
            return true; /* a chip apply() had to skip answers again */
        }
    }
    return s_apply_fail_streak > 0 && s_apply_fail_streak <= APPLY_RETRY_MAX;
}

uint16_t lightbar_out_expected_uc1(void)
{
    return LB_UC1_VALUE;
}

void lightbar_out_set_diag(const lb_diag_drive_t *d)
{
    bool was = s_diag.on;
    if (d == NULL) {
        s_diag.on = false;
    } else {
        s_diag.on = d->on;
        s_diag.warm_pct = d->warm_pct > 100 ? 100 : d->warm_pct;
        s_diag.cold_pct = d->cold_pct > 100 ? 100 : d->cold_pct;
    }
    if (was != s_diag.on) {
        ESP_LOGW(TAG, "diagnostic drive %s", s_diag.on ? "ON - channels driven independently" : "off - CCT target restored");
    }
    (void)lightbar_out_apply();
    lb_matter_report_diag();
}

void lightbar_out_get_diag(lb_diag_drive_t *out)
{
    if (out) {
        *out = s_diag;
    }
}

void lightbar_out_get_tuning(lb_tuning_t *out)
{
    if (out) {
        *out = s_tune;
    }
}

static int8_t clampf(int v, int lo, int hi, int8_t keep)
{
    if (v < 0) return keep;
    return (int8_t)(v > hi ? hi : (v < lo ? lo : v));
}

esp_err_t lightbar_out_set_tuning(const lb_tuning_t *t)
{
    if (t == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s_tune.slope = clampf(t->slope, 0, 7, s_tune.slope);
    s_tune.dither = clampf(t->dither, 0, 4, s_tune.dither);
    s_tune.ss_range = clampf(t->ss_range, 0, 3, s_tune.ss_range);
    s_tune.ss_mod = clampf(t->ss_mod, 0, 3, s_tune.ss_mod);
    s_tune.ss_pseudo = clampf(t->ss_pseudo, 0, 1, s_tune.ss_pseudo);

    /* Live rewrite of USER_CONFIG1 only: brightness and current are untouched,
     * so changing slope/spread while the lamp is on does not blink it. */
    esp_err_t first = ESP_OK;
    tps_bus_lock();
    for (int i = 0; i < tps_bus_chip_count(); i++) {
        tps_ctx_t *c = tps_bus_chip(i);
        if (!c->ack || !s_configured[i]) {
            continue; /* unconfigured chips pick the value up on their next apply */
        }
        uint16_t rb = 0;
        esp_err_t e = tps92390_write_verify(c->d100, TPS_REG_USER_CONFIG1, LB_UC1_VALUE, &rb);
        if (e != ESP_OK && first == ESP_OK) {
            first = e;
        }
    }
    tps_bus_unlock();
    ESP_LOGI(TAG, "tuning: slope=%d dither=%d ss_range=%d ss_mod=%d ss_pseudo=%d -> UC1=0x%04X (%s)",
             s_tune.slope, s_tune.dither, s_tune.ss_range, s_tune.ss_mod, s_tune.ss_pseudo,
             (unsigned)LB_UC1_VALUE, esp_err_to_name(first));
    return first;
}

void lightbar_out_note_chip_reset(int idx)
{
    if (idx < 0) {
        s_configured[0] = s_configured[1] = false;
    } else if (idx < 2) {
        s_configured[idx] = false;
    }
}

void lightbar_out_set_level_cap(uint8_t cap)
{
    s_level_cap = (cap < 8) ? 8 : cap;
}

uint8_t lightbar_out_level_cap(void)
{
    return s_level_cap;
}

void lightbar_out_set_fields(int on, int level, int mireds)
{
    taskENTER_CRITICAL(&s_target_mux);
    if (on >= 0) {
        s_target.on = (on != 0);
    }
    if (level >= 0) {
        s_target.level = (uint8_t)(level > 254 ? 254 : level);
    }
    if (mireds >= 0) {
        s_target.mireds = (uint16_t)mireds;
    }
    taskEXIT_CRITICAL(&s_target_mux);
    esp_err_t e = lightbar_out_apply();
    if (e == ESP_ERR_INVALID_STATE && !s_gate_warned) {
        s_gate_warned = true;
        ESP_LOGW(TAG, "output suppressed: safety gate closed (target stored, apply on gate open)");
    }
}

void lightbar_out_set(bool on, uint8_t level, uint16_t mireds)
{
    lightbar_out_set_fields(on ? 1 : 0, (int)level, (int)mireds);
}

void lightbar_out_set_mireds(uint16_t mireds)
{
    lightbar_out_set_fields(-1, -1, (int)mireds);
}

void lightbar_out_get(lb_target_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL(&s_target_mux);
    *out = s_target;
    taskEXIT_CRITICAL(&s_target_mux);
}

uint8_t lightbar_out_current_code(void)
{
    return s_current_code;
}

uint8_t lightbar_out_set_current(uint8_t level)
{
    if (level > LB_LED_CURRENT_MAX) {
        level = LB_LED_CURRENT_MAX;
    }
    s_current_code = level;
    lightbar_out_note_chip_reset(-1); /* ceiling changed -> rewrite LED_CURR_CONFIG */
    esp_err_t e = lightbar_out_apply();
    ESP_LOGI(TAG, "LED current ceiling level=0x%02X -> code 0x%03X (%s)", level,
             (unsigned)TPS_CURR_CODE(level), esp_err_to_name(e));
    return s_current_code;
}

void lightbar_out_inhibit(bool on)
{
    s_inhibit = on;
    if (on) {
        lightbar_out_emergency_off();
        ESP_LOGW(TAG, "outputs INHIBITED (apply() is a no-op until released)");
    } else {
        ESP_LOGW(TAG, "outputs released");
        /* Put the stored target back (gate permitting). Without this an aborted
         * OTA left the lamp dark until the next light command. */
        (void)lightbar_out_apply();
    }
}

/* One-time chip configuration, done with the string current sink at zero
 * brightness so a changed ceiling can never flash the lamp. */
static esp_err_t configure_chip(tps_ctx_t *c, int idx)
{
    uint16_t rb = 0;
    esp_err_t e = tps92390_write_verify(c->d100, TPS_REG_USER_CONFIG1, LB_UC1_VALUE, &rb);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s USER_CONFIG1 write failed: %s (rb=0x%04X)", c->name, esp_err_to_name(e), rb);
        return e;
    }
    e = tps92390_set_current_code(c->d100, TPS_CURR_CODE(s_current_code), &rb);
    if (e == TPS_ERR_VERIFY_MISMATCH) {
        /* The chip rewrites LED_CURRENT itself on ISET short (1/4) or missing
         * LEDSET (0x3FF) - report, keep going, the monitor will show the fault. */
        ESP_LOGW(TAG, "%s LED_CURR_CONFIG wrote 0x%03X but reads 0x%04X - chip is limiting current "
                      "(check BOOST_STATUS ISET/LEDSET)", c->name, (unsigned)TPS_CURR_CODE(s_current_code), rb);
    } else if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s LED_CURR_CONFIG write failed: %s", c->name, esp_err_to_name(e));
        return e;
    }
    s_configured[idx] = true;
    ESP_LOGI(TAG, "%s configured: UC1=0x%04X (BRT_MODE=2, SLOPE_SELECT=%d) LED_CURR=0x%03X", c->name,
             (unsigned)LB_UC1_VALUE, (int)s_tune.slope, (unsigned)TPS_CURR_CODE(s_current_code));
    return ESP_OK;
}

esp_err_t lightbar_out_apply(void)
{
    if (s_inhibit) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!safety_sm_gate_open()) {
        return ESP_ERR_INVALID_STATE;
    }

    lb_target_t tgt = { 0 };
    lightbar_out_get(&tgt);
    uint8_t lvl = tgt.on ? tgt.level : 0;
    if (lvl > s_level_cap) {
        lvl = s_level_cap;
    }
    lb_brt_t b;
    if (s_diag.on) {
        /* Diagnostic mode: the two channels are driven independently from the
         * CCT mixer. Each slider is a plain 0..100 % of DISPLAY_BRT, so both
         * chips can sit at 100 % at the same time (thermal / efficiency tests).
         * The stored CCT target is untouched and comes back when diag is off. */
        b.warm = (uint16_t)(((uint32_t)s_diag.warm_pct * 65535u) / 100u);
        b.cold = (uint16_t)(((uint32_t)s_diag.cold_pct * 65535u) / 100u);
        b.mireds_used = tgt.mireds;
        lvl = (s_diag.warm_pct || s_diag.cold_pct) ? 254 : 0;
    } else {
        b = lb_mix(lvl, tgt.mireds);
    }

    /* Smallest DISPLAY_BRT that still yields one DAC LSB at the current ceiling
     * (DAC = code * BRT / 65535), so "level 1" is a dim glow, not off. */
    const uint16_t code_max = TPS_CURR_CODE(s_current_code);
    const uint16_t brt_min = (code_max > 0) ? (uint16_t)((65535u + code_max - 1u) / code_max) : 1u;
    if (lvl > 0) {
        if (b.warm > 0 && b.warm < brt_min) b.warm = brt_min;
        if (b.cold > 0 && b.cold < brt_min) b.cold = brt_min;
    }

    esp_err_t first = ESP_OK;
    tps_bus_lock();
    /* Re-check under the bus lock. The checks at the top ran before we waited
     * for the lock; the monitor (or OTA) may have closed the gate and written
     * DISPLAY_BRT=0 in the meantime, and a write from here would re-light the
     * lamp behind its back. Whoever closes the gate changes the state first and
     * takes this lock for its own BRT=0 write afterwards, so a gate seen open
     * here is either still open or is followed by that write. */
    if (s_inhibit || !safety_sm_gate_open()) {
        tps_bus_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    int n = tps_bus_chip_count();
    for (int i = 0; i < n; i++) {
        tps_ctx_t *c = tps_bus_chip(i);
        s_skipped[i] = !c->ack; /* not written now: re-applied once it answers again */
        if (!c->ack) {
            continue;
        }
        esp_err_t e = ESP_OK;
        uint16_t brt = (i == 0) ? b.warm : b.cold; /* chip0=warm, chip1=cold */
        uint16_t rb = 0;

        if (!s_configured[i]) {
            /* Configure with the sink off first: a fresh chip (POR) has
             * LED_CURR=0xFFF and BRT_MODE=0, and we never want BRT_MODE=2 to
             * take effect while an unknown DISPLAY_BRT value is in the register. */
            e = tps92390_set_brightness(c->d100, 0, &rb);
            if (e == ESP_OK) {
                e = configure_chip(c, i);
            }
        }
        if (e == ESP_OK) {
            e = tps92390_set_brightness(c->d100, brt, &rb);
            if (e == ESP_OK) {
                s_brt_goal[i] = brt;
            }
        }
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "%s apply failed: %s (rb=0x%04X)", c->name, esp_err_to_name(e), rb);
            if (first == ESP_OK) {
                first = e;
            }
        }
    }
    /* Remember a failed write (still under the bus lock, so two tasks cannot
     * overwrite each other's result). The monitor comes back with another
     * apply() on its next pass (lightbar_out_retry_pending), so one bus glitch
     * does not leave a channel dark or at a stale level until the next light
     * command. */
    if (first != ESP_OK) {
        if (s_apply_fail_streak < 255) {
            s_apply_fail_streak++;
        }
    } else {
        s_apply_fail_streak = 0;
    }
    tps_bus_unlock();

    ESP_LOGD(TAG, "apply on=%d level=%u mireds=%u -> warm=%u cold=%u", tgt.on, lvl,
             tgt.mireds, b.warm, b.cold);
    return first;
}

/* DISPLAY_BRT=0 on both chips. The write is verified by read-back. A chip that
 * answered the monitor's last poll gets up to 3 attempts. A chip that did not
 * answer still gets one attempt: its "ack" flag is a one-sample snapshot, and
 * the off write must not be skipped because of one missed read. Returns a bit
 * mask of the answering chips whose write did not land (bit i = chip i).
 * lightbar_out_hold_off() repeats all of this every second for as long as the
 * gate stays closed or the outputs are inhibited. */
static unsigned brt_zero_all(void)
{
    unsigned failed = 0;
    tps_bus_lock();
    int n = tps_bus_chip_count();
    for (int i = 0; i < n; i++) {
        tps_ctx_t *c = tps_bus_chip(i);
        const int tries = c->ack ? 3 : 1;
        uint16_t rb = 0;
        esp_err_t e = ESP_FAIL;
        for (int attempt = 0; attempt < tries && e != ESP_OK; attempt++) {
            e = tps92390_set_brightness(c->d100, 0x0000, &rb);
        }
        if (e != ESP_OK && c->ack) {
            failed |= 1u << i;
        }
        s_brt_goal[i] = 0;
    }
    tps_bus_unlock();
    return failed;
}

void lightbar_out_emergency_off(void)
{
    unsigned failed = brt_zero_all();
    for (int i = 0; i < tps_bus_chip_count(); i++) {
        if (failed & (1u << i)) {
            ESP_LOGE(TAG, "%s emergency off write failed", tps_bus_chip(i)->name);
        }
    }
    ESP_LOGW(TAG, "emergency off: DISPLAY_BRT=0 on both channels");
}

void lightbar_out_hold_off(void)
{
    static unsigned s_hold_failed; /* only the monitor task calls this */
    tps_bus_lock();
    /* Decided under the bus lock: every apply() re-checks s_inhibit and the
     * gate under this same lock, so a zero written here can never land after
     * a write that was allowed to bring the light back. */
    if (!s_inhibit && safety_sm_gate_open()) {
        tps_bus_unlock();
        s_hold_failed = 0;
        return; /* the lamp is allowed to be on: nothing to hold */
    }
    unsigned failed = brt_zero_all(); /* takes the (recursive) bus lock again */
    tps_bus_unlock();
    if (failed != 0 && failed != s_hold_failed) {
        ESP_LOGE(TAG, "outputs must be off but DISPLAY_BRT=0 is not confirmed (chip mask 0x%X) - retrying every second",
                 failed);
    }
    s_hold_failed = failed;
}
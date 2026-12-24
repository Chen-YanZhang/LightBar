// app_matter.cpp - Matter device layer for LightBar (see app_matter.h).
//
// Implements:
//  * ColorTemperatureLight endpoint (0x010C): OnOff + LevelControl + ColorControl
//    (CT) + ModeSelect + Identify/Groups; OTA Requestor on the root endpoint;
//  * attribute_cb(): controller writes -> lightbar_out target, with a PRE_UPDATE
//    guard that keeps diagnostic mode alive (explicit OFF still exits);
//  * shadow sync: CurrentLevel is nullable uint8, ColorTemperatureMireds is a
//    plain uint16; attribute::update() skips the callback when the value is
//    unchanged (NOT_FINISHED), so lb_matter_sync_target() publishes all three
//    unconditionally and realigns shadows on success;
//  * multi-admin pairing window: device-generated random passcode/discriminator/
//    salt -> PBKDF2 -> SPAKE2+ verifier -> Enhanced Commissioning Window;
//  * setup/QR payload generation (on-network only, no BLE);
//  * WiFi/factory jobs posted to the Matter task via PlatformMgr().ScheduleWork
//    to avoid CHIP stack-lock panics from the HTTP task.
//
// PCB3_3: no BLE (CONFIG_BT_ENABLED off; the image does not fit with BLE), test
// VID/PID 0xFFF1/0x8000, fixed test PIN 20202021 / discriminator 3840.
// See docs/ARCHITECTURE.md 4.1/5, docs/HARDWARE_COMPAT.md 11, docs/CODE_MAP.md.

#include <esp_matter.h>
#include <app/server/Server.h>
#include <app/server/CommissioningWindowManager.h>
#include <credentials/FabricTable.h>
#include <crypto/CHIPCryptoPAL.h>
#include <esp_timer.h>
#include <esp_random.h>
#include <platform/ESP32/NetworkCommissioningDriver.h>
#include <platform/ESP32/ESP32Utils.h>
#include <platform/PlatformManager.h>
#include <platform/ConnectivityManager.h>
#include <esp_log.h>
#include <platform/CommissionableDataProvider.h>
#include "app_matter.h"
#include "lightbar_out.h"
#include "lightbar_mix.h"
#include "rgb_status.h"
#include "solar_policy.h"
#include "evlog.h"
#include "esp_matter_ota.h"
#include <setup_payload/SetupPayload.h>
#include <setup_payload/ManualSetupPayloadGenerator.h>
#include <setup_payload/QRCodeSetupPayloadGenerator.h>
#include <string>
#include <app/clusters/mode-select-server/SupportedModesManager.h>
#include <app-common/zap-generated/cluster-objects.h>

using namespace esp_matter;
using namespace esp_matter::endpoint;

static const char *TAG = "lb-matter";

/* Cluster/attribute ids spelled numerically on purpose: stable across the
 * connectedhomeip header reshuffles that esp_matter 1.6 sits on. */
static constexpr uint32_t CLUSTER_ON_OFF = 0x0006;
static constexpr uint32_t ATTR_ON_OFF = 0x0000;
static constexpr uint32_t CLUSTER_LEVEL_CONTROL = 0x0008;
/* Matter LevelControl remaps ZCL ids: CurrentLevel = 0x0000 (0x0011 is OnLevel).
 * Confirmed on hardware: boot init posts cluster 0x0008 / attr 0x0000. */
static constexpr uint32_t ATTR_CURRENT_LEVEL = 0x0000;
static constexpr uint32_t CLUSTER_COLOR_CONTROL = 0x0300;
static constexpr uint32_t ATTR_COLOR_TEMP_MIREDS = 0x0007;

static bool s_on;
static uint8_t s_level = 200;
static uint16_t s_mireds = LB_CT_WARM_MIREDS;
static uint16_t s_endpoint_id;
static bool s_syncing;

/* ---- Mode Select (0x0050): "Normal" / "Diagnostic" ------------------------
 * The only standard way to show the bench diagnostic mode in a Matter
 * controller. Home Assistant renders it as a select entity on the device;
 * switching it to Normal exits diagnostic drive, the web toggle moves it. */
#define CLUSTER_MODE_SELECT 0x0050u
#define ATTR_CURRENT_MODE   0x0003u
#define LB_MODE_NORMAL      0u
#define LB_MODE_DIAG        1u

namespace {
using chip::app::Clusters::ModeSelect::SupportedModesManager;
using ModeOption = chip::app::Clusters::ModeSelect::Structs::ModeOptionStruct::Type;
using SemanticTag = chip::app::Clusters::ModeSelect::Structs::SemanticTagStruct::Type;

class LbModesManager : public SupportedModesManager {
public:
    ModeOptionsProvider getModeOptionsProvider(chip::EndpointId ep) const override
    {
        if (ep != s_endpoint_id) return ModeOptionsProvider();
        return ModeOptionsProvider(&kModes[0], &kModes[0] + kCount);
    }
    chip::Protocols::InteractionModel::Status getModeOptionByMode(chip::EndpointId ep, uint8_t mode,
                                                                   const ModeOption **out) const override
    {
        if (ep != s_endpoint_id) return chip::Protocols::InteractionModel::Status::UnsupportedEndpoint;
        for (size_t i = 0; i < kCount; i++) {
            if (kModes[i].mode == mode) { *out = &kModes[i]; return chip::Protocols::InteractionModel::Status::Success; }
        }
        return chip::Protocols::InteractionModel::Status::InvalidCommand;
    }
private:
    static constexpr size_t kCount = 2;
    static const ModeOption kModes[kCount];
};
const ModeOption LbModesManager::kModes[kCount] = {
    { .label = chip::CharSpan::fromCharString("Normal"),     .mode = LB_MODE_NORMAL, .semanticTags = chip::app::DataModel::List<const SemanticTag>() },
    { .label = chip::CharSpan::fromCharString("Diagnostic"), .mode = LB_MODE_DIAG,   .semanticTags = chip::app::DataModel::List<const SemanticTag>() },
};
LbModesManager s_modes_mgr;
} // namespace
static esp_err_t attribute_cb(attribute::callback_type_t type, uint16_t endpoint_id, uint32_t cluster_id,
                              uint32_t attribute_id, esp_matter_attr_val_t *val, void *priv_data)
{
    (void)endpoint_id;
    (void)priv_data;

    if (type == attribute::PRE_UPDATE) {
        /* While diagnostic drive owns the outputs, ordinary controller traffic
         * must not kick the bench mode out: Home Assistant / Apple Home write
         * brightness and colour (Adaptive Lighting ramps, UI sync) as soon as
         * the light state changes, and the old "any light command leaves
         * diagnostic mode" rule turned diagnostic mode OFF within a second of
         * enabling it. Only an explicit OFF is still honoured - it is the
         * safety escape (HA/Apple "turn off" always works).
         * Our own publishes run with s_syncing set and pass through. */
        if (!s_syncing &&
            (cluster_id == CLUSTER_ON_OFF || cluster_id == CLUSTER_LEVEL_CONTROL ||
             cluster_id == CLUSTER_COLOR_CONTROL)) {
            lb_diag_drive_t d;
            lightbar_out_get_diag(&d);
            bool explicit_off = (cluster_id == CLUSTER_ON_OFF && attribute_id == ATTR_ON_OFF && val != nullptr &&
                                 val->get_storage_type() == ESP_MATTER_VAL_TYPE_BOOLEAN && !val->val.b);
            if (d.on && !explicit_off) {
                evlog("matter", "light cmd ignored - diagnostic mode active");
                return ESP_ERR_INVALID_STATE;
            }
        }
        return ESP_OK; /* PRE_UPDATE: allow; commands update the DB, we act after */
    }
    if (type != attribute::POST_UPDATE) {
        return ESP_OK;
    }

    /* CurrentLevel is nullable in Matter, so compare storage types (nullable
     * bit stripped, enum/bitmap normalized) and reject null payloads. */
    if (val->is_null()) {
        return ESP_OK;
    }

    if (cluster_id == CLUSTER_MODE_SELECT && attribute_id == ATTR_CURRENT_MODE) {
        if (s_syncing || val->get_storage_type() != ESP_MATTER_VAL_TYPE_UINT8) {
            return ESP_OK;
        }
        lb_diag_drive_t d;
        lightbar_out_get_diag(&d);
        bool want = (val->val.u8 == LB_MODE_DIAG);
        evlog("matter", "mode select -> %s", want ? "Diagnostic" : "Normal");
        if (want != d.on) {
            d.on = want;
            lightbar_out_set_diag(&d);   /* reports the resulting light state back (s_syncing) */
        }
        return ESP_OK;
    }

    bool handled = false;
    bool ct_changed = false;
    switch (cluster_id) {
    case CLUSTER_ON_OFF:
        if (attribute_id == ATTR_ON_OFF && val->get_storage_type() == ESP_MATTER_VAL_TYPE_BOOLEAN) {
            s_on = val->val.b;
            handled = true;
        }
        break;
    case CLUSTER_LEVEL_CONTROL:
        if (attribute_id == ATTR_CURRENT_LEVEL && val->get_storage_type() == ESP_MATTER_VAL_TYPE_UINT8) {
            s_level = val->val.u8;
            handled = true;
        }
        break;
    case CLUSTER_COLOR_CONTROL:
        if (attribute_id == ATTR_COLOR_TEMP_MIREDS && val->get_storage_type() == ESP_MATTER_VAL_TYPE_UINT16) {
            s_mireds = val->val.u16;
            handled = true;
            ct_changed = true;
        }
        break;
    }

    if (!handled) {
        return ESP_OK;
    }

    /* attribute::update() fires this callback synchronously. When the write came
     * from lb_matter_sync_target() (web page / sun curve -> Matter) the shadow
     * copies above are all we want: the output is already set, and a colour
     * published BY the sun curve must not be mistaken for a manual one (that
     * used to switch sun-following off on its own first update). */
    if (s_syncing) {
        return ESP_OK;
    }
    if (ct_changed) {
        /* A hand-set colour beats the sun curve until the user turns it back on. */
        solar_policy_note_manual_ct();
    }

    /* In diagnostic mode only an explicit OFF can reach here (PRE_UPDATE rejects
     * the rest). It is the safety escape: exit diagnostic drive and turn the
     * lamp off, but keep the stored target's brightness/colour instead of the
     * synthetic values diagnostic mode had published to the data model. */
    lb_diag_drive_t d;
    lightbar_out_get_diag(&d);
    if (d.on) {
        lb_target_t cur = { 0 };
        lightbar_out_get(&cur);
        s_on = false;
        s_level = cur.level;
        s_mireds = cur.mireds;
        ESP_LOGI(TAG, "off in diagnostic mode -> back to Normal (target %u/%u kept)", (unsigned)cur.level,
                 (unsigned)cur.mireds);
        evlog("matter", "off in diag -> Normal (target %u/%u kept)", (unsigned)cur.level, (unsigned)cur.mireds);
        lightbar_out_set(false, cur.level, cur.mireds);
        lightbar_out_set_diag(NULL);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "attr ep=%u cluster=0x%04X attr=0x%04X -> on=%d level=%u mireds=%u", endpoint_id,
             (unsigned)cluster_id, (unsigned)attribute_id, s_on, s_level, s_mireds);
    evlog("matter", "cl=%04X attr=%04X -> on=%d lvl=%u mi=%u", (unsigned)cluster_id, (unsigned)attribute_id,
          s_on, s_level, s_mireds);
    lightbar_out_set(s_on, s_level, s_mireds);
    return ESP_OK;
}

static esp_err_t identify_cb(identification::callback_type_t type, uint16_t endpoint_id, uint8_t effect_id,
                             uint8_t effect_variant, void *priv_data)
{
    (void)priv_data;
    /* M4: blink the WS2812 strip for identification. For now, log only. */
    ESP_LOGI(TAG, "identify ep=%u type=%d effect=%u variant=%u", endpoint_id, (int)type, effect_id, effect_variant);
    return ESP_OK;
}

static void matter_event_cb(const chip::DeviceLayer::ChipDeviceEvent *event, intptr_t arg)
{
    (void)arg;
    using namespace chip::DeviceLayer::DeviceEventType;
    switch (event->Type) {
    case kCommissioningComplete:
        ESP_LOGI(TAG, "commissioning complete (fabric %u)", (unsigned)event->CommissioningComplete.fabricIndex);
        evlog("matter", "commissioning complete fabric=%u", (unsigned)event->CommissioningComplete.fabricIndex);
        break;
    case kFabricRemoved:
        ESP_LOGW(TAG, "fabric removed");
        evlog("matter", "fabric removed");
        break;
    case kCommissioningWindowOpened:
        ESP_LOGI(TAG, "commissioning window opened (BLE pairing active)");
        evlog("matter", "commissioning window opened");
        rgb_status_note_pairing(true);
        break;
    case kCommissioningWindowClosed:
        ESP_LOGI(TAG, "commissioning window closed");
        evlog("matter", "commissioning window closed");
        rgb_status_note_pairing(false);
        break;
    case kServerReady:
        evlog("matter", "server ready (fabrics=%u)", (unsigned)chip::Server::GetInstance().GetFabricTable().FabricCount());
        /* Belt and braces: publish the real target once the data model is up, so
         * a controller that connects later can never see stale values. */
        lb_matter_sync_target();
        break;
    case kSecureSessionEstablished:
        /* A controller (HA) re-established a CASE session: from here on it can
         * control the lamp again. This is what ends the "unavailable" window. */
        evlog("matter", "session established type=%u peer=%08X", (unsigned)event->SecureSessionEstablished.SecureSessionType,
              (unsigned)(event->SecureSessionEstablished.PeerNodeId & 0xFFFFFFFFu));
        break;
    case kInternetConnectivityChange:
        evlog("matter", "internet ipv4=%d ipv6=%d", (int)event->InternetConnectivityChange.IPv4,
              (int)event->InternetConnectivityChange.IPv6);
        break;
    case kCHIPoBLEConnectionEstablished:
        evlog("matter", "BLE connection (commissioner)");
        break;
    case kOtaStateChanged:
        evlog("matter", "OTA requestor state changed");
        break;
    default:
        ESP_LOGD(TAG, "matter event type=%d", (int)event->Type);
        break;
    }
}

void lightbar_matter_start(void)
{
    node::config_t node_cfg;
    node_t *node = node::create(&node_cfg, attribute_cb, identify_cb);
    if (node == nullptr) {
        ESP_LOGE(TAG, "node create failed");
        return;
    }

    color_temperature_light::config_t lcfg;
    lcfg.on_off.on_off = false;
    /* Seed the Matter data model from what the lamp is actually doing: the NVS
     * restore in safety_sm ran before this endpoint existed, so its sync call
     * was a no-op and the shadows would otherwise stay at the compile-time
     * default (level 200) while the lamp sits at the restored level. That is
     * exactly how HA ended up showing 79 % for a 100 % lamp. */
    {
        lb_target_t boot_target;
        lightbar_out_get(&boot_target);
        s_on = boot_target.on;
        s_level = boot_target.level == 0 ? s_level : boot_target.level;
        if (boot_target.mireds != 0) {
            s_mireds = boot_target.mireds;
        }
    }
    lcfg.level_control.current_level = s_level;
    lcfg.level_control.min_level = 1;
    lcfg.level_control.max_level = 254;
    /* ColorCapabilities: do NOT set by hand. color_temperature::add() ORs in
     * kColorTemperature (0x10). The old value 0x0008 was bit3 = XY, which made
     * the device claim an XY feature it has no attributes for.
     * ColorMode / EnhancedColorMode for a CT-only light are 2
     * (ColorTemperatureMireds); the esp_matter defaults are 1 (hue/sat). */
    lcfg.color_control.color_capabilities = 0;
    lcfg.color_control.color_mode = 2;
    lcfg.color_control.enhanced_color_mode = 2;
    lcfg.color_control_color_temperature.color_temperature_mireds = s_mireds;
    lcfg.color_control_color_temperature.color_temp_physical_min_mireds = LB_CT_COLD_MIREDS;
    lcfg.color_control_color_temperature.color_temp_physical_max_mireds = LB_CT_WARM_MIREDS;
    /* Power-on applies the StartUp* attribute and silently overrode our warm
     * default with the ctor default (250 mireds) - set it explicitly. */
    lcfg.color_control_color_temperature.start_up_color_temperature_mireds = s_mireds;

    endpoint_t *ep = color_temperature_light::create(node, &lcfg, 0, nullptr);
    if (ep == nullptr) {
        ESP_LOGE(TAG, "color_temperature_light endpoint create failed");
        return;
    }
    s_endpoint_id = endpoint::get_id(ep);
    {
        cluster::mode_select::config_t mcfg;
        strncpy(mcfg.description, "Operating mode", sizeof(mcfg.description) - 1);
        mcfg.current_mode = LB_MODE_NORMAL;
        mcfg.delegate = &s_modes_mgr;
        if (cluster::mode_select::create(ep, &mcfg, CLUSTER_FLAG_SERVER) == nullptr) {
            ESP_LOGE(TAG, "mode_select cluster create failed");
        }
    }
    ESP_LOGI(TAG, "Matter endpoint %u created (device 0x010C ColorTemperatureLight)",
             (unsigned)s_endpoint_id);

    /* OTA Requestor (cluster 0x0019) on the root endpoint. This is what makes a
     * Matter controller offer firmware updates: Home Assistant's Matter server
     * can push a manually uploaded .ota image with developer mode enabled, so no
     * CSA/DCL registration is needed. Requires CONFIG_ENABLE_OTA_REQUESTOR. */
    esp_err_t ota_e = esp_matter_ota_requestor_init();
    if (ota_e == ESP_OK) {
        ESP_LOGI(TAG, "OTA Requestor added to root endpoint");
    } else {
        ESP_LOGW(TAG, "OTA Requestor unavailable: %s (CONFIG_ENABLE_OTA_REQUESTOR?)",
                 esp_err_to_name(ota_e));
    }

    esp_err_t e = esp_matter::start(matter_event_cb);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_matter::start failed: %s", esp_err_to_name(e));
        return;
    }
    ESP_LOGI(TAG, "Matter stack started; commissioning is IP/on-network (no BLE); onboarding payload follows");

    chip::DeviceLayer::CommissionableDataProvider *cdp = chip::DeviceLayer::GetCommissionableDataProvider();
    if (cdp != nullptr) {
        uint16_t disc = 0;
        uint32_t passcode = 0;
        (void)cdp->GetSetupDiscriminator(disc);
        if (cdp->GetSetupPasscode(passcode) != CHIP_NO_ERROR) {
            passcode = 0; /* test provider may not expose the passcode */
        }
        ESP_LOGI(TAG, "onboarding: discriminator=%u passcode=%u  (test ids: VID=0xFFF1 PID=0x8000)",
                 (unsigned)disc, (unsigned)passcode);
    }

    char manual[16] = {0}, qr[128] = {0};
    if (lb_matter_setup_code(manual, sizeof(manual), qr, sizeof(qr)) == ESP_OK) {
        ESP_LOGI(TAG, "setup code: %s   (QR payload length %u)", manual, (unsigned)strlen(qr));
        ESP_LOGI(TAG, "setup QR: %s", qr);
    }
}

bool lb_matter_commissioned(void)
{
    return chip::Server::GetInstance().GetFabricTable().FabricCount() > 0;
}

/* Push the current local target up to the Matter data model.
 *
 * The lamp has two front ends - this web console and any Matter controller - so
 * whichever one is written must be visible from the other. Matter -> device
 * already happens in attribute_cb(); this is the reverse direction, used after a
 * web request or a sun-curve update. Only differing attributes are written, so a
 * no-op call costs nothing and cannot ping-pong with the callback. */
esp_err_t lb_matter_sync_target(void)
{
    if (s_endpoint_id == 0 || s_syncing) {
        return ESP_ERR_INVALID_STATE;
    }
    {
        /* While diagnostic drive owns the outputs the controller must keep seeing
         * the physical state, not the stored target (sun curve, web and CLI all
         * call this after lightbar_out_set). */
        lb_diag_drive_t d;
        lightbar_out_get_diag(&d);
        if (d.on) {
            lb_matter_report_diag();
            return ESP_OK;
        }
    }
    lb_target_t t = { 0 };
    lightbar_out_get(&t);
    s_syncing = true;

    esp_matter_attr_val_t val;
    bool ok = true;
    /* Publish all three every time instead of trusting our shadows: the
     * attributes are NONVOLATILE, so on boot the Matter data model can hold a
     * value restored from its own NVS that differs from the target in OUR NVS
     * (seen: DB level 1 vs target 200). When the value is already equal,
     * esp_matter's set_val() returns ESP_ERR_NOT_FINISHED and update_or_report()
     * turns that into a no-op ESP_OK - exactly what we want here. */
    val = esp_matter_bool((bool)t.on);
    {
        esp_err_t e = attribute::update(s_endpoint_id, CLUSTER_ON_OFF, ATTR_ON_OFF, &val);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "publish OnOff %d failed: %s", (int)t.on, esp_err_to_name(e));
            ok = false;
        }
    }
    if (t.level != 0) {
        /* LevelControl.CurrentLevel is a NULLABLE attribute in Matter. Writing
         * it with the plain (non-nullable) value struct fails the storage-type
         * check inside set_val() and - because attribute::update()'s result
         * used to be ignored - failed SILENTLY: the lamp followed the web page
         * while Home Assistant kept showing the old/1 minimum level. */
        val = esp_matter_nullable_uint8(t.level);
        esp_err_t e = attribute::update(s_endpoint_id, CLUSTER_LEVEL_CONTROL, ATTR_CURRENT_LEVEL, &val);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "publish CurrentLevel %u failed: %s", (unsigned)t.level, esp_err_to_name(e));
            ok = false;
        }
    }
    {
        /* NOTE: ColorTemperatureMireds is created by esp_matter from a plain
         * uint16_t (create_color_temperature_mireds(cluster, uint16_t)), so it
         * is NOT nullable - unlike CurrentLevel above. Writing it with the
         * nullable wrapper is rejected by the type check and (because the
         * result used to be ignored) left HA showing a stale colour. */
        val = esp_matter_uint16(t.mireds);
        esp_err_t e = attribute::update(s_endpoint_id, CLUSTER_COLOR_CONTROL, ATTR_COLOR_TEMP_MIREDS, &val);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "publish CT %u failed: %s", (unsigned)t.mireds, esp_err_to_name(e));
            ok = false;
        }
    }

    /* Always realign the shadows with what we just published. esp_matter's
     * set_val() returns ESP_ERR_NOT_FINISHED when the stored value is already
     * equal, and update_or_report() then SKIPS the attribute callback - so a
     * shadow that drifted (e.g. after a boot where the NONVOLATILE
     * CurrentLevel came back from NVS while our seed was still 200) would
     * stay wrong forever. The next controller write of any attribute then
     * re-applied the stale shadow: the lamp jumped from level 1 (dark) to 200
     * (79 %) all by itself. Only on success: a failed publish must not make
     * the shadow claim something the data model does not hold. */
    if (ok) {
        s_on = t.on ? true : false;
        if (t.level != 0) {
            s_level = t.level;
        }
        s_mireds = t.mireds;
    }

    s_syncing = false;
    return ok ? ESP_OK : ESP_FAIL;
}

/* Diagnostic drive changed (web / CLI / Mode Select). Publish what the lamp is
 * physically doing so the controller's light entity does not lie, and keep the
 * Mode Select CurrentMode in step. While diagnostic drive is on the real CCT
 * target is untouched; when it goes off the real target is republished. */
extern "C" void lb_matter_report_diag(void){
    if (s_endpoint_id == 0 || s_syncing) {
        return;
    }
    lb_diag_drive_t d;
    lightbar_out_get_diag(&d);
    s_syncing = true;
    esp_matter_attr_val_t val = esp_matter_uint8(d.on ? LB_MODE_DIAG : LB_MODE_NORMAL);
    attribute::update(s_endpoint_id, CLUSTER_MODE_SELECT, ATTR_CURRENT_MODE, &val);
    if (d.on) {
        bool on = (d.warm_pct > 0 || d.cold_pct > 0);
        unsigned mx = d.warm_pct > d.cold_pct ? d.warm_pct : d.cold_pct;
        uint8_t level = on ? (uint8_t)((mx * 254u + 50u) / 100u) : s_level;
        if (on && level == 0) level = 1;
        uint16_t mireds = s_mireds;
        if (on) { /* warm only -> 2700 K, cold only -> 5000 K, else by ratio */
            mireds = (uint16_t)(LB_CT_COLD_MIREDS + ((LB_CT_WARM_MIREDS - LB_CT_COLD_MIREDS) * (unsigned)d.warm_pct) / (d.warm_pct + d.cold_pct));
        }
        val = esp_matter_bool(on);
        attribute::update(s_endpoint_id, CLUSTER_ON_OFF, ATTR_ON_OFF, &val);
        val = esp_matter_nullable_uint8(level);
        attribute::update(s_endpoint_id, CLUSTER_LEVEL_CONTROL, ATTR_CURRENT_LEVEL, &val);
        val = esp_matter_uint16(mireds);   /* CT mireds is NOT nullable, see sync above */
        attribute::update(s_endpoint_id, CLUSTER_COLOR_CONTROL, ATTR_COLOR_TEMP_MIREDS, &val);
        s_syncing = false;
        /* shadows deliberately NOT updated: s_on/s_level/s_mireds stay = real target */
    } else {
        s_syncing = false;
        lb_matter_sync_target();
    }
}

/* CHIP APIs must run on the Matter task. Calling ConnectWiFiNetwork() straight * from the HTTP task trips "Chip stack locking error" and reboots the chip, which
 * is why provisioning used to die halfway with the browser left waiting on
 * "sending to device". Both helpers below only queue the work. */
enum wifi_action_t {
    WIFI_ACT_CONNECT,
    WIFI_ACT_FORGET,
    WIFI_ACT_PAUSE,
    WIFI_ACT_FACTORY_RESET,
};

struct wifi_job_t {
    char ssid[33];
    char pass[65];
    wifi_action_t action;
};

static void wifi_job_run(intptr_t arg)
{
    wifi_job_t *j = reinterpret_cast<wifi_job_t *>(arg);
    if (j == nullptr) {
        return;
    }
    switch (j->action) {
    case WIFI_ACT_FORGET: {
        CHIP_ERROR err = chip::DeviceLayer::Internal::ESP32Utils::ClearWiFiStationProvision();
        if (err != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "ClearWiFiStationProvision: %" CHIP_ERROR_FORMAT, err.Format());
        } else {
            ESP_LOGW(TAG, "wifi provision cleared");
        }
        break;
    }
    case WIFI_ACT_FACTORY_RESET: {
        /* Erases the esp_matter data-model namespace, then CHIP's own factory
         * reset: fabrics + NOCs + Wi-Fi station provision gone, chip restarts. */
        ESP_LOGW(TAG, "FACTORY RESET: erasing fabrics + Wi-Fi provision, restarting");
        evlog("matter", "factory_reset executing");
        esp_err_t e = esp_matter::factory_reset();
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_matter::factory_reset: %s", esp_err_to_name(e));
        }
        break;
    }
    case WIFI_ACT_PAUSE: {
        /* A failed join leaves ConnectivityManager retrying the network every
         * 100 ms forever, which floods the log, starves the HTTP server and makes
         * every scan fail with "STA is connecting". Park the station until the
         * user submits new credentials. */
        CHIP_ERROR err = chip::DeviceLayer::ConnectivityMgr().SetWiFiStationMode(
            chip::DeviceLayer::ConnectivityManager::kWiFiStationMode_Disabled);
        if (err != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "pause station: %" CHIP_ERROR_FORMAT, err.Format());
        } else {
            ESP_LOGW(TAG, "wifi station parked (stopped retrying)");
        }
        break;
    }
    default: {
        auto &drv = chip::DeviceLayer::NetworkCommissioning::ESPWiFiDriver::GetInstance();
        CHIP_ERROR err = drv.ConnectWiFiNetwork(j->ssid, static_cast<uint8_t>(strlen(j->ssid)), j->pass,
                                                static_cast<uint8_t>(strlen(j->pass)));
        if (err != CHIP_NO_ERROR) {
            ESP_LOGE(TAG, "ConnectWiFiNetwork: %" CHIP_ERROR_FORMAT, err.Format());
        } else {
            ESP_LOGW(TAG, "wifi join started for \"%s\" (password %s)", j->ssid,
                     j->pass[0] ? "supplied" : "EMPTY");
        }
        break;
    }
    }
    free(j);
}

static esp_err_t schedule_wifi_job(wifi_job_t *j)
{
    CHIP_ERROR err = chip::DeviceLayer::PlatformMgr().ScheduleWork(wifi_job_run, reinterpret_cast<intptr_t>(j));
    if (err != CHIP_NO_ERROR) {
        free(j);
        ESP_LOGE(TAG, "ScheduleWork failed: %" CHIP_ERROR_FORMAT, err.Format());
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t lb_matter_wifi_station_pause(void)
{
    wifi_job_t *j = reinterpret_cast<wifi_job_t *>(calloc(1, sizeof(wifi_job_t)));
    if (j == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    j->action = WIFI_ACT_PAUSE;
    return schedule_wifi_job(j);
}

esp_err_t lb_matter_factory_reset(void)
{
    wifi_job_t *j = reinterpret_cast<wifi_job_t *>(calloc(1, sizeof(wifi_job_t)));
    if (j == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    j->action = WIFI_ACT_FACTORY_RESET;
    return schedule_wifi_job(j);
}

esp_err_t lb_matter_wifi_forget(void)
{
    wifi_job_t *j = reinterpret_cast<wifi_job_t *>(calloc(1, sizeof(wifi_job_t)));
    if (j == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    j->action = WIFI_ACT_FORGET;
    return schedule_wifi_job(j);
}

esp_err_t lb_matter_wifi_connect(const char *ssid, const char *password)
{
    if (ssid == nullptr || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_job_t *j = reinterpret_cast<wifi_job_t *>(calloc(1, sizeof(wifi_job_t)));
    if (j == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    j->action = WIFI_ACT_CONNECT;
    snprintf(j->ssid, sizeof(j->ssid), "%s", ssid);
    snprintf(j->pass, sizeof(j->pass), "%s", (password != nullptr) ? password : "");
    return schedule_wifi_job(j);
}

esp_err_t lb_matter_setup_code(char *manual, size_t manual_len, char *qr, size_t qr_len)
{
    chip::DeviceLayer::CommissionableDataProvider *cdp = chip::DeviceLayer::GetCommissionableDataProvider();
    if (cdp == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t disc = 0;
    uint32_t passcode = 0;
    if (cdp->GetSetupDiscriminator(disc) != CHIP_NO_ERROR) {
        return ESP_FAIL;
    }
    if (cdp->GetSetupPasscode(passcode) != CHIP_NO_ERROR || passcode == 0) {
        return ESP_FAIL;
    }

    chip::SetupPayload payload;
    payload.version = 0;
    payload.vendorID = 0xFFF1;
    payload.productID = 0x8000;
    payload.commissioningFlow = chip::CommissioningFlow::kStandard;
    /* Rendezvous capability as advertised in the QR/manual code: this device
     * is commissioned over IP (mDNS _matterc._udp) only. Bluetooth is not
     * even compiled in (CONFIG_BT_ENABLED is off) and our SoftAP is a plain
     * web provisioning portal, not Matter SoftAP - claiming BLE would only
     * make commissioners run a discovery that cannot possibly work first.
     * kOnNetwork is the truth: it is exactly the path HA has used twice. */
    payload.rendezvousInformation.SetValue(chip::RendezvousInformationFlags(chip::RendezvousInformationFlag::kOnNetwork));
    payload.discriminator.SetLongValue(disc);
    payload.setUpPINCode = passcode;

    if (manual != nullptr && manual_len > 0) {
        std::string out;
        chip::ManualSetupPayloadGenerator gen(payload);
        if (gen.payloadDecimalStringRepresentation(out) != CHIP_NO_ERROR) {
            return ESP_FAIL;
        }
        snprintf(manual, manual_len, "%s", out.c_str());
    }
    if (qr != nullptr && qr_len > 0) {
        std::string out;
        chip::QRCodeSetupPayloadGenerator gen(payload);
        if (gen.payloadBase38Representation(out) != CHIP_NO_ERROR) {
            return ESP_FAIL;
        }
        snprintf(qr, qr_len, "%s", out.c_str());
    }
    return ESP_OK;
}

/* ---------------------------------------------------------------------------
 * Multi-admin: open a commissioning window with a FRESH random passcode, so a
 * second ecosystem (Apple Home, Google, another HA) can be added without
 * exposing the device's permanent setup code.
 *
 * Who generates the code: whoever asks. When Home Assistant starts this flow
 * it generates the passcode itself and sends only a SPAKE2+ verifier; here the
 * device does the same job locally (random passcode + discriminator + salt,
 * PBKDF2 -> verifier) and shows the resulting manual code and QR on its page.
 *
 * Only one window can be open at a time (Matter spec). If another ecosystem
 * already opened one, this returns ESP_ERR_INVALID_STATE and the UI must tell
 * the user to use the code shown by THAT ecosystem.
 * ------------------------------------------------------------------------- */
static char s_pair_manual[16];
static char s_pair_qr[160];
static uint32_t s_pair_deadline_s;
static bool s_pair_ours;

static esp_err_t build_payload(uint32_t passcode, uint16_t disc, char *manual, size_t manual_len, char *qr,
                               size_t qr_len)
{
    chip::SetupPayload payload;
    payload.version = 0;
    payload.vendorID = 0xFFF1;
    payload.productID = 0x8000;
    payload.commissioningFlow = chip::CommissioningFlow::kStandard;
    payload.rendezvousInformation.SetValue(chip::RendezvousInformationFlags(chip::RendezvousInformationFlag::kOnNetwork));
    payload.discriminator.SetLongValue(disc);
    payload.setUpPINCode = passcode;

    if (manual != nullptr && manual_len > 0) {
        std::string out;
        chip::ManualSetupPayloadGenerator gen(payload);
        if (gen.payloadDecimalStringRepresentation(out) != CHIP_NO_ERROR) {
            return ESP_FAIL;
        }
        snprintf(manual, manual_len, "%s", out.c_str());
    }
    if (qr != nullptr && qr_len > 0) {
        std::string out;
        chip::QRCodeSetupPayloadGenerator gen(payload);
        if (gen.payloadBase38Representation(out) != CHIP_NO_ERROR) {
            return ESP_FAIL;
        }
        snprintf(qr, qr_len, "%s", out.c_str());
    }
    return ESP_OK;
}

extern "C" esp_err_t lb_matter_open_pairing_window(uint16_t seconds, char *manual, size_t manual_len, char *qr,
                                                  size_t qr_len, uint32_t *remaining_s)
{
    if (s_endpoint_id == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Called from the HTTP task: every CHIP-server call below needs the stack
     * lock, otherwise the CHIP task and the web task race and the device
     * panics (seen as reset_reason=4 on the first attempt). */
    esp_matter::lock::ScopedChipStackLock stack_lock(portMAX_DELAY);

    auto & server = chip::Server::GetInstance();
    auto & mgr    = server.GetCommissioningWindowManager();
    if (mgr.IsCommissioningWindowOpen()) {
        return ESP_ERR_INVALID_STATE; /* busy: opened by another ecosystem */
    }

    const chip::FabricInfo * fabric = nullptr;
    auto & fabrics = server.GetFabricTable();
    for (auto it = fabrics.begin(); it != fabrics.end(); ++it) {
        fabric = &(*it);
        break;
    }
    if (fabric == nullptr) {
        return ESP_ERR_INVALID_STATE; /* not commissioned yet: setup code is the way in */
    }

    /* 27-bit passcode inside the valid range, 12-bit discriminator, 16-byte salt. */
    uint32_t rnd      = chip::Crypto::GetRandU32();
    uint32_t passcode = 1u + (rnd % 99999997u);
    if (passcode == 0 || passcode > 99999998u) {
        passcode = 20202021u;
    }
    uint16_t disc = (uint16_t)(chip::Crypto::GetRandU32() & 0x0FFFu);
    uint8_t salt[16];
    for (size_t i = 0; i < sizeof(salt); i += 4) {
        uint32_t r = esp_random();               /* hardware TRNG */
        memcpy(salt + i, &r, sizeof(r));
    }

    const uint32_t iterations = 2000; /* spec range 1000..100000 */
    chip::Crypto::Spake2pVerifier verifier;
    if (verifier.Generate(iterations, chip::ByteSpan(salt, sizeof(salt)), passcode) != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "verifier generate failed");
        return ESP_FAIL;
    }

    CHIP_ERROR err = mgr.OpenEnhancedCommissioningWindow(chip::System::Clock::Seconds32(seconds), disc, verifier,
                                                         iterations, chip::ByteSpan(salt, sizeof(salt)),
                                                         fabric->GetFabricIndex(), fabric->GetVendorId());
    if (err != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "open commissioning window failed: %" CHIP_ERROR_FORMAT, err.Format());
        return ESP_FAIL;
    }

    if (build_payload(passcode, disc, manual, manual_len, qr, qr_len) != ESP_OK) {
        return ESP_FAIL;
    }
    snprintf(s_pair_manual, sizeof(s_pair_manual), "%s", manual != nullptr ? manual : "");
    snprintf(s_pair_qr, sizeof(s_pair_qr), "%s", qr != nullptr ? qr : "");
    s_pair_deadline_s = (uint32_t)(esp_timer_get_time() / 1000000) + seconds;
    s_pair_ours       = true;
    if (remaining_s != nullptr) {
        *remaining_s = seconds;
    }
    ESP_LOGW(TAG, "pairing window open %us, temp manual code %s", (unsigned)seconds, s_pair_manual);
    evlog("matter", "pairing window open %us (temp code)", (unsigned)seconds);
    return ESP_OK;
}

/* 1 = open. ours tells whether WE opened it (and therefore know the code). */
extern "C" int lb_matter_pairing_state(uint32_t *remaining_s, int *ours)
{
    esp_matter::lock::ScopedChipStackLock stack_lock(portMAX_DELAY);
    auto & mgr   = chip::Server::GetInstance().GetCommissioningWindowManager();
    bool open    = mgr.IsCommissioningWindowOpen();
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
    if (ours != nullptr) {
        *ours = 0;
    }
    if (!open) {
        s_pair_ours = false;
        if (remaining_s != nullptr) {
            *remaining_s = 0;
        }
        return 0;
    }
    if (remaining_s != nullptr) {
        *remaining_s = (s_pair_ours && s_pair_deadline_s > now) ? (s_pair_deadline_s - now) : 0;
    }
    if (ours != nullptr) {
        *ours = s_pair_ours ? 1 : 0;
    }
    return 1;
}

extern "C" esp_err_t lb_matter_close_pairing_window(void)
{
    {
        esp_matter::lock::ScopedChipStackLock stack_lock(portMAX_DELAY);
        chip::Server::GetInstance().GetCommissioningWindowManager().CloseCommissioningWindow();
    }
    s_pair_ours = false;
    return ESP_OK;
}

/* The temporary payload ("" when no window of ours is open). */
extern "C" const char *lb_matter_pairing_qr(void)
{
    return s_pair_ours ? s_pair_qr : "";
}

extern "C" const char *lb_matter_pairing_manual(void)
{
    return s_pair_ours ? s_pair_manual : "";
}

/* Diagnostics only: report what the Matter data model holds right now. */
extern "C" void lb_matter_get_shadow(bool *on, uint8_t *level, uint16_t *mireds)
{
    if (on != nullptr) {
        *on = s_on;
    }
    if (level != nullptr) {
        *level = s_level;
    }
    if (mireds != nullptr) {
        *mireds = s_mireds;
    }
}

/* Diagnostics only: read the value actually stored in the Matter data model
 * (what a controller subscription would report), independent of our shadows. */
extern "C" void lb_matter_get_model(bool *on, uint8_t *level, uint16_t *mireds)
{
    if (s_endpoint_id == 0) {
        return;
    }
    esp_matter_attr_val_t val;
    if (on != nullptr && attribute::get_val(s_endpoint_id, CLUSTER_ON_OFF, ATTR_ON_OFF, &val) == ESP_OK &&
        val.type == ESP_MATTER_VAL_TYPE_BOOLEAN) {
        *on = val.val.b;
    }
    if (level != nullptr &&
        attribute::get_val(s_endpoint_id, CLUSTER_LEVEL_CONTROL, ATTR_CURRENT_LEVEL, &val) == ESP_OK &&
        (val.type == ESP_MATTER_VAL_TYPE_UINT8 || val.type == ESP_MATTER_VAL_TYPE_NULLABLE_UINT8)) {
        *level = val.val.u8;
    }
    if (mireds != nullptr &&
        attribute::get_val(s_endpoint_id, CLUSTER_COLOR_CONTROL, ATTR_COLOR_TEMP_MIREDS, &val) == ESP_OK &&
        (val.type == ESP_MATTER_VAL_TYPE_UINT16 || val.type == ESP_MATTER_VAL_TYPE_NULLABLE_UINT16)) {
        *mireds = val.val.u16;
    }
}

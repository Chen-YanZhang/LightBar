// @file chip_project_config.h
// Role: Matter Basic Information strings + commissionable mDNS identity (nn/dt).
// VendorName/ProductName are shown by controllers; VID/PID remain test values.
// See docs/ARCHITECTURE.md 5.1 and docs/CODE_MAP.md.

/* chip_project_config.h - Matter Basic Information strings for this device.
 *
 * Pulled in by connectedhomeip through CHIP_PROJECT_CONFIG_INCLUDE
 * (CONFIG_CHIP_PROJECT_CONFIG in sdkconfig points here), BEFORE
 * platform/CHIPDeviceConfig.h applies its "TEST_VENDOR"/"TEST_PRODUCT" defaults.
 * This is what Home Assistant shows on the device page.
 *
 * VendorID/ProductID stay at the test values 0xFFF1/0x8000: real IDs need a CSA
 * membership and a certified DAC; the test IDs work in HA developer mode. The
 * software version string comes from the app descriptor (version.txt).
 * Max lengths (BasicInformation cluster): VendorName 32, ProductName 32,
 * HardwareVersionString 64. */
#pragma once

#define CHIP_DEVICE_CONFIG_DEVICE_VENDOR_NAME                     "Yanzhanc"
#define CHIP_DEVICE_CONFIG_DEVICE_PRODUCT_NAME                    "LightBar with SunLike LED"
#define CHIP_DEVICE_CONFIG_DEFAULT_DEVICE_HARDWARE_VERSION_STRING "Engineering Sample"

/* Self-identification in the *commissionable* mDNS advertisement
 * (_matterc._udp) - both TXT fields default to off in CHIPDeviceConfig.h,
 * so before this the device advertised as nameless anonymous.
 *   nn = node name shown in every commissioner's device list while the
 *        pairing window is open (max 32 chars, gate:
 *        CHIP_DEVICE_CONFIG_ENABLE_COMMISSIONABLE_DEVICE_NAME - the only
 *        route, no Kconfig exists for these two macros).
 *   dt = device type id - the gate macros live in ESP32/CHIPDevicePlatformConfig.h
 *        forwarded from Kconfig, so set them in sdkconfig.defaults instead
 *        of here: CONFIG_ENABLE_COMMISSIONABLE_DEVICE_TYPE=y +
 *        CONFIG_DEVICE_TYPE=268 (0x010C Color Temperature Light = exactly
 *        the endpoint descriptor type; a mismatch would pre-show the wrong
 *        icon in commissioner UIs, worse than nothing). */
#define CHIP_DEVICE_CONFIG_ENABLE_COMMISSIONABLE_DEVICE_NAME 1
#define CHIP_DEVICE_CONFIG_DEVICE_NAME                        "LightBar with SunLike LED"

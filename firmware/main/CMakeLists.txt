# LightBar main application component.
# SRCS: all app-level .c/.cpp files (boot, output/safety, Matter, web, provisioning,
#       OTA, status LED, QR, event log). Add new source files here!
# REQUIRES: internal components + IDF components used by the app; `mdns` is
#       required because wifi_prov.c calls the IDF mDNS API directly.
# EMBED_TXTFILES: the three web assets are compiled into the firmware and served
#       by web_ui.c; changing them rebuilds this component (watch flash size).
# See docs/CODE_MAP.md and docs/ARCHITECTURE.md.
idf_component_register(SRCS "app_main.c" "tps_bus.c" "tps_selftest.c" "safety_sm.c"
                                                "lightbar_out.c" "rgb_status.c" "solar_policy.c" "lb_ota.c"
                                                "wifi_prov.c" "web_ui.c" "evlog.c" "qr_svg.c" "app_matter.cpp"
                       INCLUDE_DIRS "."
                       REQUIRES tps92390 lightbar_mix sht41 ws2812 lb_solar lb_time esp_driver_gpio esp_driver_i2c
                                spi_flash nvs_flash app_update esp_http_client esp_http_server esp_wifi esp_netif
                                mdns
                       EMBED_TXTFILES "web/index.html" "web/style.css" "web/app.js")

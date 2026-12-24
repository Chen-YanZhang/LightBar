# LightBar component: SHT4x temperature/humidity driver (SHT40 fitted at 0x44).
idf_component_register(SRCS "sht41.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c esp_common)

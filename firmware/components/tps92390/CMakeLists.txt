# LightBar component: TPS92390 register driver (I2C, TI SNVSBY7).
idf_component_register(SRCS "tps92390.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_i2c esp_common)

# LightBar component: SNTP / timezone / solar-time helpers.
idf_component_register(SRCS "lb_time.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_netif esp_common)

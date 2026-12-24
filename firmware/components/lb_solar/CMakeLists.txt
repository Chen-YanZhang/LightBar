# LightBar component: pure-math sun position / CCT curve (no hardware).
idf_component_register(SRCS "lb_solar.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lightbar_mix esp_common)

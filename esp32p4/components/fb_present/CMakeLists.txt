idf_component_register(
    SRCS "fb_present.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_lcd
    PRIV_REQUIRES esp_driver_ppa esp_driver_dma esp_timer esp_mm
)

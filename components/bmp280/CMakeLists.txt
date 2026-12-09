idf_component_register(
    SRCS "bmp280.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common esp_driver_i2c driver
    PRIV_REQUIRES esp_timer log
)
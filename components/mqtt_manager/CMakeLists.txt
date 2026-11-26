idf_component_register(
    SRCS "mqtt_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common esp_event esp_netif
    PRIV_REQUIRES mqtt
)
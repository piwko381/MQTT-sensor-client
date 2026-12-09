#pragma once
#include "esp_err.h"
#include <stdbool.h>


typedef struct {
    const char *broker_uri;
    const char *username;
    const char *password;
} mqtt_manager_config_t;

esp_err_t mqtt_manager_init(const mqtt_manager_config_t *config);
esp_err_t mqtt_manager_start(void);
esp_err_t mqtt_manager_stop(void);
bool mqtt_manager_is_connected(void);

int mqtt_manager_publish(
    const char *topic,
    const char *data,
    size_t len,
    int qos,
    int retain
);

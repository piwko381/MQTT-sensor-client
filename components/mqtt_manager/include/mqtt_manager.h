#pragma once
#include "esp_err.h"
#include <stddef.h>
#include <stdbool.h>


typedef void (*mqtt_manager_msg_cb_t)(
    const char *topic,
    int topic_len,
    const char *data,
    int data_len,
    void *user_ctx
);

typedef struct {
    const char *broker_uri;
    const char *username;
    const char *password;
    const char *availability_topic;
    const char *subscribe_topic;
    int subscribe_qos;
    mqtt_manager_msg_cb_t on_message;
    void *user_ctx;
} mqtt_manager_config_t;


esp_err_t mqtt_manager_init(const mqtt_manager_config_t *config);
esp_err_t mqtt_manager_start(void);
esp_err_t mqtt_manager_stop(void);
bool mqtt_manager_is_connected(void);

int mqtt_manager_subscribe(const char *topic, int qos);

int mqtt_manager_publish(
    const char *topic,
    const char *data,
    size_t len,
    int qos,
    int retain
);

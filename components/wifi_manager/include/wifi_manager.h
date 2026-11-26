#pragma once
#include "esp_err.h"
#include "freertos/FreeRTOS.h"


// TODO:
// typedef struct {
//     const char *ssid;
//     const char *password;
//     int max_retries; // 0 = retry forever
// } wifi_manager_config_t;
//                         const wifi_manager_config_t *config
esp_err_t wifi_manager_init();

esp_err_t wifi_ready_timout(TickType_t ticks);

bool wifi_manager_is_connected(void);
#include "wifi_manager.h"
#include "mqtt_manager.h"

#include "esp_log.h"
#include "nvs_flash.h"  
#include "esp_netif.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"


static const char *TAG = "MAIN";


static void on_ip_event(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
){
    if(event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP){
        ESP_LOGI(TAG, "Network up -> starting MQTT");
        mqtt_manager_start();
    } else if(event_base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP){
        ESP_LOGI(TAG, "Network lost -> stopping MQTT");
        mqtt_manager_stop();
    }
}


void app_main() {
    esp_err_t err = nvs_flash_init();
    if(err == ESP_ERR_NVS_NO_FREE_PAGES ||
    err == ESP_ERR_NVS_NEW_VERSION_FOUND){
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());

    ESP_ERROR_CHECK(esp_event_loop_create_default());


    mqtt_manager_config_t mqtt_config = {
        .broker_uri = "mqtt://192.168.34.16:1883",
    };

    ESP_ERROR_CHECK(mqtt_manager_init(&mqtt_config));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &on_ip_event, NULL, NULL
    ));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_LOST_IP, &on_ip_event, NULL, NULL
    ));

    ESP_ERROR_CHECK(wifi_manager_init());

    int counter = 0;
    while(1){
        vTaskDelay(pdMS_TO_TICKS(2000));
        if(mqtt_manager_is_connected()){
            char payload[64];
            int len = snprintf(
                payload,
                sizeof(payload),
                "{\"uptime_tick\":%d}",
                ++counter
            );
            mqtt_manager_publish(
                "kitchen/sensor",
                payload,
                (size_t)len,
                1,
                0
            );
        }
    }
}
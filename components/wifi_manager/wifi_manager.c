#include "wifi_manager.h"

#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"


#define WIFI_CONNECTED_BIT BIT0


static const char *TAG = "WIFI Manager";
static EventGroupHandle_t wifi_ready_event_group;


static void wifi_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
){
    if(event_base == WIFI_EVENT){
        
        switch(event_id){

            case WIFI_EVENT_STA_START:
                ESP_LOGI(TAG, "Wi-Fi started");
                esp_wifi_connect();
                break;

            case WIFI_EVENT_STA_CONNECTED:
                ESP_LOGI(TAG, "Connected to AP");
                break;

            case WIFI_EVENT_STA_DISCONNECTED:
                ESP_LOGI(TAG, "Disconnected");
                esp_wifi_connect();
                break;

            default:
                break;

        }
    }
}


static void ip_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
){
    if(event_base == IP_EVENT &&
        event_id == IP_EVENT_STA_GOT_IP){

        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        
        xEventGroupSetBits(wifi_ready_event_group, WIFI_CONNECTED_BIT);

        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
    }
    
}

esp_err_t wifi_manager_init(void){
    wifi_ready_event_group = xEventGroupCreate();

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t wifi_init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init_config));

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            WIFI_EVENT,
            ESP_EVENT_ANY_ID,
            &wifi_event_handler,
            NULL
        )
    );

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            IP_EVENT,
            IP_EVENT_STA_GOT_IP,
            &ip_event_handler,
            NULL
        )
    );

    ESP_LOGI(TAG, "SSID is: %s", WIFI_SSID);
    ESP_LOGI(TAG, "Password is: %s", WIFI_PASSWORD);
    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASSWORD,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    ESP_ERROR_CHECK(
        esp_wifi_set_config(
            WIFI_IF_STA,
            &wifi_config
        )
    );

    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Wi-Fi initialization complete");
    
    return ESP_OK;
}


esp_err_t wifi_ready_timout(TickType_t ticks){
    EventBits_t bits = xEventGroupWaitBits(
        wifi_ready_event_group,
        WIFI_CONNECTED_BIT,
        pdFALSE,
        pdTRUE,
        ticks
    );
    return (bits & WIFI_CONNECTED_BIT) ? ESP_OK : ESP_ERR_TIMEOUT;
}

bool wifi_manager_is_connected(void){
    if(!wifi_ready_event_group) return false;
    EventBits_t bits = xEventGroupGetBits(wifi_ready_event_group);
    return bits & WIFI_CONNECTED_BIT;
}
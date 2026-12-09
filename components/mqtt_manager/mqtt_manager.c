#include "mqtt_manager.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"


static const char *TAG = "MQTT Manager";

static SemaphoreHandle_t s_lock = NULL;
static esp_mqtt_client_handle_t s_client = NULL;
static char *s_broker_uri = NULL;
static char *s_username = NULL;
static char *s_password = NULL;
static bool s_initialized = false;
static bool s_started = false;
static bool s_connected = false;


static void free_credentials_locked(void)
{
    free(s_broker_uri);
    s_broker_uri = NULL;

    free(s_username);
    s_username = NULL;

    free(s_password);
    s_password = NULL;
}

static char *dup_non_empty(const char *str)
{
    if (!str || str[0] == '\0') {
        return NULL;
    }
    return strdup(str);
}


static void mqtt_event_handler(
    void *handler_args,
    esp_event_base_t base,
    int32_t event_id,
    void *event_data
){
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t) event_data;

    switch((esp_mqtt_event_id_t) event_id){

        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "Connected to broker");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = true;
            xSemaphoreGive(s_lock);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from broker");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = false;
            xSemaphoreGive(s_lock);
            break;

        case MQTT_EVENT_SUBSCRIBED:
            ESP_LOGI(TAG, "Subscription asknowledged");
            break;

        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "Message published and acknowledged");
            break;

         case MQTT_EVENT_DATA:
            ESP_LOGI(TAG, "MQTT_EVENT_DATA");
            printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);
            printf("DATA=%.*s\r\n", event->data_len, event->data);
            break;
        
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT error");
            break;
        
        default:
            ESP_LOGI(TAG, "Other MQTT event: %ld",
                (long)event_id);
            break;

    } 
}


esp_err_t mqtt_manager_init(const mqtt_manager_config_t *config){
    
    if(!config || !config->broker_uri || config->broker_uri[0] == '\0'){
        return ESP_ERR_INVALID_ARG;
    }

    if(!s_lock){
        s_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(
            s_lock != NULL,
            ESP_ERR_NO_MEM,
            TAG,
            "Failed to create mutex"
        );
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if(s_initialized){
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    free_credentials_locked();

    s_broker_uri = strdup(config->broker_uri);
    if(!s_broker_uri){
        free_credentials_locked();
        xSemaphoreGive(s_lock);
        return ESP_ERR_NO_MEM;
    }

    if(config->username && config->username[0] != '\0'){
        s_username = dup_non_empty(config->username);
        if(!s_username){
            free_credentials_locked();
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
    }

    if(config->password && config->password[0] != '\0'){
        s_password = dup_non_empty(config->password);
        if(!s_password){
            free_credentials_locked();
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
    }

    s_initialized = true;
    xSemaphoreGive(s_lock);
    return ESP_OK;
}


esp_err_t mqtt_manager_start(void){
    
    if(!s_lock){
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if(!s_initialized){
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }

    if(s_started && s_client != NULL){
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    esp_mqtt_client_config_t mqtt_config = {
        .broker.address.uri = s_broker_uri,
        .credentials.username = s_username,
        .credentials.authentication.password = s_password,
    };

    s_client = esp_mqtt_client_init(&mqtt_config);
    if(!s_client){
        xSemaphoreGive(s_lock);
        return ESP_FAIL;
    }

    esp_err_t err = esp_mqtt_client_register_event(
        s_client,
        ESP_EVENT_ANY_ID,
        mqtt_event_handler,
        NULL
    );
    if(err == ESP_OK){
        err = esp_mqtt_client_start(s_client);
    }

    if(err == ESP_OK){
        s_started = true;
        ESP_LOGI(TAG, "MQTT client started (%s)", s_broker_uri);
    } else {
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        s_started = false;
        s_connected = false;
    }

    xSemaphoreGive(s_lock);
    return err;
}


esp_err_t mqtt_manager_stop(void){

    if(!s_lock){
        return ESP_OK;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if(!s_started || s_client == NULL){
        s_started = false;
        s_connected = false;
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    esp_mqtt_client_stop(s_client);
    esp_mqtt_client_destroy(s_client);
    s_client = NULL;
    s_started = false;
    s_connected = false;
    ESP_LOGI(TAG, "MQTT client stopped");

    xSemaphoreGive(s_lock);
    return ESP_OK;
}


bool mqtt_manager_is_connected(void){

    bool connected = false;
    if(s_lock){
        xSemaphoreTake(s_lock, portMAX_DELAY);
        connected = s_connected;
        xSemaphoreGive(s_lock);
    }
    return connected;
}


int mqtt_manager_publish(
    const char *topic,
    const char *data,
    size_t len,
    int qos,
    int retain
){
    if(!topic || !data || !s_lock){
        return -1;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if(!s_started || !s_connected || s_client == NULL){
        xSemaphoreGive(s_lock);
        return -1;
    }
    int msg_id = esp_mqtt_client_publish(
        s_client,
        topic, 
        data,
        (int)len,
        qos,
        retain
    );
    xSemaphoreGive(s_lock);
    return msg_id;
}
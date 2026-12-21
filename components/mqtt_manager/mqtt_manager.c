#include "mqtt_manager.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>


static const char *TAG = "MQTT Manager";

static SemaphoreHandle_t s_lock = NULL;
static esp_mqtt_client_handle_t s_client = NULL;
static char *s_broker_uri = NULL;
static char *s_username = NULL;
static char *s_password = NULL;
static char *s_availability_topic = NULL;
static char *s_subscribe_topic = NULL;
static int s_subscribe_qos = 1;
static mqtt_manager_msg_cb_t s_on_message = NULL;
static void *s_user_ctx = NULL;
static bool s_initialized = false;
static bool s_started = false;
static bool s_connected = false;


typedef struct publish_status_subscription {
    char *topic;
    char *enabled_topic;
    char *status_topic;
    bool publish_enabled;
    bool enabled_subscribed;
    struct publish_status_subscription *next;
} publish_status_subscription_t;

static publish_status_subscription_t *s_publish_status_subscriptions = NULL;


static publish_status_subscription_t *find_publish_status_locked(const char *topic)
{
    for (publish_status_subscription_t *item = s_publish_status_subscriptions;
         item != NULL;
         item = item->next) {
        if (strcmp(item->topic, topic) == 0) {
            return item;
        }
    }
    return NULL;
}


static publish_status_subscription_t *find_enabled_topic_locked(
    const char *enabled_topic,
    int enabled_topic_len
)
{
    for (publish_status_subscription_t *item = s_publish_status_subscriptions;
         item != NULL;
         item = item->next) {
        if ((int)strlen(item->enabled_topic) == enabled_topic_len &&
            memcmp(item->enabled_topic, enabled_topic, (size_t)enabled_topic_len) == 0) {
            return item;
        }
    }
    return NULL;
}


static publish_status_subscription_t *ensure_publish_status_locked(
    const char *topic,
    esp_mqtt_client_handle_t client,
    int qos
)
{
    publish_status_subscription_t *item = find_publish_status_locked(topic);
    if (item) {
        if (!item->enabled_subscribed) {
            int msg_id = esp_mqtt_client_subscribe(
                client,
                item->enabled_topic,
                qos
            );
            item->enabled_subscribed = msg_id >= 0;
            if (msg_id < 0) {
                ESP_LOGE(TAG, "Failed to subscribe to %s", item->enabled_topic);
            }
        }
        return item;
    }

    size_t topic_len = strlen(topic);
    if (topic_len > SIZE_MAX - 9) {
        return NULL;
    }

    size_t status_topic_len = topic_len + 7;
    if (!s_availability_topic ||
        strlen(s_availability_topic) != status_topic_len ||
        memcmp(s_availability_topic, topic, topic_len) != 0 ||
        strcmp(s_availability_topic + topic_len, "/status") != 0) {
        ESP_LOGE(TAG, "Configure availability topic as %s/status", topic);
        return NULL;
    }

    item = calloc(1, sizeof(*item));
    if (!item) {
        return NULL;
    }

    item->topic = strdup(topic);
    item->status_topic = malloc(topic_len + 8);
    item->enabled_topic = malloc(topic_len + 9);
    if (!item->topic || !item->status_topic || !item->enabled_topic) {
        free(item->topic);
        free(item->status_topic);
        free(item->enabled_topic);
        free(item);
        return NULL;
    }

    memcpy(item->status_topic, topic, topic_len);
    memcpy(item->status_topic + topic_len, "/status", 8);
    memcpy(item->enabled_topic, topic, topic_len);
    memcpy(item->enabled_topic + topic_len, "/enabled", 9);

    item->publish_enabled = true;
    item->enabled_subscribed = false;
    item->next = s_publish_status_subscriptions;
    s_publish_status_subscriptions = item;

    int msg_id = esp_mqtt_client_subscribe(client, item->enabled_topic, qos);
    item->enabled_subscribed = msg_id >= 0;
    if (msg_id < 0) {
        ESP_LOGE(TAG, "Failed to subscribe to %s", item->enabled_topic);
    } else {
        ESP_LOGI(TAG, "Subscribed to publish control topic %s", item->enabled_topic);
    }

    int status_msg_id = esp_mqtt_client_publish(
        client,
        item->status_topic,
        item->publish_enabled ? "1" : "0",
        1,
        1,
        1
    );
    if (status_msg_id < 0) {
        ESP_LOGE(TAG, "Failed to publish status to %s", item->status_topic);
    }
    return item;
}


static int parse_enabled_status(const char *data, int data_len)
{
    int start = 0;
    int end = data_len;

    while (start < end && isspace((unsigned char)data[start])) {
        start++;
    }
    while (end > start && isspace((unsigned char)data[end - 1])) {
        end--;
    }

    int value_len = end - start;
    if (value_len == 1 && data[start] == '1') {
        return 1;
    }
    if (value_len == 1 && data[start] == '0') {
        return 0;
    }
    return -1;
}

static void free_config_strings_locked(void)
{
    free(s_broker_uri);
    s_broker_uri = NULL;

    free(s_username);
    s_username = NULL;

    free(s_password);
    s_password = NULL;

    free(s_availability_topic);
    s_availability_topic = NULL;

    free(s_subscribe_topic);
    s_subscribe_topic = NULL;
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
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t) event_data;

    switch((esp_mqtt_event_id_t) event_id){

        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "Connected to broker");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = true;
            const char *topic = s_subscribe_topic;
            int qos = s_subscribe_qos;
            esp_mqtt_client_handle_t client = event->client;

            if (topic && topic[0] != '\0') {
                int msg_id = esp_mqtt_client_subscribe(client, topic, qos);
                if (msg_id < 0) {
                    ESP_LOGE(TAG, "Failed to subscribe to %s", topic);
                } else {
                    ESP_LOGI(TAG, "Subscribed to %s (qos=%d, msg_id=%d)", topic, qos, msg_id);
                }
            }

            for (publish_status_subscription_t *item = s_publish_status_subscriptions;
                 item != NULL;
                 item = item->next) {
                int msg_id = esp_mqtt_client_subscribe(
                    client,
                    item->enabled_topic,
                    qos
                );
                item->enabled_subscribed = msg_id >= 0;
                if (msg_id < 0) {
                    ESP_LOGE(TAG, "Failed to subscribe to %s", item->enabled_topic);
                }
                int status_msg_id = esp_mqtt_client_publish(
                    client,
                    item->status_topic,
                    item->publish_enabled ? "1" : "0",
                    1,
                    1,
                    1
                );
                if (status_msg_id < 0) {
                    ESP_LOGE(TAG, "Failed to publish status to %s", item->status_topic);
                }
            }
            xSemaphoreGive(s_lock);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from broker");
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_connected = false;
            for (publish_status_subscription_t *item = s_publish_status_subscriptions;
                 item != NULL;
                 item = item->next) {
                item->enabled_subscribed = false;
            }
            xSemaphoreGive(s_lock);
            break;

        case MQTT_EVENT_SUBSCRIBED:
            ESP_LOGI(TAG, "Subscription asknowledged");
            break;

        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG, "Message published and acknowledged");
            break;

         case MQTT_EVENT_DATA:
            xSemaphoreTake(s_lock, portMAX_DELAY);
            mqtt_manager_msg_cb_t cb = s_on_message;
            void *ctx = s_user_ctx;

            if (event->topic && event->topic_len > 0 &&
                event->data && event->data_len > 0) {
                publish_status_subscription_t *item = find_enabled_topic_locked(
                    event->topic,
                    event->topic_len
                );
                if (item) {
                    int enabled = parse_enabled_status(event->data, event->data_len);
                    if (enabled >= 0) {
                        item->publish_enabled = enabled != 0;
                        int status_msg_id = esp_mqtt_client_publish(
                            event->client,
                            item->status_topic,
                            enabled ? "1" : "0",
                            1,
                            1,
                            1
                        );
                        if (status_msg_id < 0) {
                            ESP_LOGE(TAG, "Failed to publish status to %s", item->status_topic);
                        }
                        ESP_LOGI(
                            TAG,
                            "Publishing on %s %s",
                            item->topic,
                            item->publish_enabled ? "enabled" : "disabled"
                        );
                    } else {
                        ESP_LOGW(TAG, "Invalid enabled value for %s", item->enabled_topic);
                    }
                }
            }
            xSemaphoreGive(s_lock);

            if (cb && event->topic && event->topic_len > 0 && event->data && event->data_len > 0) {
                cb(event->topic, event->topic_len, event->data, event->data_len, ctx);
            }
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
    
    if(!config || !config->broker_uri || config->broker_uri[0] == '\0' ||
       !config->availability_topic || config->availability_topic[0] == '\0'){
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

    free_config_strings_locked();

    s_broker_uri = strdup(config->broker_uri);
    if(!s_broker_uri){
        free_config_strings_locked();
        xSemaphoreGive(s_lock);
        return ESP_ERR_NO_MEM;
    }

    s_availability_topic = dup_non_empty(config->availability_topic);
    if (!s_availability_topic) {
        free_config_strings_locked();
        xSemaphoreGive(s_lock);
        return ESP_ERR_NO_MEM;
    }

    if(config->username && config->username[0] != '\0'){
        s_username = dup_non_empty(config->username);
        if(!s_username){
            free_config_strings_locked();
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
    }

    if(config->password && config->password[0] != '\0'){
        s_password = dup_non_empty(config->password);
        if(!s_password){
            free_config_strings_locked();
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
    }

    if (config->subscribe_topic && config->subscribe_topic[0] != '\0') {
        s_subscribe_topic = dup_non_empty(config->subscribe_topic);
        if (!s_subscribe_topic) {
            free_config_strings_locked();
            xSemaphoreGive(s_lock);
            return ESP_ERR_NO_MEM;
        }
    }

    s_subscribe_qos = (config->subscribe_qos >= 0 && config->subscribe_qos <= 2)
        ? config->subscribe_qos : 1;
    s_on_message = config->on_message;
    s_user_ctx = config->user_ctx;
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
        .session.last_will.topic = s_availability_topic,
        .session.last_will.msg = "0",
        .session.last_will.msg_len = 1,
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
        .session.keepalive = 10,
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
    for (publish_status_subscription_t *item = s_publish_status_subscriptions;
         item != NULL;
         item = item->next) {
        item->enabled_subscribed = false;
    }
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

int mqtt_manager_subscribe(const char *topic, int qos){
    if (!topic || topic[0] == '\0' || !s_lock) {
        return -1;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_started || !s_connected || s_client == NULL) {
        xSemaphoreGive(s_lock);
        return -1;
    }
    int msg_id = esp_mqtt_client_subscribe(s_client, topic, qos);
    xSemaphoreGive(s_lock);
    return msg_id;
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

    publish_status_subscription_t *status = ensure_publish_status_locked(
        topic,
        s_client,
        qos
    );
    if (!status) {
        ESP_LOGE(TAG, "Failed to create publish status subscription for %s", topic);
        xSemaphoreGive(s_lock);
        return -1;
    }
    if (!status->publish_enabled) {
        xSemaphoreGive(s_lock);
        ESP_LOGI(TAG, "Publishing on %s is disabled", topic);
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
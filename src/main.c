#include <stdio.h>

#include "wifi_manager.h"
#include "mqtt_manager.h"
#include "bmp280.h"

#include "esp_log.h"
#include "nvs_flash.h"  
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_check.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define I2C_MASTER_PORT       I2C_NUM_0
#define I2C_MASTER_SDA_IO     GPIO_NUM_21
#define I2C_MASTER_SCL_IO     GPIO_NUM_22
#define SAMPLE_PERIOD_MS      5000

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


static esp_err_t init_i2c_bus(i2c_master_bus_handle_t *out_bus)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_MASTER_PORT,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    return i2c_new_master_bus(&bus_cfg, out_bus);
}


void app_main() {
    i2c_master_bus_handle_t bus_handle = NULL;
    bmp280_handle_t bmp_handle = NULL;

    ESP_ERROR_CHECK(init_i2c_bus(&bus_handle));

    bmp280_config_t bmp_cfg = {
        .i2c_addr = BMP280_I2C_ADDR_ALT,  // 0x77 (BMP280_I2C_ADDR_DEFAULT - 0x76)
        .mode = BMP280_MODE_NORMAL,
        .temp_osrs = BMP280_OSRS_2X,
        .press_osrs = BMP280_OSRS_16X,
        .filter = BMP280_FILTER_4,
    };

    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus_handle, addr, 50) == ESP_OK) {
            ESP_LOGI("i2c_scan", "Found device at 0x%02X", addr);
        }
    }

    ESP_ERROR_CHECK(bmp280_init(bus_handle, &bmp_cfg, &bmp_handle));
    ESP_LOGI(TAG, "BMP280 ready");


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
        .broker_uri = "ws://192.168.34.24:9001/",
        .username = MQTT_USER,
        .password = MQTT_PASSWORD,
        .availability_topic = "kitchen/sensor/status",
    };

    ESP_ERROR_CHECK(mqtt_manager_init(&mqtt_config));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &on_ip_event, NULL, NULL
    ));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_LOST_IP, &on_ip_event, NULL, NULL
    ));

    ESP_ERROR_CHECK(wifi_manager_init());

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(2000));

        if (!mqtt_manager_is_connected()) {
            continue;
        }

        bmp280_data_t reading = { 0 };
        err = bmp280_read_data(bmp_handle, &reading);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to read BMP280 data: %s", esp_err_to_name(err));
            continue;
        }

        float pressure_hpa = reading.pressure_pa / 100.0f;
        char payload[128];
        int len = snprintf(
            payload,
            sizeof(payload),
            "{\"temperature_c\":%.2f,\"pressure_pa\":%.2f,\"pressure_hpa\":%.2f}",
            reading.temperature_c,
            reading.pressure_pa,
            pressure_hpa
        );

        if (len > 0 && (size_t)len < sizeof(payload)) {
            mqtt_manager_publish(
                "kitchen/sensor",
                payload,
                (size_t)len,
                1,
                0
            );
        } else {
            ESP_LOGE(TAG, "MQTT payload truncated or formatting failed");
        }
    }
}
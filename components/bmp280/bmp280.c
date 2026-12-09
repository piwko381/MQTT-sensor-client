#include "bmp280.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "BMP280";

#define BMP280_REG_CALIB_START  0x88
#define BMP280_REG_CALIB_LEN    24
#define BMP280_REG_CHIP_ID      0xD0
#define BMP280_REG_RESET        0xE0
#define BMP280_REG_STATUS       0xF3
#define BMP280_REG_CTRL_MEAS    0xF4
#define BMP280_REG_CONFIG       0xF5
#define BMP280_REG_PRESS_MSB    0xF7
#define BMP280_REG_DATA_LEN     6

#define BMP280_RESET_CMD        0xB6
#define BMP280_STATUS_MEASURING (1U << 3)
#define BMP280_I2C_TIMEOUT_MS   100

typedef struct {
    uint16_t dig_T1;
    int16_t  dig_T2;
    int16_t  dig_T3;
    uint16_t dig_P1;
    int16_t  dig_P2;
    int16_t  dig_P3;
    int16_t  dig_P4;
    int16_t  dig_P5;
    int16_t  dig_P6;
    int16_t  dig_P7;
    int16_t  dig_P8;
    int16_t  dig_P9;
} bmp280_calib_t;

struct bmp280_dev_t {
    i2c_master_dev_handle_t i2c_dev;
    bmp280_config_t config;
    bmp280_calib_t calib;
    int32_t t_fine;
};

static esp_err_t bmp280_read_reg(
    bmp280_handle_t handle,
    uint8_t reg,
    uint8_t *data, 
size_t len
){
    return i2c_master_transmit_receive(
        handle->i2c_dev,
        &reg,
        1,
        data,
        len,
        BMP280_I2C_TIMEOUT_MS
    );
}

static esp_err_t bmp280_write_reg(
    bmp280_handle_t handle,
    uint8_t reg,
    uint8_t val
){
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(
        handle->i2c_dev,
        buf,
        sizeof(buf), 
        BMP280_I2C_TIMEOUT_MS
    );
}

static esp_err_t bmp280_read_calibration(bmp280_handle_t handle){
    uint8_t raw[BMP280_REG_CALIB_LEN] = { 0 };
    ESP_RETURN_ON_ERROR(
        bmp280_read_reg(handle, BMP280_REG_CALIB_START, raw, sizeof(raw)),
        TAG,
        "Failed to read calibration"
    );

    handle->calib.dig_T1 = (uint16_t)((raw[1] << 8) | raw[0]);
    handle->calib.dig_T2 = (int16_t)((raw[3] << 8) | raw[2]);
    handle->calib.dig_T3 = (int16_t)((raw[5] << 8) | raw[4]);

    handle->calib.dig_P1 = (uint16_t)((raw[7] << 8) | raw[6]);
    handle->calib.dig_P2 = (int16_t)((raw[9] << 8) | raw[8]);
    handle->calib.dig_P3 = (int16_t)((raw[11] << 8) | raw[10]);
    handle->calib.dig_P4 = (int16_t)((raw[13] << 8) | raw[12]);
    handle->calib.dig_P5 = (int16_t)((raw[15] << 8) | raw[14]);
    handle->calib.dig_P6 = (int16_t)((raw[17] << 8) | raw[16]);
    handle->calib.dig_P7 = (int16_t)((raw[19] << 8) | raw[18]);
    handle->calib.dig_P8 = (int16_t)((raw[21] << 8) | raw[20]);
    handle->calib.dig_P9 = (int16_t)((raw[23] << 8) | raw[22]);

    return ESP_OK;
}

static int32_t bmp280_compensate_temp_int32(
    bmp280_handle_t handle,
    int32_t adc_T
){
    const bmp280_calib_t *c = &handle->calib;
    int32_t var1 = ((((adc_T >> 3) - ((int32_t)c->dig_T1 << 1))) * ((int32_t)c->dig_T2)) >> 11;
    int32_t var2 = (((((adc_T >> 4) - ((int32_t)c->dig_T1)) *
                     ((adc_T >> 4) - ((int32_t)c->dig_T1))) >> 12) *
                    ((int32_t)c->dig_T3)) >> 14;

    handle->t_fine = var1 + var2;
    return (handle->t_fine * 5 + 128) >> 8;
}

static float bmp280_compensate_press_pa(
    bmp280_handle_t handle,
    int32_t adc_P
){
    const bmp280_calib_t *c = &handle->calib;
    int64_t var1 = ((int64_t)handle->t_fine) - 128000;
    int64_t var2 = var1 * var1 * (int64_t)c->dig_P6;
    var2 = var2 + ((var1 * (int64_t)c->dig_P5) << 17);
    var2 = var2 + (((int64_t)c->dig_P4) << 35);
    var1 = ((var1 * var1 * (int64_t)c->dig_P3) >> 8) + ((var1 * (int64_t)c->dig_P2) << 12);
    var1 = (((((int64_t)1) << 47) + var1)) * ((int64_t)c->dig_P1) >> 33;

    if (var1 == 0) {
        return 0.0f;
    }

    int64_t p = 1048576 - adc_P;
    p = (((p << 31) - var2) * 3125) / var1;
    var1 = (((int64_t)c->dig_P9) * (p >> 13) * (p >> 13)) >> 25;
    var2 = (((int64_t)c->dig_P8) * p) >> 19;
    p = ((p + var1 + var2) >> 8) + (((int64_t)c->dig_P7) << 4);

    return (float)p / 256.0f;
}

esp_err_t bmp280_init(
    i2c_master_bus_handle_t bus_handle,
    const bmp280_config_t *config,
    bmp280_handle_t *out_handle
){
    ESP_RETURN_ON_FALSE(bus_handle != NULL && config != NULL && out_handle != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid arguments");

    bmp280_handle_t dev = calloc(1, sizeof(struct bmp280_dev_t));
    ESP_RETURN_ON_FALSE(dev != NULL, ESP_ERR_NO_MEM, TAG, "Out of memory for BMP280 handle");

    i2c_device_config_t i2c_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = config->i2c_addr,
        .scl_speed_hz = 400000,
    };

    esp_err_t ret = i2c_master_bus_add_device(bus_handle, &i2c_cfg, &dev->i2c_dev);
    if (ret != ESP_OK) {
        free(dev);
        return ret;
    }

    uint8_t chip_id = 0;
    ret = bmp280_read_reg(dev, BMP280_REG_CHIP_ID, &chip_id, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read CHIP_ID");
        goto err_cleanup;
    }

    if (chip_id != BMP280_CHIP_ID) {
        ESP_LOGE(TAG, "Unexpected CHIP_ID: 0x%02X (expected 0x%02X)", chip_id, BMP280_CHIP_ID);
        ret = ESP_ERR_NOT_FOUND;
        goto err_cleanup;
    }

    ret = bmp280_reset(dev);
    if (ret != ESP_OK) {
        goto err_cleanup;
    }

    ret = bmp280_read_calibration(dev);
    if (ret != ESP_OK) {
        goto err_cleanup;
    }

    ret = bmp280_configure(dev, config);
    if (ret != ESP_OK) {
        goto err_cleanup;
    }

    *out_handle = dev;
    ESP_LOGI(TAG, "Initialized BMP280 at address 0x%02X", config->i2c_addr);
    return ESP_OK;

err_cleanup:
    if (dev->i2c_dev != NULL) {
        i2c_master_bus_rm_device(dev->i2c_dev);
    }
    free(dev);
    return ret;
}

esp_err_t bmp280_deinit(bmp280_handle_t handle){
    ESP_RETURN_ON_FALSE(handle != NULL, ESP_ERR_INVALID_ARG, TAG, "Handle is NULL");

    esp_err_t ret = ESP_OK;
    if (handle->i2c_dev != NULL) {
        ret = i2c_master_bus_rm_device(handle->i2c_dev);
    }
    free(handle);
    return ret;
}

esp_err_t bmp280_configure(
    bmp280_handle_t handle,
    const bmp280_config_t *config
){
    ESP_RETURN_ON_FALSE(handle != NULL && config != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid arguments");

    /* CONFIG register: bits [7:5] t_sb (0 = 0.5ms), bits [4:2] filter, bit [0] spi3w_en=0 */
    uint8_t reg_config = (uint8_t)(((uint8_t)config->filter & 0x07U) << 2);
    ESP_RETURN_ON_ERROR(
        bmp280_write_reg(handle, BMP280_REG_CONFIG, reg_config),
        TAG,
        "Failed to write CONFIG register"
    );

    /* CTRL_MEAS register: bits [7:5] osrs_t, bits [4:2] osrs_p, bits [1:0] mode */
    uint8_t reg_ctrl = (uint8_t)((((uint8_t)config->temp_osrs & 0x07U) << 5) |
                                (((uint8_t)config->press_osrs & 0x07U) << 2) |
                                ((uint8_t)config->mode & 0x03U));
    ESP_RETURN_ON_ERROR(
        bmp280_write_reg(handle, BMP280_REG_CTRL_MEAS, reg_ctrl),
        TAG,
        "Failed to write CTRL_MEAS register"
    );

    handle->config = *config;
    return ESP_OK;
}

esp_err_t bmp280_trigger_measurement(bmp280_handle_t handle){
    ESP_RETURN_ON_FALSE(handle != NULL, ESP_ERR_INVALID_ARG, TAG, "Handle is NULL");

    uint8_t reg_ctrl = (uint8_t)((((uint8_t)handle->config.temp_osrs & 0x07U) << 5) |
                                (((uint8_t)handle->config.press_osrs & 0x07U) << 2) |
                                ((uint8_t)BMP280_MODE_FORCED & 0x03U));

    ESP_RETURN_ON_ERROR(
        bmp280_write_reg(handle, BMP280_REG_CTRL_MEAS, reg_ctrl),
        TAG,
        "Failed to trigger FORCED measurement"
    );

    /* Short wait until conversion finishes (measuring bit in STATUS) */
    for (int i = 0; i < 20; i++) {
        uint8_t status = 0;
        ESP_RETURN_ON_ERROR(
            bmp280_read_reg(handle, BMP280_REG_STATUS, &status, 1),
            TAG,
            "Failed to read STATUS"
        );
        if ((status & BMP280_STATUS_MEASURING) == 0) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    return ESP_ERR_TIMEOUT;
}

esp_err_t bmp280_read_data(bmp280_handle_t handle, bmp280_data_t *out_data){
    ESP_RETURN_ON_FALSE(handle != NULL && out_data != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid arguments");

    uint8_t raw[BMP280_REG_DATA_LEN] = { 0 };
    ESP_RETURN_ON_ERROR(
        bmp280_read_reg(handle, BMP280_REG_PRESS_MSB, raw, sizeof(raw)),
        TAG,
        "Failed to read measurement data"
    );

    int32_t adc_P = (int32_t)((((uint32_t)raw[0]) << 12) |
                             (((uint32_t)raw[1]) << 4)  |
                             (((uint32_t)raw[2]) >> 4));

    int32_t adc_T = (int32_t)((((uint32_t)raw[3]) << 12) |
                             (((uint32_t)raw[4]) << 4)  |
                             (((uint32_t)raw[5]) >> 4));

    int32_t temp_c_x100 = bmp280_compensate_temp_int32(handle, adc_T);
    out_data->temperature_c = (float)temp_c_x100 / 100.0f;
    out_data->pressure_pa = bmp280_compensate_press_pa(handle, adc_P);

    return ESP_OK;
}

esp_err_t bmp280_reset(bmp280_handle_t handle){
    ESP_RETURN_ON_FALSE(handle != NULL, ESP_ERR_INVALID_ARG, TAG, "Handle is NULL");

    ESP_RETURN_ON_ERROR(
        bmp280_write_reg(handle, BMP280_REG_RESET, BMP280_RESET_CMD),
        TAG,
        "Failed BMP280 soft reset"
    );
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}
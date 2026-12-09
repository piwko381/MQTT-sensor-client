#pragma once
#include "esp_err.h"
#include "driver/i2c_master.h"


#define BMP280_I2C_ADDR_DEFAULT  0x76
#define BMP280_I2C_ADDR_ALT      0x77
#define BMP280_CHIP_ID           0x58

typedef enum {
    BMP280_MODE_SLEEP = 0,
    BMP280_MODE_FORCED = 1,
    BMP280_MODE_NORMAL = 3,
} bmp280_mode_t;

typedef enum {
    BMP280_OSRS_SKIP = 0,
    BMP280_OSRS_1X   = 1,
    BMP280_OSRS_2X   = 2,
    BMP280_OSRS_4X   = 3,
    BMP280_OSRS_8X   = 4,
    BMP280_OSRS_16X  = 5,
} bmp280_oversampling_t;

typedef enum {
    BMP280_FILTER_OFF = 0,
    BMP280_FILTER_2   = 1,
    BMP280_FILTER_4   = 2,
    BMP280_FILTER_8   = 3,
    BMP280_FILTER_16  = 4,
} bmp280_filter_t;

typedef struct {
    uint8_t i2c_addr;
    bmp280_mode_t mode;
    bmp280_oversampling_t temp_osrs;
    bmp280_oversampling_t press_osrs;
    bmp280_filter_t filter;
} bmp280_config_t;

typedef struct {
    float temperature_c;
    float pressure_pa;
} bmp280_data_t;

typedef struct bmp280_dev_t *bmp280_handle_t;

esp_err_t bmp280_init(
    i2c_master_bus_handle_t bus_handle,
    const bmp280_config_t *config,
    bmp280_handle_t *out_handle
);

esp_err_t bmp280_deinit(bmp280_handle_t handle);

esp_err_t bmp280_configure(bmp280_handle_t handle, const bmp280_config_t *config);

esp_err_t bmp280_trigger_measurement(bmp280_handle_t handle);

esp_err_t bmp280_read_data(bmp280_handle_t handle, bmp280_data_t *out_data);

esp_err_t bmp280_reset(bmp280_handle_t handle);
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

/**
 * Initialize the Waveshare 1.43" Round AMOLED (QSPI SH8601/CO5300),
 * FT3168 capacitive touch (I2C), and LVGL port.
 */
esp_err_t display_driver_init(lv_display_t **out_disp, lv_indev_t **out_touch);

/**
 * Set AMOLED panel brightness (0..255) via hardware command 0x51.
 */
esp_err_t display_set_brightness(uint8_t brightness);

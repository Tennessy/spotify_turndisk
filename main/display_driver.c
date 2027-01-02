#include "display_driver.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_sh8601.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "sdkconfig.h"

static const char *TAG = "display_drv";

static esp_lcd_panel_io_handle_t s_lcd_io = NULL;
static esp_lcd_panel_handle_t s_lcd_panel = NULL;

// Init sequence for 466x466 round QSPI AMOLED (CO5300 / SH8601)
static const sh8601_lcd_init_cmd_t s_amoled_init_cmds[] = {
    { 0x11, (uint8_t[]){ 0x00 }, 0, 120 }, // Sleep Out
    { 0xC4, (uint8_t[]){ 0x80 }, 1, 0 },   // Set SPIMode
    { 0x3A, (uint8_t[]){ 0x55 }, 1, 0 },   // Pixel Format: RGB565 (16-bit)
    { 0x35, (uint8_t[]){ 0x00 }, 1, 0 },   // Tearing Effect Line ON
    { 0x53, (uint8_t[]){ 0x20 }, 1, 10 },  // Brightness Control ON
    { 0x51, (uint8_t[]){ 0xFF }, 1, 10 },  // Brightness = Max (0xFF)
    { 0x63, (uint8_t[]){ 0xFF }, 1, 10 },  // HBM Brightness = Max
    { 0x29, (uint8_t[]){ 0x00 }, 0, 20 },  // Display ON
};

// CO5300 / SH8601 require even-aligned draw coordinates
static void lvgl_rounder_event_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    area->x1 = (area->x1 >> 1) << 1;
    area->y1 = (area->y1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;
    area->y2 = ((area->y2 >> 1) << 1) + 1;
}

esp_err_t display_driver_init(lv_display_t **out_disp, lv_indev_t **out_touch)
{
    // 1. Optional AMOLED power enable pin
    if (CONFIG_BOARD_LCD_EN >= 0) {
        gpio_config_t en_cfg = {
            .pin_bit_mask = (1ULL << CONFIG_BOARD_LCD_EN),
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_ERROR_CHECK(gpio_config(&en_cfg));
        gpio_set_level(CONFIG_BOARD_LCD_EN, 1);
    }

    // 2. Initialize QSPI bus for AMOLED
    ESP_LOGI(TAG, "Initializing QSPI bus (SCLK=%d, D0=%d, D1=%d, D2=%d, D3=%d, CS=%d, RST=%d)",
             CONFIG_BOARD_LCD_QSPI_SCLK, CONFIG_BOARD_LCD_QSPI_D0,
             CONFIG_BOARD_LCD_QSPI_D1, CONFIG_BOARD_LCD_QSPI_D2,
             CONFIG_BOARD_LCD_QSPI_D3, CONFIG_BOARD_LCD_CS, CONFIG_BOARD_LCD_RST);

    const spi_bus_config_t buscfg = SH8601_PANEL_BUS_QSPI_CONFIG(
        CONFIG_BOARD_LCD_QSPI_SCLK,
        CONFIG_BOARD_LCD_QSPI_D0,
        CONFIG_BOARD_LCD_QSPI_D1,
        CONFIG_BOARD_LCD_QSPI_D2,
        CONFIG_BOARD_LCD_QSPI_D3,
        CONFIG_BOARD_LCD_H_RES * 40 * sizeof(uint16_t));
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_spi_config_t io_cfg = SH8601_PANEL_IO_QSPI_CONFIG(
        CONFIG_BOARD_LCD_CS, NULL, NULL);
    io_cfg.pclk_hz = 80 * 1000 * 1000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &s_lcd_io));

    sh8601_vendor_config_t vendor_cfg = {
        .init_cmds = s_amoled_init_cmds,
        .init_cmds_size = sizeof(s_amoled_init_cmds) / sizeof(s_amoled_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };

    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = CONFIG_BOARD_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(s_lcd_io, &panel_cfg, &s_lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_lcd_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_lcd_panel, CONFIG_BOARD_LCD_X_GAP, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_lcd_panel, true));

    // 3. Initialize I2C bus & FT3168 (FT5x06-compatible) touch controller
    ESP_LOGI(TAG, "Initializing I2C touch bus (SDA=%d, SCL=%d)",
             CONFIG_BOARD_TOUCH_I2C_SDA, CONFIG_BOARD_TOUCH_I2C_SCL);

    i2c_master_bus_handle_t i2c_bus = NULL;
    const i2c_master_bus_config_t i2c_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = CONFIG_BOARD_TOUCH_I2C_SCL,
        .sda_io_num = CONFIG_BOARD_TOUCH_I2C_SDA,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &i2c_bus));

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    tp_io_cfg.scl_speed_hz = 400000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &tp_io_cfg, &tp_io_handle));

    esp_lcd_touch_handle_t tp_handle = NULL;
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = CONFIG_BOARD_LCD_H_RES,
        .y_max = CONFIG_BOARD_LCD_V_RES,
        .rst_gpio_num = CONFIG_BOARD_TOUCH_RST,
        .int_gpio_num = CONFIG_BOARD_TOUCH_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    esp_err_t tp_err = esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &tp_handle);
    if (tp_err != ESP_OK) {
        ESP_LOGW(TAG, "Touch controller init returned %s (check board pinout/chip variant)",
                 esp_err_to_name(tp_err));
    }

    // 4. Initialize LVGL port
    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = s_lcd_io,
        .panel_handle = s_lcd_panel,
        .buffer_size = CONFIG_BOARD_LCD_H_RES * 40,
        .double_buffer = true,
        .hres = CONFIG_BOARD_LCD_H_RES,
        .vres = CONFIG_BOARD_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,
            .sw_rotate = true,
        },
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (!disp) {
        return ESP_FAIL;
    }

    if (lvgl_port_lock(0)) {
        lv_display_add_event_cb(disp, lvgl_rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
        lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_270);
        lvgl_port_unlock();
    }

    lv_indev_t *touch_indev = NULL;
    if (tp_handle) {
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = disp,
            .handle = tp_handle,
        };
        touch_indev = lvgl_port_add_touch(&touch_cfg);
    }

    if (out_disp) {
        *out_disp = disp;
    }
    if (out_touch) {
        *out_touch = touch_indev;
    }

    ESP_LOGI(TAG, "AMOLED display & LVGL initialized (%dx%d)",
             CONFIG_BOARD_LCD_H_RES, CONFIG_BOARD_LCD_V_RES);
    return ESP_OK;
}

esp_err_t display_set_brightness(uint8_t brightness)
{
    if (!s_lcd_io) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t cmd = 0x51;
    // SH8601/CO5300 QSPI write command format: 0x02 << 24 | cmd << 8
    uint32_t qspi_cmd = (0x02U << 24) | ((cmd & 0xFFU) << 8);
    return esp_lcd_panel_io_tx_param(s_lcd_io, qspi_cmd, &brightness, 1);
}

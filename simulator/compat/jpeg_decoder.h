#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    JPEG_IMAGE_FORMAT_RGB565 = 0,
    JPEG_IMAGE_FORMAT_RGB888 = 1,
} esp_jpeg_image_format_t;

typedef enum {
    JPEG_IMAGE_SCALE_0 = 0,
} esp_jpeg_image_scale_t;

typedef struct {
    uint8_t *indata;
    size_t indata_size;
    uint8_t *outbuf;
    size_t outbuf_size;
    esp_jpeg_image_format_t out_format;
    esp_jpeg_image_scale_t out_scale;
    struct {
        uint8_t swap_color_bytes;
    } flags;
} esp_jpeg_image_cfg_t;

typedef struct {
    uint16_t width;
    uint16_t height;
} esp_jpeg_image_output_t;

/**
 * Simulator stub: treats indata as a tiny 3-byte theme ID ("SIM") or falls back
 * to generating a rich 300x300 RGB565 demo album cover gradient with vinyl rings.
 */
esp_err_t esp_jpeg_decode(const esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out);

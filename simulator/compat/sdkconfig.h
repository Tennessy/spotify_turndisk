#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef _WIN32
#include <string.h>
static inline size_t sim_strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);
    if (size > 0) {
        size_t copy = (len >= size) ? (size - 1) : len;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}
#define strlcpy sim_strlcpy
#endif

#define CONFIG_BOARD_LCD_H_RES 466
#define CONFIG_BOARD_LCD_V_RES 466

#ifndef LV_CONF_H
#define LV_CONF_H

/* Color format: RGB565 (16-bit) */
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565

/* Use standard C library malloc / string / sprintf */
#define LV_USE_STDLIB_MALLOC  LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING  LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

/* Display refresh period (ms) - matches sdkconfig.defaults */
#define LV_DEF_REFR_PERIOD 16

/* Floating point precision (smooth arclabel rotation) */
#define LV_USE_FLOAT 1

/* OS: none (single-threaded SDL2 main loop) */
#define LV_USE_OS LV_OS_NONE

/* Logging */
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/* Fonts matching sdkconfig.defaults */
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_18 1
#define LV_FONT_MONTSERRAT_22 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_DEFAULT &lv_font_montserrat_18

/* Widgets */
#define LV_USE_ARCLABEL 1
#define LV_USE_QRCODE   1

/* SDL2 desktop driver */
#define LV_USE_SDL 1
#define LV_SDL_INCLUDE_PATH <SDL.h>
#define LV_SDL_RENDER_MODE LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT 1
#define LV_SDL_FULLSCREEN 0
#define LV_SDL_DIRECT_EXIT 1
#define LV_SDL_MOUSEWHEEL_MODE LV_SDL_MOUSEWHEEL_MODE_ENCODER

/* Disable unused heavy features for fast desktop builds */
#define LV_USE_THORVG_INTERNAL 0
#define LV_USE_VECTOR_GRAPHIC  0
#define LV_BUILD_EXAMPLES 0
#define LV_BUILD_DEMOS 0

#endif /* LV_CONF_H */

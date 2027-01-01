#pragma once

#include "esp_err.h"

typedef enum {
    BTN_EVT_PREV,
    BTN_EVT_PLAY_PAUSE,
    BTN_EVT_NEXT,
    BTN_EVT_MENU,
} btn_event_t;

typedef void (*buttons_cb_t)(btn_event_t evt);

/**
 * Initialize up to 3 optional mechanical switches wired between GPIO and GND
 * (uses internal pull-ups). Set any GPIO to -1 in menuconfig to disable it.
 */
esp_err_t buttons_init(buttons_cb_t cb);

#include "buttons.h"

#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "buttons";

#define BTN_POLL_MS          15
#define BTN_DEBOUNCE_TICKS   3     // 3 * 15ms = 45ms stable state
#define BTN_LONG_PRESS_TICKS 100   // 100 * 15ms = 1.5s held for menu

typedef struct {
    int gpio;
    const char *name;
    btn_event_t press_evt;
    bool supports_long_press;
    // Debounce & state tracking
    bool stable_pressed;
    bool last_raw_pressed;
    int debounce_cnt;
    int hold_ticks;
    bool long_press_fired;
} btn_state_t;

static buttons_cb_t s_cb = NULL;
static btn_state_t s_btns[3] = {
    {
        .gpio = CONFIG_BOARD_BTN_PREV_GPIO,
        .name = "PREV",
        .press_evt = BTN_EVT_PREV,
        .supports_long_press = false,
    },
    {
        .gpio = CONFIG_BOARD_BTN_PLAY_GPIO,
        .name = "PLAY/PAUSE",
        .press_evt = BTN_EVT_PLAY_PAUSE,
        .supports_long_press = true,
    },
    {
        .gpio = CONFIG_BOARD_BTN_NEXT_GPIO,
        .name = "NEXT",
        .press_evt = BTN_EVT_NEXT,
        .supports_long_press = false,
    },
};

static void buttons_task(void *arg)
{
    (void)arg;
    const TickType_t delay = pdMS_TO_TICKS(BTN_POLL_MS);

    while (true) {
        for (int i = 0; i < 3; i++) {
            btn_state_t *b = &s_btns[i];
            if (b->gpio < 0) {
                continue;
            }

            // Active-LOW with internal pull-up
            bool raw_pressed = (gpio_get_level(b->gpio) == 0);

            if (raw_pressed != b->last_raw_pressed) {
                b->last_raw_pressed = raw_pressed;
                b->debounce_cnt = 0;
            } else if (b->debounce_cnt < BTN_DEBOUNCE_TICKS) {
                b->debounce_cnt++;
                if (b->debounce_cnt == BTN_DEBOUNCE_TICKS && raw_pressed != b->stable_pressed) {
                    b->stable_pressed = raw_pressed;

                    if (b->stable_pressed) {
                        b->hold_ticks = 0;
                        b->long_press_fired = false;
                        if (!b->supports_long_press) {
                            ESP_LOGI(TAG, "Button %s pressed (GPIO %d)", b->name, b->gpio);
                            if (s_cb) {
                                s_cb(b->press_evt);
                            }
                        }
                    } else {
                        // Released
                        if (b->supports_long_press && !b->long_press_fired) {
                            ESP_LOGI(TAG, "Button %s short press (GPIO %d)", b->name, b->gpio);
                            if (s_cb) {
                                s_cb(b->press_evt);
                            }
                        }
                    }
                }
            }

            // Long-press detection for PLAY/PAUSE button
            if (b->supports_long_press && b->stable_pressed && !b->long_press_fired) {
                b->hold_ticks++;
                if (b->hold_ticks >= BTN_LONG_PRESS_TICKS) {
                    b->long_press_fired = true;
                    ESP_LOGI(TAG, "Button %s long press -> MENU (GPIO %d)", b->name, b->gpio);
                    if (s_cb) {
                        s_cb(BTN_EVT_MENU);
                    }
                }
            }
        }

        vTaskDelay(delay);
    }
}

esp_err_t buttons_init(buttons_cb_t cb)
{
    s_cb = cb;

    uint64_t mask = 0;
    int enabled_count = 0;

    for (int i = 0; i < 3; i++) {
        if (s_btns[i].gpio >= 0) {
            mask |= (1ULL << s_btns[i].gpio);
            enabled_count++;
        }
    }

    if (enabled_count == 0) {
        ESP_LOGI(TAG, "No mechanical buttons configured");
        return ESP_OK;
    }

    gpio_config_t io_cfg = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure button GPIOs: %s", esp_err_to_name(err));
        return err;
    }

    // Run debounce task on Core 1 so Core 0 (LVGL) stays completely uninterrupted
    xTaskCreatePinnedToCore(buttons_task, "buttons", 3072, NULL, 4, NULL, 1);

    ESP_LOGI(TAG, "Buttons ready (PREV=GPIO%d, PLAY=GPIO%d, NEXT=GPIO%d, active LOW w/ pull-up)",
             CONFIG_BOARD_BTN_PREV_GPIO, CONFIG_BOARD_BTN_PLAY_GPIO, CONFIG_BOARD_BTN_NEXT_GPIO);
    return ESP_OK;
}

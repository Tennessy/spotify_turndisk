#pragma once

#include "esp_err.h"

typedef enum {
    WEB_PORTAL_EVT_WIFI_SAVED,
    WEB_PORTAL_EVT_SPOTIFY_CONNECTED,
    WEB_PORTAL_EVT_SPOTIFY_CONFIG_SAVED,
} web_portal_event_t;

typedef void (*web_portal_cb_t)(web_portal_event_t evt);

esp_err_t web_portal_start(web_portal_cb_t cb);
void web_portal_stop(void);

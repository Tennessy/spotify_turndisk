#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define APP_WIFI_SSID_MAX      33
#define APP_WIFI_PASS_MAX      65
#define APP_SPOTIFY_CID_MAX    64
#define APP_SPOTIFY_URI_MAX    256
#define APP_SPOTIFY_TOKEN_MAX  512

typedef struct {
    char wifi_ssid[APP_WIFI_SSID_MAX];
    char wifi_pass[APP_WIFI_PASS_MAX];
    char spotify_client_id[APP_SPOTIFY_CID_MAX];
    char spotify_redirect_uri[APP_SPOTIFY_URI_MAX];
    char spotify_refresh_token[APP_SPOTIFY_TOKEN_MAX];
    uint16_t display_rot_deg;
} app_config_t;

esp_err_t app_config_init(void);
esp_err_t app_config_load(app_config_t *cfg);
esp_err_t app_config_save_wifi(const char *ssid, const char *pass);
esp_err_t app_config_save_spotify_app(const char *client_id, const char *redirect_uri);
esp_err_t app_config_save_refresh_token(const char *refresh_token);
esp_err_t app_config_clear_spotify_token(void);
esp_err_t app_config_save_display_rot(uint16_t deg);

bool app_config_has_wifi(const app_config_t *cfg);
bool app_config_has_spotify_app(const app_config_t *cfg);
bool app_config_has_spotify_token(const app_config_t *cfg);

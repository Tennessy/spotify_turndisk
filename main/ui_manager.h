#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    UI_ACTION_TOGGLE_PLAY_PAUSE,
    UI_ACTION_NEXT_TRACK,
    UI_ACTION_PREV_TRACK,
    UI_ACTION_CHANGE_SPOTIFY,
    UI_ACTION_CONFIG_SPOTIFY_URL,
    UI_ACTION_CHANGE_WIFI,
    UI_ACTION_ROTATE_DISPLAY,
} ui_action_t;

typedef void (*ui_action_cb_t)(ui_action_t action);

esp_err_t ui_manager_init(ui_action_cb_t action_cb);

/**
 * Show a centered status message (boot, connecting, idle).
 */
void ui_show_status(const char *title, const char *subtitle);

/**
 * Show Wi-Fi SoftAP setup screen with scannable Wi-Fi QR code.
 */
void ui_show_wifi_setup(const char *ap_ssid, const char *ip_str);

/**
 * Show Spotify OAuth QR code screen (pointing to http://<ip>/auth).
 */
void ui_show_spotify_qr(const char *auth_url, const char *subtitle);

/**
 * Switch to the main rotating vinyl player screen.
 */
void ui_show_player(void);

/**
 * Open the configuration menu screen (e.g. from a long press on the Play/Pause switch).
 */
void ui_open_menu(void);

/**
 * Decode a JPEG album cover into PSRAM and display it on the vinyl disc.
 */
esp_err_t ui_update_cover_jpeg(const uint8_t *jpg_data, size_t jpg_len);

/**
 * Atomically update the album cover JPEG, curved track title, and opposite artist name on the same frame.
 */
esp_err_t ui_update_cover_and_track(const uint8_t *jpg_data, size_t jpg_len,
                                    const char *track_name, const char *artist_name);

/**
 * Control vinyl rotation (true = spinning slowly, false = stopped + subtle pause badge).
 */
void ui_set_playing(bool is_playing);

/**
 * Show/hide a translucent grey overlay (e.g. after a successful swipe until next API refresh).
 */
void ui_set_loading_dim(bool dimmed);

/**
 * Update track/artist info (used when no cover is loaded or on idle state).
 */
void ui_set_track_info(const char *track_name, const char *artist_name, bool has_track);

/**
 * Update connection info shown in the configuration menu.
 */
void ui_set_network_info(const char *ssid, const char *ip_str);

/**
 * Set display rotation (0, 90, 180, or 270 degrees) and update the menu button label.
 */
void ui_set_rotation_deg(uint16_t deg);

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "app_config.h"
#include "buttons.h"
#include "display_driver.h"
#include "spotify_client.h"
#include "ui_manager.h"
#include "web_portal.h"
#include "wifi_manager.h"

static const char *TAG = "app_main";

#define JPG_BUF_MAX_BYTES         (256 * 1024)
#define POLL_INTERVAL_PLAYING_MS  5000
#define POLL_INTERVAL_IDLE_MS     30000
#define INTERACTION_DELAY_MS      1000

typedef enum {
    APP_STATE_BOOT,
    APP_STATE_WIFI_SETUP,
    APP_STATE_WIFI_CONNECTING,
    APP_STATE_SPOTIFY_AUTH,
    APP_STATE_PLAYING,
} app_state_t;

typedef enum {
    EVT_WIFI_CONNECTED,
    EVT_WIFI_FAILED,
    EVT_WIFI_AP_STARTED,
    EVT_PORTAL_WIFI_SAVED,
    EVT_PORTAL_SPOTIFY_CONNECTED,
    EVT_PORTAL_SPOTIFY_CFG_SAVED,
    EVT_UI_PLAY_PAUSE,
    EVT_UI_NEXT,
    EVT_UI_PREV,
    EVT_UI_CHANGE_SPOTIFY,
    EVT_UI_CONFIG_SPOTIFY_URL,
    EVT_UI_CHANGE_WIFI,
    EVT_UI_ROTATE_DISPLAY,
} app_event_t;

static QueueHandle_t s_evt_queue = NULL;
static app_config_t s_cfg;
static volatile app_state_t s_state = APP_STATE_BOOT;
static volatile bool s_currently_playing = false;
static char s_last_image_url[256] = "";
static char s_last_track_id[64] = "";
static uint8_t *s_jpg_buf = NULL;

static void post_event(app_event_t evt)
{
    if (s_evt_queue) {
        xQueueSend(s_evt_queue, &evt, pdMS_TO_TICKS(50));
    }
}

// ============================================================================
// Callbacks (non-blocking: simply enqueue events)
// ============================================================================

static void on_wifi_event(wifi_mgr_event_t evt, const char *ip_str)
{
    (void)ip_str;
    switch (evt) {
    case WIFI_MGR_EVT_STA_CONNECTED:
        post_event(EVT_WIFI_CONNECTED);
        break;
    case WIFI_MGR_EVT_STA_FAILED:
        post_event(EVT_WIFI_FAILED);
        break;
    case WIFI_MGR_EVT_AP_STARTED:
        post_event(EVT_WIFI_AP_STARTED);
        break;
    }
}

static void on_web_portal_event(web_portal_event_t evt)
{
    switch (evt) {
    case WEB_PORTAL_EVT_WIFI_SAVED:
        post_event(EVT_PORTAL_WIFI_SAVED);
        break;
    case WEB_PORTAL_EVT_SPOTIFY_CONNECTED:
        post_event(EVT_PORTAL_SPOTIFY_CONNECTED);
        break;
    case WEB_PORTAL_EVT_SPOTIFY_CONFIG_SAVED:
        post_event(EVT_PORTAL_SPOTIFY_CFG_SAVED);
        break;
    }
}

static void on_ui_action(ui_action_t action)
{
    switch (action) {
    case UI_ACTION_TOGGLE_PLAY_PAUSE:
        post_event(EVT_UI_PLAY_PAUSE);
        break;
    case UI_ACTION_NEXT_TRACK:
        post_event(EVT_UI_NEXT);
        break;
    case UI_ACTION_PREV_TRACK:
        post_event(EVT_UI_PREV);
        break;
    case UI_ACTION_CHANGE_SPOTIFY:
        post_event(EVT_UI_CHANGE_SPOTIFY);
        break;
    case UI_ACTION_CONFIG_SPOTIFY_URL:
        post_event(EVT_UI_CONFIG_SPOTIFY_URL);
        break;
    case UI_ACTION_CHANGE_WIFI:
        post_event(EVT_UI_CHANGE_WIFI);
        break;
    case UI_ACTION_ROTATE_DISPLAY:
        post_event(EVT_UI_ROTATE_DISPLAY);
        break;
    }
}

static void on_button_event(btn_event_t evt)
{
    switch (evt) {
    case BTN_EVT_PREV:
        if (s_state == APP_STATE_PLAYING) {
            ui_set_loading_dim(true);
            post_event(EVT_UI_PREV);
        }
        break;
    case BTN_EVT_PLAY_PAUSE:
        if (s_state == APP_STATE_PLAYING) {
            post_event(EVT_UI_PLAY_PAUSE);
        }
        break;
    case BTN_EVT_NEXT:
        if (s_state == APP_STATE_PLAYING) {
            ui_set_loading_dim(true);
            post_event(EVT_UI_NEXT);
        }
        break;
    case BTN_EVT_MENU:
        ui_open_menu();
        break;
    }
}

// ============================================================================
// State Transitions
// ============================================================================

static void enter_wifi_setup(void)
{
    ESP_LOGI(TAG, "Entering Wi-Fi Setup (SoftAP) mode");
    s_state = APP_STATE_WIFI_SETUP;
    s_currently_playing = false;
    s_last_image_url[0] = '\0';

    wifi_manager_start_ap();
    web_portal_start(on_web_portal_event);
    ui_set_network_info(WIFI_AP_SSID, "192.168.4.1");
    ui_show_wifi_setup(WIFI_AP_SSID, "192.168.4.1");
}

static void enter_wifi_connecting(void)
{
    ESP_LOGI(TAG, "Connecting to Wi-Fi '%s'", s_cfg.wifi_ssid);
    s_state = APP_STATE_WIFI_CONNECTING;
    ui_show_status("Connexion Wi-Fi...", s_cfg.wifi_ssid);
    wifi_manager_start_sta(s_cfg.wifi_ssid, s_cfg.wifi_pass);
}

static void enter_spotify_auth(const char *reason)
{
    ESP_LOGI(TAG, "Entering Spotify Auth (QR code) mode: %s", reason ? reason : "");
    s_state = APP_STATE_SPOTIFY_AUTH;
    s_currently_playing = false;
    s_last_image_url[0] = '\0';

    char ip[20];
    wifi_manager_get_ip(ip, sizeof(ip));

    char qr_url[96];
    char sub[128];
    if (app_config_has_spotify_app(&s_cfg)) {
        snprintf(qr_url, sizeof(qr_url), "http://%s/auth", ip);
        snprintf(sub, sizeof(sub), "%s\nhttp://%s/auth",
                 reason ? reason : "Scannez pour lier Spotify", ip);
    } else {
        snprintf(qr_url, sizeof(qr_url), "http://%s/", ip);
        snprintf(sub, sizeof(sub), "Client ID manquant\nhttp://%s/", ip);
    }

    ui_show_spotify_qr(qr_url, sub);
}

static void enter_playing(void)
{
    ESP_LOGI(TAG, "Entering Spotify Player mode");
    s_state = APP_STATE_PLAYING;
    s_last_image_url[0] = '\0';
    ui_show_player();
}

// ============================================================================
// Spotify Polling Helper
// ============================================================================

static esp_err_t poll_spotify_once(spotify_playback_t *out_pb, bool clear_dim)
{
    if (s_state != APP_STATE_PLAYING || !wifi_manager_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }

    spotify_playback_t pb;
    esp_err_t err = spotify_get_playback(&pb);
    if (err == SPOTIFY_ERR_AUTH_REQUIRED) {
        ESP_LOGW(TAG, "Spotify token invalid/expired -> showing QR code");
        ui_set_loading_dim(false);
        app_config_clear_spotify_token();
        spotify_client_clear_tokens();
        app_config_load(&s_cfg);
        enter_spotify_auth("Session expirée - Scannez");
        return err;
    }
    if (err != ESP_OK) {
        return err;
    }

    s_currently_playing = pb.has_track && pb.is_playing;
    if (pb.has_track) {
        strlcpy(s_last_track_id, pb.track_id, sizeof(s_last_track_id));
    } else {
        s_last_track_id[0] = '\0';
    }

    if (!pb.has_track) {
        s_last_image_url[0] = '\0';
        ui_set_track_info("", "", false);
    } else if (pb.image_url[0] != '\0' && strcmp(pb.image_url, s_last_image_url) != 0) {
        // Download new cover FIRST, then swap cover + curved title atomically on the same frame
        ESP_LOGI(TAG, "New track: %s - %s", pb.artist_name, pb.track_name);
        size_t jpg_len = 0;
        if (s_jpg_buf && spotify_download_image(pb.image_url, s_jpg_buf, JPG_BUF_MAX_BYTES, &jpg_len) == ESP_OK) {
            if (ui_update_cover_and_track(s_jpg_buf, jpg_len, pb.track_name, pb.artist_name) == ESP_OK) {
                strlcpy(s_last_image_url, pb.image_url, sizeof(s_last_image_url));
            }
        } else {
            ui_set_track_info(pb.track_name, pb.artist_name, true);
        }
    } else {
        // Same cover image (e.g. another track from the same album) -> update title immediately
        ui_set_track_info(pb.track_name, pb.artist_name, true);
    }

    ui_set_playing(s_currently_playing);
    if (clear_dim) {
        ui_set_loading_dim(false);
    }

    if (out_pb) {
        *out_pb = pb;
    }
    return ESP_OK;
}

static void refresh_after_interaction(bool check_play_state, bool expected_play,
                                      const char *prev_track_id)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        vTaskDelay(pdMS_TO_TICKS(INTERACTION_DELAY_MS));
        if (s_state != APP_STATE_PLAYING) {
            return;
        }

        spotify_playback_t pb = { 0 };
        bool is_last = (attempt == 1);
        esp_err_t err = poll_spotify_once(&pb, is_last);
        if (err == SPOTIFY_ERR_AUTH_REQUIRED) {
            return;
        }
        if (err == ESP_OK) {
            bool state_ok = true;
            if (check_play_state) {
                state_ok = (pb.is_playing == expected_play);
            } else if (prev_track_id && prev_track_id[0] != '\0') {
                state_ok = (pb.has_track && strcmp(pb.track_id, prev_track_id) != 0);
            }
            if (state_ok || is_last) {
                ui_set_loading_dim(false);
                return;
            }
            ESP_LOGI(TAG, "Expected state not reached yet, retrying refresh in 1s...");
        } else if (is_last) {
            ui_set_loading_dim(false);
        }
    }
}

// ============================================================================
// Main Application Task
// ============================================================================

static void app_controller_task(void *arg)
{
    (void)arg;
    TickType_t last_poll = 0;

    while (true) {
        app_event_t evt;
        TickType_t wait_ticks = (s_state == APP_STATE_PLAYING) ? pdMS_TO_TICKS(200) : portMAX_DELAY;

        if (xQueueReceive(s_evt_queue, &evt, wait_ticks) == pdTRUE) {
            switch (evt) {
            case EVT_WIFI_CONNECTED: {
                char ip[20];
                wifi_manager_get_ip(ip, sizeof(ip));
                ui_set_network_info(s_cfg.wifi_ssid, ip);
                web_portal_start(on_web_portal_event);

                app_config_load(&s_cfg);
                spotify_client_update_config(&s_cfg);

                if (app_config_has_spotify_app(&s_cfg) && app_config_has_spotify_token(&s_cfg)) {
                    enter_playing();
                    poll_spotify_once(NULL, true);
                    last_poll = xTaskGetTickCount();
                } else {
                    enter_spotify_auth("Scannez pour lier Spotify");
                }
                break;
            }

            case EVT_WIFI_FAILED:
                ui_show_status("Échec Wi-Fi", "Passage en mode configuration...");
                vTaskDelay(pdMS_TO_TICKS(1500));
                enter_wifi_setup();
                break;

            case EVT_WIFI_AP_STARTED:
                break;

            case EVT_PORTAL_WIFI_SAVED:
                // Let the HTTP response finish flushing to the phone before dropping SoftAP
                vTaskDelay(pdMS_TO_TICKS(1200));
                app_config_load(&s_cfg);
                spotify_client_update_config(&s_cfg);
                enter_wifi_connecting();
                break;

            case EVT_PORTAL_SPOTIFY_CONNECTED:
                app_config_load(&s_cfg);
                spotify_client_update_config(&s_cfg);
                enter_playing();
                poll_spotify_once(NULL, true);
                last_poll = xTaskGetTickCount();
                break;

            case EVT_PORTAL_SPOTIFY_CFG_SAVED:
                app_config_load(&s_cfg);
                spotify_client_update_config(&s_cfg);
                if (s_state == APP_STATE_SPOTIFY_AUTH) {
                    enter_spotify_auth("Scannez pour lier Spotify");
                }
                break;

            case EVT_UI_PLAY_PAUSE:
                if (s_state == APP_STATE_PLAYING) {
                    bool target_play = !s_currently_playing;
                    s_currently_playing = target_play;
                    ui_set_playing(target_play);

                    esp_err_t err = target_play ? spotify_play() : spotify_pause();
                    if (err == SPOTIFY_ERR_AUTH_REQUIRED) {
                        app_config_clear_spotify_token();
                        spotify_client_clear_tokens();
                        enter_spotify_auth("Session expirée - Scannez");
                    } else if (err == ESP_OK) {
                        refresh_after_interaction(true, target_play, NULL);
                        last_poll = xTaskGetTickCount();
                    }
                }
                break;

            case EVT_UI_NEXT:
                if (s_state == APP_STATE_PLAYING) {
                    char prev_id[64];
                    strlcpy(prev_id, s_last_track_id, sizeof(prev_id));

                    esp_err_t err = spotify_next_track();
                    if (err == SPOTIFY_ERR_AUTH_REQUIRED) {
                        ui_set_loading_dim(false);
                        app_config_clear_spotify_token();
                        spotify_client_clear_tokens();
                        enter_spotify_auth("Session expirée - Scannez");
                    } else if (err == ESP_OK) {
                        refresh_after_interaction(false, false, prev_id);
                        last_poll = xTaskGetTickCount();
                    } else {
                        ui_set_loading_dim(false);
                    }
                }
                break;

            case EVT_UI_PREV:
                if (s_state == APP_STATE_PLAYING) {
                    char prev_id[64];
                    strlcpy(prev_id, s_last_track_id, sizeof(prev_id));

                    esp_err_t err = spotify_prev_track();
                    if (err == SPOTIFY_ERR_AUTH_REQUIRED) {
                        ui_set_loading_dim(false);
                        app_config_clear_spotify_token();
                        spotify_client_clear_tokens();
                        enter_spotify_auth("Session expirée - Scannez");
                    } else if (err == ESP_OK) {
                        refresh_after_interaction(false, false, prev_id);
                        last_poll = xTaskGetTickCount();
                    } else {
                        ui_set_loading_dim(false);
                    }
                }
                break;

            case EVT_UI_CHANGE_SPOTIFY:
                ESP_LOGI(TAG, "User requested Spotify account change");
                ui_set_loading_dim(false);
                app_config_clear_spotify_token();
                spotify_client_clear_tokens();
                app_config_load(&s_cfg);
                if (wifi_manager_is_connected()) {
                    enter_spotify_auth("Nouveau compte Spotify");
                } else {
                    enter_wifi_setup();
                }
                break;

            case EVT_UI_CONFIG_SPOTIFY_URL:
                ESP_LOGI(TAG, "User requested Spotify URL / Client ID config");
                ui_set_loading_dim(false);
                if (wifi_manager_is_connected()) {
                    char ip[20];
                    char cfg_url[64];
                    char sub[96];
                    wifi_manager_get_ip(ip, sizeof(ip));
                    snprintf(cfg_url, sizeof(cfg_url), "http://%s/", ip);
                    snprintf(sub, sizeof(sub), "Modifier URL / Client ID\n%s", cfg_url);
                    s_state = APP_STATE_SPOTIFY_AUTH;
                    ui_show_spotify_qr(cfg_url, sub);
                } else {
                    enter_wifi_setup();
                }
                break;

            case EVT_UI_CHANGE_WIFI:
                ESP_LOGI(TAG, "User requested Wi-Fi reconfiguration");
                ui_set_loading_dim(false);
                enter_wifi_setup();
                break;

            case EVT_UI_ROTATE_DISPLAY:
                s_cfg.display_rot_deg = (uint16_t)((s_cfg.display_rot_deg + 90) % 360);
                ESP_LOGI(TAG, "User rotated display to %u deg", s_cfg.display_rot_deg);
                app_config_save_display_rot(s_cfg.display_rot_deg);
                ui_set_rotation_deg(s_cfg.display_rot_deg);
                break;
            }
        }

        if (s_state == APP_STATE_PLAYING) {
            TickType_t poll_interval = s_currently_playing
                                       ? pdMS_TO_TICKS(POLL_INTERVAL_PLAYING_MS)
                                       : pdMS_TO_TICKS(POLL_INTERVAL_IDLE_MS);
            TickType_t now = xTaskGetTickCount();
            if ((now - last_poll) >= poll_interval) {
                poll_spotify_once(NULL, true);
                last_poll = xTaskGetTickCount();
            }
        }
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== Spotify Tourne-Disque ESP32-S3 ===");

    ESP_ERROR_CHECK(app_config_init());
    ESP_ERROR_CHECK(app_config_load(&s_cfg));

    s_jpg_buf = heap_caps_malloc(JPG_BUF_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_jpg_buf) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM JPEG buffer");
    }

    s_evt_queue = xQueueCreate(16, sizeof(app_event_t));

    // Initialize AMOLED display, touch & LVGL UI
    ESP_ERROR_CHECK(display_driver_init(NULL, NULL));
    ESP_ERROR_CHECK(ui_manager_init(on_ui_action));
    ui_set_rotation_deg(s_cfg.display_rot_deg);
    ui_show_status("Spotify Tourne-Disque", "Initialisation...");

    // Initialize optional mechanical switches (PREV/PLAY/NEXT wired to GND)
    buttons_init(on_button_event);

    spotify_client_init(&s_cfg);
    ESP_ERROR_CHECK(wifi_manager_init(on_wifi_event));

    // Start controller task on Core 1 so HTTPS/TLS Spotify polling never stalls LVGL on Core 0
    xTaskCreatePinnedToCore(app_controller_task, "app_ctrl", 12288, NULL, 5, NULL, 1);

    // Boot decision: STA if Wi-Fi configured, otherwise SoftAP captive portal
    if (app_config_has_wifi(&s_cfg)) {
        enter_wifi_connecting();
    } else {
        enter_wifi_setup();
    }
}

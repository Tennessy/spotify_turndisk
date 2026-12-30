#include "ui_manager.h"

#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "jpeg_decoder.h"
#include "lvgl.h"
#include "sdkconfig.h"

static const char *TAG = "ui_mgr";

// Max decoded RGB565 cover buffer in PSRAM (supports up to 640x640 = 819 KB)
#define COVER_BUF_MAX_W   640
#define COVER_BUF_MAX_H   640
#define COVER_BUF_BYTES   (COVER_BUF_MAX_W * COVER_BUF_MAX_H * sizeof(uint16_t))

// Vinyl rotation speed: 30ms tick, +4 tenths of degree/tick -> ~13.3 deg/s (~27s per revolution)
#define SPIN_TIMER_MS     30
#define SPIN_STEP_TENTHS  4

static ui_action_cb_t s_action_cb = NULL;

// Screens
static lv_obj_t *s_scr_status = NULL;
static lv_obj_t *s_scr_qr = NULL;
static lv_obj_t *s_scr_player = NULL;
static lv_obj_t *s_scr_menu = NULL;
static lv_obj_t *s_prev_scr = NULL;

// Status screen widgets
static lv_obj_t *s_lbl_status_title = NULL;
static lv_obj_t *s_lbl_status_sub = NULL;

// QR screen widgets
static lv_obj_t *s_lbl_qr_title = NULL;
static lv_obj_t *s_qr_widget = NULL;
static lv_obj_t *s_lbl_qr_sub = NULL;

// Player screen widgets
static lv_obj_t *s_img_cover = NULL;
static lv_obj_t *s_spindle_outer = NULL;
static lv_obj_t *s_spindle_inner = NULL;
static lv_obj_t *s_pause_badge = NULL;
static lv_obj_t *s_lbl_idle = NULL;
static lv_timer_t *s_spin_timer = NULL;

// Menu screen widgets
static lv_obj_t *s_lbl_menu_net = NULL;

// Decoded cover image state
static uint8_t *s_cover_rgb565 = NULL;
static lv_image_dsc_t s_cover_dsc = { 0 };
static bool s_has_cover = false;
static bool s_is_playing = false;
static int32_t s_angle_tenths = 0;
static bool s_gesture_handled = false;

static char s_net_ssid[36] = "";
static char s_net_ip[20] = "";

// ============================================================================
// Spin Animation Timer
// ============================================================================

static void spin_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_is_playing || !s_has_cover || lv_screen_active() != s_scr_player) {
        return;
    }

    s_angle_tenths = (s_angle_tenths + SPIN_STEP_TENTHS) % 3600;
    lv_image_set_rotation(s_img_cover, s_angle_tenths);
}

// ============================================================================
// Touch & Menu Callbacks
// ============================================================================

static void open_config_menu(void)
{
    s_prev_scr = lv_screen_active();
    if (s_lbl_menu_net) {
        char buf[64];
        if (s_net_ip[0] != '\0') {
            snprintf(buf, sizeof(buf), "%s  |  %s", s_net_ssid, s_net_ip);
        } else {
            snprintf(buf, sizeof(buf), "Non connecté");
        }
        lv_label_set_text(s_lbl_menu_net, buf);
    }
    lv_screen_load(s_scr_menu);
}

static void player_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        s_gesture_handled = false;
    } else if (code == LV_EVENT_GESTURE) {
        lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
        if (dir == LV_DIR_LEFT) {
            s_gesture_handled = true;
            ESP_LOGI(TAG, "Gesture: SWIPE LEFT -> Next track");
            if (s_action_cb) {
                s_action_cb(UI_ACTION_NEXT_TRACK);
            }
        } else if (dir == LV_DIR_RIGHT) {
            s_gesture_handled = true;
            ESP_LOGI(TAG, "Gesture: SWIPE RIGHT -> Prev track");
            if (s_action_cb) {
                s_action_cb(UI_ACTION_PREV_TRACK);
            }
        }
    } else if (code == LV_EVENT_LONG_PRESSED) {
        s_gesture_handled = true;
        ESP_LOGI(TAG, "Gesture: LONG PRESS -> Open config menu");
        open_config_menu();
    } else if (code == LV_EVENT_SHORT_CLICKED) {
        if (!s_gesture_handled) {
            ESP_LOGI(TAG, "Gesture: TAP -> Toggle Play/Pause");
            if (s_action_cb) {
                s_action_cb(UI_ACTION_TOGGLE_PLAY_PAUSE);
            }
        }
    }
}

static void qr_long_press_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED) {
        open_config_menu();
    }
}

static void menu_btn_spotify_cb(lv_event_t *e)
{
    (void)e;
    if (s_action_cb) {
        s_action_cb(UI_ACTION_CHANGE_SPOTIFY);
    }
}

static void menu_btn_wifi_cb(lv_event_t *e)
{
    (void)e;
    if (s_action_cb) {
        s_action_cb(UI_ACTION_CHANGE_WIFI);
    }
}

static void menu_btn_back_cb(lv_event_t *e)
{
    (void)e;
    if (s_prev_scr && s_prev_scr != s_scr_menu) {
        lv_screen_load(s_prev_scr);
    } else {
        lv_screen_load(s_scr_player);
    }
}

// ============================================================================
// Screen Builders
// ============================================================================

static lv_obj_t *create_dark_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    return scr;
}

static lv_obj_t *create_menu_button(lv_obj_t *parent, const char *text, uint32_t bg_hex,
                                    lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, 290, 58);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, (bg_hex == 0x1DB954) ? lv_color_hex(0x000000) : lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_18, 0);
    lv_obj_center(lbl);
    return btn;
}

static void build_screens(void)
{
    // 1. Status Screen
    s_scr_status = create_dark_screen();
    lv_obj_add_event_cb(s_scr_status, qr_long_press_cb, LV_EVENT_LONG_PRESSED, NULL);

    s_lbl_status_title = lv_label_create(s_scr_status);
    lv_label_set_text(s_lbl_status_title, "Spotify Tourne-Disque");
    lv_obj_set_style_text_color(s_lbl_status_title, lv_color_hex(0x1DB954), 0);
    lv_obj_set_style_text_font(s_lbl_status_title, &lv_font_montserrat_22, 0);
    lv_obj_set_width(s_lbl_status_title, 360);
    lv_obj_set_style_text_align(s_lbl_status_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_status_title, LV_ALIGN_CENTER, 0, -24);

    s_lbl_status_sub = lv_label_create(s_scr_status);
    lv_label_set_text(s_lbl_status_sub, "Démarrage...");
    lv_obj_set_style_text_color(s_lbl_status_sub, lv_color_hex(0xB3B3B3), 0);
    lv_obj_set_style_text_font(s_lbl_status_sub, &lv_font_montserrat_18, 0);
    lv_obj_set_width(s_lbl_status_sub, 340);
    lv_obj_set_style_text_align(s_lbl_status_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_status_sub, LV_ALIGN_CENTER, 0, 26);

    // 2. QR Code Screen (used for both Wi-Fi AP & Spotify OAuth)
    s_scr_qr = create_dark_screen();
    lv_obj_add_event_cb(s_scr_qr, qr_long_press_cb, LV_EVENT_LONG_PRESSED, NULL);

    s_lbl_qr_title = lv_label_create(s_scr_qr);
    lv_label_set_text(s_lbl_qr_title, "Connexion Spotify");
    lv_obj_set_style_text_color(s_lbl_qr_title, lv_color_hex(0x1DB954), 0);
    lv_obj_set_style_text_font(s_lbl_qr_title, &lv_font_montserrat_22, 0);
    lv_obj_align(s_lbl_qr_title, LV_ALIGN_TOP_MID, 0, 48);

    // White padded container so cameras easily detect QR quiet zone on black AMOLED
    lv_obj_t *qr_box = lv_obj_create(s_scr_qr);
    lv_obj_set_size(qr_box, 236, 236);
    lv_obj_set_style_bg_color(qr_box, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_radius(qr_box, 16, 0);
    lv_obj_set_style_border_width(qr_box, 0, 0);
    lv_obj_set_style_pad_all(qr_box, 12, 0);
    lv_obj_clear_flag(qr_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(qr_box);

    s_qr_widget = lv_qrcode_create(qr_box);
    lv_qrcode_set_size(s_qr_widget, 212);
    lv_qrcode_set_dark_color(s_qr_widget, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(s_qr_widget, lv_color_hex(0xFFFFFF));
    lv_obj_center(s_qr_widget);

    s_lbl_qr_sub = lv_label_create(s_scr_qr);
    lv_label_set_text(s_lbl_qr_sub, "");
    lv_obj_set_style_text_color(s_lbl_qr_sub, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_lbl_qr_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_lbl_qr_sub, 320);
    lv_obj_set_style_text_align(s_lbl_qr_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_qr_sub, LV_ALIGN_BOTTOM_MID, 0, -48);

    // 3. Turntable Player Screen
    s_scr_player = create_dark_screen();
    lv_obj_add_event_cb(s_scr_player, player_event_cb, LV_EVENT_ALL, NULL);

    s_img_cover = lv_image_create(s_scr_player);
    lv_obj_center(s_img_cover);
    lv_obj_add_flag(s_img_cover, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_img_cover, LV_OBJ_FLAG_CLICKABLE);

    // Vinyl center label / spindle hole overlay
    s_spindle_outer = lv_obj_create(s_scr_player);
    lv_obj_set_size(s_spindle_outer, 64, 64);
    lv_obj_set_style_radius(s_spindle_outer, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_spindle_outer, lv_color_hex(0x181818), 0);
    lv_obj_set_style_bg_opa(s_spindle_outer, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_spindle_outer, lv_color_hex(0x444444), 0);
    lv_obj_set_style_border_width(s_spindle_outer, 3, 0);
    lv_obj_clear_flag(s_spindle_outer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_spindle_outer);

    s_spindle_inner = lv_obj_create(s_spindle_outer);
    lv_obj_set_size(s_spindle_inner, 18, 18);
    lv_obj_set_style_radius(s_spindle_inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_spindle_inner, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_color(s_spindle_inner, lv_color_hex(0x888888), 0);
    lv_obj_set_style_border_width(s_spindle_inner, 2, 0);
    lv_obj_clear_flag(s_spindle_inner, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_spindle_inner);

    // Subtle Pause indicator shown when paused
    s_pause_badge = lv_obj_create(s_scr_player);
    lv_obj_set_size(s_pause_badge, 84, 84);
    lv_obj_set_style_radius(s_pause_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pause_badge, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_pause_badge, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_pause_badge, 0, 0);
    lv_obj_clear_flag(s_pause_badge, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_pause_badge);

    lv_obj_t *pause_lbl = lv_label_create(s_pause_badge);
    lv_label_set_text(pause_lbl, LV_SYMBOL_PAUSE);
    lv_obj_set_style_text_color(pause_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(pause_lbl, &lv_font_montserrat_28, 0);
    lv_obj_center(pause_lbl);
    lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);

    // Idle label when Spotify has no active playback
    s_lbl_idle = lv_label_create(s_scr_player);
    lv_label_set_text(s_lbl_idle, "En attente de lecture\nSpotify...");
    lv_obj_set_style_text_color(s_lbl_idle, lv_color_hex(0xB3B3B3), 0);
    lv_obj_set_style_text_font(s_lbl_idle, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_align(s_lbl_idle, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(s_lbl_idle, 340);
    lv_obj_align(s_lbl_idle, LV_ALIGN_CENTER, 0, 72);

    // 4. Configuration Menu Screen
    s_scr_menu = create_dark_screen();

    lv_obj_t *menu_title = lv_label_create(s_scr_menu);
    lv_label_set_text(menu_title, "Configuration");
    lv_obj_set_style_text_color(menu_title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(menu_title, &lv_font_montserrat_22, 0);
    lv_obj_align(menu_title, LV_ALIGN_TOP_MID, 0, 52);

    lv_obj_t *col = lv_obj_create(s_scr_menu);
    lv_obj_set_size(col, 320, 230);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(col, 0, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 16, 0);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(col);

    create_menu_button(col, "Changer compte Spotify", 0x1DB954, menu_btn_spotify_cb);
    create_menu_button(col, "Changer de Wi-Fi", 0x2E2E2E, menu_btn_wifi_cb);
    create_menu_button(col, "Retour", 0x1A1A1A, menu_btn_back_cb);

    s_lbl_menu_net = lv_label_create(s_scr_menu);
    lv_label_set_text(s_lbl_menu_net, "");
    lv_obj_set_style_text_color(s_lbl_menu_net, lv_color_hex(0x888888), 0);
    lv_obj_set_style_text_font(s_lbl_menu_net, &lv_font_montserrat_14, 0);
    lv_obj_align(s_lbl_menu_net, LV_ALIGN_BOTTOM_MID, 0, -48);

    // Spin animation timer
    s_spin_timer = lv_timer_create(spin_timer_cb, SPIN_TIMER_MS, NULL);
}

// ============================================================================
// Public API
// ============================================================================

esp_err_t ui_manager_init(ui_action_cb_t action_cb)
{
    s_action_cb = action_cb;

    s_cover_rgb565 = heap_caps_malloc(COVER_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_cover_rgb565) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM cover buffer (%u bytes)", (unsigned)COVER_BUF_BYTES);
        return ESP_ERR_NO_MEM;
    }

    if (lvgl_port_lock(0)) {
        build_screens();
        lv_screen_load(s_scr_status);
        lvgl_port_unlock();
    }

    return ESP_OK;
}

void ui_show_status(const char *title, const char *subtitle)
{
    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_lbl_status_title, title ? title : "");
        lv_label_set_text(s_lbl_status_sub, subtitle ? subtitle : "");
        lv_screen_load(s_scr_status);
        lvgl_port_unlock();
    }
}

void ui_show_wifi_setup(const char *ap_ssid, const char *ip_str)
{
    char qr_payload[96];
    snprintf(qr_payload, sizeof(qr_payload), "WIFI:T:nopass;S:%s;;", ap_ssid);

    char sub[96];
    snprintf(sub, sizeof(sub), "Wi-Fi : %s\nhttp://%s", ap_ssid, ip_str);

    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_lbl_qr_title, "Config Wi-Fi");
        lv_qrcode_update(s_qr_widget, qr_payload, strlen(qr_payload));
        lv_label_set_text(s_lbl_qr_sub, sub);
        lv_screen_load(s_scr_qr);
        lvgl_port_unlock();
    }
}

void ui_show_spotify_qr(const char *auth_url, const char *subtitle)
{
    if (lvgl_port_lock(0)) {
        lv_label_set_text(s_lbl_qr_title, "Connexion Spotify");
        lv_qrcode_update(s_qr_widget, auth_url, strlen(auth_url));
        lv_label_set_text(s_lbl_qr_sub, subtitle ? subtitle : auth_url);
        lv_screen_load(s_scr_qr);
        lvgl_port_unlock();
    }
}

void ui_show_player(void)
{
    if (lvgl_port_lock(0)) {
        lv_screen_load(s_scr_player);
        lvgl_port_unlock();
    }
}

esp_err_t ui_update_cover_jpeg(const uint8_t *jpg_data, size_t jpg_len)
{
    if (!jpg_data || jpg_len == 0 || !s_cover_rgb565) {
        return ESP_ERR_INVALID_ARG;
    }

    // Decode into a temporary PSRAM buffer first so LVGL never reads half-decoded pixels
    uint8_t *tmp_buf = heap_caps_malloc(COVER_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp_buf) {
        return ESP_ERR_NO_MEM;
    }

    esp_jpeg_image_cfg_t jpeg_cfg = {
        .indata = (uint8_t *)jpg_data,
        .indata_size = jpg_len,
        .outbuf = tmp_buf,
        .outbuf_size = COVER_BUF_BYTES,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {
            .swap_color_bytes = 0, // LVGL expects native little-endian RGB565
        },
    };

    esp_jpeg_image_output_t outimg = { 0 };
    esp_err_t err = esp_jpeg_decode(&jpeg_cfg, &outimg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "JPEG decode failed: %s", esp_err_to_name(err));
        free(tmp_buf);
        return err;
    }

    ESP_LOGI(TAG, "Decoded cover: %dx%d", outimg.width, outimg.height);

    if (lvgl_port_lock(0)) {
        size_t img_bytes = (size_t)outimg.width * (size_t)outimg.height * sizeof(uint16_t);
        memcpy(s_cover_rgb565, tmp_buf, img_bytes);

        s_cover_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_cover_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_cover_dsc.header.w = outimg.width;
        s_cover_dsc.header.h = outimg.height;
        s_cover_dsc.header.stride = outimg.width * sizeof(uint16_t);
        s_cover_dsc.data_size = img_bytes;
        s_cover_dsc.data = s_cover_rgb565;

        lv_image_set_src(s_img_cover, &s_cover_dsc);
        lv_image_set_pivot(s_img_cover, outimg.width / 2, outimg.height / 2);

        // Scale cover to fill the 466x466 round AMOLED
        uint32_t min_dim = (outimg.width < outimg.height) ? outimg.width : outimg.height;
        if (min_dim > 0) {
            uint32_t scale = ((uint32_t)CONFIG_BOARD_LCD_H_RES * 256U) / min_dim + 2;
            lv_image_set_scale(s_img_cover, scale);
        }

        lv_obj_clear_flag(s_img_cover, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_lbl_idle, LV_OBJ_FLAG_HIDDEN);
        s_has_cover = true;
        lvgl_port_unlock();
    }

    free(tmp_buf);
    return ESP_OK;
}

void ui_set_playing(bool is_playing)
{
    s_is_playing = is_playing;
    if (lvgl_port_lock(0)) {
        if (!s_has_cover) {
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
        } else if (is_playing) {
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
}

void ui_set_track_info(const char *track_name, const char *artist_name, bool has_track)
{
    (void)track_name;
    (void)artist_name;
    if (lvgl_port_lock(0)) {
        if (!has_track) {
            s_has_cover = false;
            s_is_playing = false;
            lv_obj_add_flag(s_img_cover, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_lbl_idle, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
}

void ui_set_network_info(const char *ssid, const char *ip_str)
{
    strlcpy(s_net_ssid, ssid ? ssid : "", sizeof(s_net_ssid));
    strlcpy(s_net_ip, ip_str ? ip_str : "", sizeof(s_net_ip));
}

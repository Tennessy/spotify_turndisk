#include "ui_manager.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "jpeg_decoder.h"
#include "lvgl.h"
#include "sdkconfig.h"

static const char *TAG = "ui_mgr";

// Display & baked vinyl texture size (466x466 RGB565 = ~434 KB in PSRAM)
#define VINYL_W               CONFIG_BOARD_LCD_H_RES
#define VINYL_H               CONFIG_BOARD_LCD_V_RES
#define VINYL_BUF_BYTES       (VINYL_W * VINYL_H * sizeof(uint16_t))

// Max temporary decode buffer for JPEG cover (supports up to 640x640 = 819 KB)
#define JPEG_OUT_MAX_BYTES    (640 * 640 * sizeof(uint16_t))

// Vinyl rotation speed: calm, smooth slow spin (~45s / rev)
#define SPIN_DEG_PER_SEC      8.0

// Vinyl geometry (screen is 466x466, radius 233 px)
#define VINYL_HOLE_SIZE       54
#define VINYL_COLLAR_SIZE     126
#define VINYL_TEXT_RADIUS     216
#define VINYL_TEXT_RING_SIZE  466
#define VINYL_TEXT_RING_W     34

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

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
static lv_obj_t *s_vinyl_view = NULL;
static lv_obj_t *s_spindle_outer = NULL;
static lv_obj_t *s_spindle_inner = NULL;
static lv_obj_t *s_dim_overlay = NULL;
static lv_obj_t *s_pause_badge = NULL;
static lv_obj_t *s_lbl_idle = NULL;
static lv_display_t *s_disp = NULL;

// Menu screen widgets
static lv_obj_t *s_lbl_menu_net = NULL;
static lv_obj_t *s_lbl_btn_rotate = NULL;

// Pre-baked 466x466 vinyl buffers in PSRAM:
//   s_cover_base_rgb565: scaled cover + symmetric rings/hole (no text)
//   s_cover_rgb565:      s_cover_base_rgb565 + pre-baked curved song title
static uint16_t *s_cover_base_rgb565 = NULL;
static uint16_t *s_cover_rgb565 = NULL;

// Precomputed horizontal circle spans per row to skip corners outside the round AMOLED
static int16_t s_row_x_start[VINYL_H];
static int16_t s_row_x_end[VINYL_H];

// Scratch draw buffer for LVGL glyph bitmap extraction (used once per track change)
static lv_draw_buf_t *s_glyph_buf = NULL;

static bool s_has_cover = false;
static bool s_is_playing = false;
static double s_angle_deg = 0.0;
static int64_t s_last_frame_us = 0;
static int64_t s_fps_window_start_us = 0;
static uint32_t s_fps_frame_count = 0;
static char s_current_track[128] = "";
static char s_current_artist[128] = "";
static bool s_gesture_handled = false;

static char s_net_ssid[36] = "";
static char s_net_ip[20] = "";

// ============================================================================
// Geometry & Fast Text Baker (runs only when cover or track title changes)
// ============================================================================

static void init_circle_spans(void)
{
    const float cx = VINYL_W * 0.5f;
    const float cy = VINYL_H * 0.5f;
    const float r = VINYL_W * 0.5f;
    const float r2 = r * r;

    for (int y = 0; y < VINYL_H; y++) {
        float dy = (float)y + 0.5f - cy;
        float rem = r2 - dy * dy;
        if (rem <= 0.0f) {
            s_row_x_start[y] = VINYL_W;
            s_row_x_end[y] = -1;
        } else {
            float dx = sqrtf(rem);
            int x0 = (int)floorf(cx - dx);
            int x1 = (int)ceilf(cx + dx);
            if (x0 < 0) x0 = 0;
            if (x1 >= VINYL_W) x1 = VINYL_W - 1;
            s_row_x_start[y] = (int16_t)x0;
            s_row_x_end[y] = (int16_t)x1;
        }
    }
}

static inline uint16_t blend_rgb565(uint16_t dst, uint16_t src, uint8_t alpha)
{
    if (alpha == 0) {
        return dst;
    }
    if (alpha >= 255) {
        return src;
    }
    uint32_t dr = (dst >> 11) & 0x1F;
    uint32_t dg = (dst >> 5) & 0x3F;
    uint32_t db = dst & 0x1F;
    uint32_t sr = (src >> 11) & 0x1F;
    uint32_t sg = (src >> 5) & 0x3F;
    uint32_t sb = src & 0x1F;
    uint32_t a = alpha;
    uint32_t ia = 255U - a;
    uint32_t r = (sr * a + dr * ia + 127U) / 255U;
    uint32_t g = (sg * a + dg * ia + 127U) / 255U;
    uint32_t b = (sb * a + db * ia + 127U) / 255U;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline uint8_t coverage_from_dist(float d)
{
    // Smooth 1-pixel anti-aliased edge: 1.0 inside (d <= -0.5), 0.0 outside (d >= +0.5)
    float t = 0.5f - d;
    if (t <= 0.0f) return 0;
    if (t >= 1.0f) return 255;
    return (uint8_t)(t * 255.0f + 0.5f);
}

static uint32_t utf8_next_char(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    if (*s == 0) {
        return 0;
    }
    uint32_t cp;
    if (s[0] < 0x80) {
        cp = s[0];
        *p += 1;
    } else if ((s[0] & 0xE0) == 0xC0 && s[1] != 0) {
        cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        *p += 2;
    } else if ((s[0] & 0xF0) == 0xE0 && s[1] != 0 && s[2] != 0) {
        cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *p += 3;
    } else if ((s[0] & 0xF8) == 0xF0 && s[1] != 0 && s[2] != 0 && s[3] != 0) {
        cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
             ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *p += 4;
    } else {
        cp = '?';
        *p += 1;
    }
    return cp;
}

static uint8_t sample_glyph_alpha(const lv_font_glyph_dsc_t *g, const lv_draw_buf_t *draw_bmp,
                                  int gx, int gy)
{
    if (gx < 0 || gy < 0 || gx >= g->box_w || gy >= g->box_h) {
        return 0;
    }
    // lv_font_get_bitmap_fmt_txt always writes A8 packed with width-derived stride,
    // without modifying draw_bmp->header.stride.
    uint32_t stride = lv_draw_buf_width_to_stride(g->box_w, LV_COLOR_FORMAT_A8);
    return draw_bmp->data[gy * stride + gx];
}

static uint8_t sample_glyph_bilinear(const lv_font_glyph_dsc_t *g, const lv_draw_buf_t *draw_bmp,
                                     float lx, float ly)
{
    float fx = lx - 0.5f;
    float fy = ly - 0.5f;
    int x0 = (int)floorf(fx);
    int y0 = (int)floorf(fy);
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;

    float a00 = (float)sample_glyph_alpha(g, draw_bmp, x0, y0);
    float a10 = (float)sample_glyph_alpha(g, draw_bmp, x0 + 1, y0);
    float a01 = (float)sample_glyph_alpha(g, draw_bmp, x0, y0 + 1);
    float a11 = (float)sample_glyph_alpha(g, draw_bmp, x0 + 1, y0 + 1);

    float top = a00 + (a10 - a00) * tx;
    float bot = a01 + (a11 - a01) * tx;
    float val = top + (bot - top) * ty;
    if (val <= 0.0f) return 0;
    if (val >= 255.0f) return 255;
    return (uint8_t)(val + 0.5f);
}

static void render_arc_text(const char *text, float center_angle_rad, float max_arc_rad, uint16_t color_rgb565)
{
    if (!text || text[0] == '\0' || !s_glyph_buf) {
        return;
    }

    const lv_font_t *font = &lv_font_montserrat_22;
    const float cx = VINYL_W * 0.5f;
    const float cy = VINYL_H * 0.5f;
    const float r_ring_in = (float)(VINYL_TEXT_RING_SIZE * 0.5f - VINYL_TEXT_RING_W);
    const float r_band_center = (r_ring_in + (float)(VINYL_W * 0.5f)) * 0.5f;
    const float text_r = r_band_center;

    // 1. Measure total arc advance so text is centered cleanly at center_angle_rad
    float total_adv = 0.0f;
    const char *scan = text;
    uint32_t ch = utf8_next_char(&scan);
    while (ch != 0) {
        const char *peek = scan;
        uint32_t next_ch = utf8_next_char(&peek);
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(font, &g, ch, next_ch)) {
            total_adv += (float)g.adv_w;
        }
        ch = next_ch;
        scan = peek;
    }

    if (total_adv <= 0.0f) {
        return;
    }

    float max_adv = max_arc_rad * text_r;
    if (total_adv > max_adv) {
        total_adv = max_adv;
    }

    float cur_arc = center_angle_rad - (total_adv * 0.5f) / text_r;
    // Cap height of Montserrat 22 is ~16 px above baseline (outward from center)
    float baseline_r = r_band_center - 8.0f;

    // 2. Render each glyph rotated tangentially into s_cover_rgb565
    scan = text;
    ch = utf8_next_char(&scan);
    float used_adv = 0.0f;

    while (ch != 0) {
        const char *peek = scan;
        uint32_t next_ch = utf8_next_char(&peek);

        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(font, &g, ch, next_ch)) {
            if (used_adv + (float)g.adv_w > max_adv) {
                break;
            }

            float char_center_arc = cur_arc + ((float)g.adv_w * 0.5f) / text_r;
            if (g.box_w > 0 && g.box_h > 0) {
                const void *bmp_ret = lv_font_get_glyph_bitmap(&g, s_glyph_buf);
                if (bmp_ret) {
                    const lv_draw_buf_t *draw_bmp = (const lv_draw_buf_t *)bmp_ret;

                    float theta = char_center_arc + (float)(M_PI * 0.5);
                    float ct = cosf(theta);
                    float st = sinf(theta);

                    float anchor_x = cx + baseline_r * cosf(char_center_arc);
                    float anchor_y = cy + baseline_r * sinf(char_center_arc);

                    float glyph_cx = (float)g.ofs_x + (float)g.box_w * 0.5f - (float)g.adv_w * 0.5f;
                    float glyph_cy = -((float)g.ofs_y + (float)g.box_h * 0.5f);

                    float half_w = (float)g.box_w * 0.5f + 2.0f;
                    float half_h = (float)g.box_h * 0.5f + 2.0f;
                    float bound = sqrtf(half_w * half_w + half_h * half_h);

                    float world_gcx = anchor_x + glyph_cx * ct - glyph_cy * st;
                    float world_gcy = anchor_y + glyph_cx * st + glyph_cy * ct;

                    int x0 = (int)floorf(world_gcx - bound);
                    int x1 = (int)ceilf(world_gcx + bound);
                    int y0 = (int)floorf(world_gcy - bound);
                    int y1 = (int)ceilf(world_gcy + bound);
                    if (x0 < 0) x0 = 0;
                    if (y0 < 0) y0 = 0;
                    if (x1 >= VINYL_W) x1 = VINYL_W - 1;
                    if (y1 >= VINYL_H) y1 = VINYL_H - 1;

                    float bw_half = (float)g.box_w * 0.5f;
                    float bh_half = (float)g.box_h * 0.5f;

                    for (int py = y0; py <= y1; py++) {
                        float dy = (float)py + 0.5f - world_gcy;
                        uint16_t *dst_row = s_cover_rgb565 + py * VINYL_W;
                        for (int px = x0; px <= x1; px++) {
                            float dx = (float)px + 0.5f - world_gcx;
                            float lx = dx * ct + dy * st + bw_half;
                            float ly = -dx * st + dy * ct + bh_half;
                            if (lx >= -0.5f && ly >= -0.5f &&
                                lx <= (float)g.box_w + 0.5f && ly <= (float)g.box_h + 0.5f) {
                                uint8_t a = sample_glyph_bilinear(&g, draw_bmp, lx, ly);
                                if (a > 0) {
                                    dst_row[px] = blend_rgb565(dst_row[px], color_rgb565, a);
                                }
                            }
                        }
                    }
                }
            }

            cur_arc += (float)g.adv_w / text_r;
            used_adv += (float)g.adv_w;
        }

        ch = next_ch;
        scan = peek;
    }
}

static void bake_track_text_into_cover(void)
{
    if (!s_cover_base_rgb565 || !s_cover_rgb565) {
        return;
    }

    memcpy(s_cover_rgb565, s_cover_base_rgb565, VINYL_BUF_BYTES);

    const float half_arc_rad = (float)(160.0 * M_PI / 180.0);
    // Track title at top (-90 deg) in pure white
    render_arc_text(s_current_track, -(float)(M_PI * 0.5), half_arc_rad, 0xFFFF);
    // Artist name opposite at bottom (+90 deg) in soft light grey (#D0D0D0)
    render_arc_text(s_current_artist, (float)(M_PI * 0.5), half_arc_rad, 0xCE79);
}

// ============================================================================
// Direct Fixed-Point (16.16) Circular Rotator into LVGL DMA Strip
// ============================================================================

static void draw_vinyl_cb(lv_event_t *e)
{
    if (!s_has_cover || !s_cover_rgb565) {
        return;
    }

    lv_layer_t *layer = lv_event_get_layer(e);
    if (!layer || !layer->draw_buf || !layer->draw_buf->data) {
        return;
    }

    const lv_area_t *buf_area = &layer->buf_area;
    const int32_t buf_x1 = buf_area->x1;
    const int32_t buf_y1 = buf_area->y1;
    const int32_t buf_w = buf_area->x2 - buf_area->x1 + 1;
    const int32_t buf_h = buf_area->y2 - buf_area->y1 + 1;
    const uint32_t stride_px = layer->draw_buf->header.stride / sizeof(uint16_t);
    uint16_t *dst_base = (uint16_t *)layer->draw_buf->data;

    // Clamp to screen bounds
    int32_t y_start = (buf_y1 < 0) ? 0 : buf_y1;
    int32_t y_end = buf_y1 + buf_h - 1;
    if (y_end >= VINYL_H) y_end = VINYL_H - 1;

    int32_t x_min_buf = (buf_x1 < 0) ? 0 : buf_x1;
    int32_t x_max_buf = buf_x1 + buf_w - 1;
    if (x_max_buf >= VINYL_W) x_max_buf = VINYL_W - 1;

    // Inverse rotation matrix in 16.16 fixed point (computed ONCE per strip)
    const double rad = -s_angle_deg * (M_PI / 180.0);
    const double c = cos(rad);
    const double s = sin(rad);
    const int32_t du_dx = (int32_t)lround(c * 65536.0);
    const int32_t dv_dx = (int32_t)lround(s * 65536.0);
    const int32_t du_dy = -dv_dx;
    const int32_t dv_dy = du_dx;

    const int32_t half_w = VINYL_W / 2;
    const int32_t half_h = VINYL_H / 2;
    const int32_t center_fp = half_w * 65536 + 32768;

    const uint16_t *src = s_cover_rgb565;

    for (int32_t y = y_start; y <= y_end; y++) {
        uint16_t *dst_row = dst_base + (y - buf_y1) * stride_px;
        int32_t sx0 = s_row_x_start[y];
        int32_t sx1 = s_row_x_end[y];

        if (sx0 < x_min_buf) sx0 = x_min_buf;
        if (sx1 > x_max_buf) sx1 = x_max_buf;

        // Fill left corner outside circle with black
        if (sx0 > x_min_buf) {
            memset(dst_row + (x_min_buf - buf_x1), 0, (size_t)(sx0 - x_min_buf) * sizeof(uint16_t));
        }

        if (sx0 <= sx1) {
            int32_t dy = y - half_h;
            int32_t dx0 = sx0 - half_w;
            int32_t u = center_fp + dx0 * du_dx + dy * du_dy;
            int32_t v = center_fp + dx0 * dv_dx + dy * dv_dy;

            uint16_t *d = dst_row + (sx0 - buf_x1);
            int32_t count = sx1 - sx0 + 1;

            for (int32_t i = 0; i < count; i++) {
                int32_t tx = u >> 16;
                int32_t ty = v >> 16;
                if ((uint32_t)tx < VINYL_W && (uint32_t)ty < VINYL_H) {
                    d[i] = src[ty * VINYL_W + tx];
                } else {
                    d[i] = 0;
                }
                u += du_dx;
                v += dv_dx;
            }
        }

        // Fill right corner outside circle with black
        if (sx1 < x_max_buf) {
            int32_t rx0 = (sx1 < x_min_buf) ? x_min_buf : (sx1 + 1);
            memset(dst_row + (rx0 - buf_x1), 0, (size_t)(x_max_buf - rx0 + 1) * sizeof(uint16_t));
        }
    }
}

// ============================================================================
// Spin Animation (synced 1:1 with LVGL display refresh)
// ============================================================================

static void resume_spin_refresh(void)
{
    if (!s_disp) {
        return;
    }
    lv_timer_t *refr_timer = lv_display_get_refr_timer(s_disp);
    if (refr_timer) {
        lv_timer_resume(refr_timer);
    }
}

static void disp_refr_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (!s_is_playing || !s_has_cover || lv_screen_active() != s_scr_player) {
        s_last_frame_us = 0;
        return;
    }

    if (code == LV_EVENT_REFR_START) {
        int64_t now_us = esp_timer_get_time();
        if (s_last_frame_us == 0) {
            s_last_frame_us = now_us;
            return;
        }
        double dt_sec = (double)(now_us - s_last_frame_us) * 1e-6;
        s_last_frame_us = now_us;

        if (dt_sec > 0.2) {
            dt_sec = 0.2;
        }
        if (dt_sec > 0.0) {
            s_angle_deg += dt_sec * SPIN_DEG_PER_SEC;
            if (s_angle_deg >= 360.0) {
                s_angle_deg -= 360.0;
            }
            lv_obj_invalidate(s_vinyl_view);

            s_fps_frame_count++;
            if (s_fps_window_start_us == 0) {
                s_fps_window_start_us = now_us;
            } else if ((now_us - s_fps_window_start_us) >= 5000000LL) {
                double fps = (double)s_fps_frame_count * 1e6 / (double)(now_us - s_fps_window_start_us);
                ESP_LOGI(TAG, "Spin render rate: %.1f FPS", fps);
                s_fps_window_start_us = now_us;
                s_fps_frame_count = 0;
            }
        }
    } else if (code == LV_EVENT_REFR_READY) {
        resume_spin_refresh();
    }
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
            if (s_has_cover) {
                lv_obj_clear_flag(s_dim_overlay, LV_OBJ_FLAG_HIDDEN);
            }
            ESP_LOGI(TAG, "Gesture: SWIPE LEFT -> Next track");
            if (s_action_cb) {
                s_action_cb(UI_ACTION_NEXT_TRACK);
            }
        } else if (dir == LV_DIR_RIGHT) {
            s_gesture_handled = true;
            if (s_has_cover) {
                lv_obj_clear_flag(s_dim_overlay, LV_OBJ_FLAG_HIDDEN);
            }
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

static void menu_btn_spotify_url_cb(lv_event_t *e)
{
    (void)e;
    if (s_action_cb) {
        s_action_cb(UI_ACTION_CONFIG_SPOTIFY_URL);
    }
}

static void menu_btn_wifi_cb(lv_event_t *e)
{
    (void)e;
    if (s_action_cb) {
        s_action_cb(UI_ACTION_CHANGE_WIFI);
    }
}

static void menu_btn_rotate_cb(lv_event_t *e)
{
    (void)e;
    if (s_action_cb) {
        s_action_cb(UI_ACTION_ROTATE_DISPLAY);
    }
}

static void qr_btn_menu_cb(lv_event_t *e)
{
    (void)e;
    open_config_menu();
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
    lv_obj_set_size(btn, 278, 42);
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
    lv_obj_align(s_lbl_qr_title, LV_ALIGN_TOP_MID, 0, 38);

    lv_obj_t *qr_box = lv_obj_create(s_scr_qr);
    lv_obj_set_size(qr_box, 206, 206);
    lv_obj_set_style_bg_color(qr_box, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_radius(qr_box, 14, 0);
    lv_obj_set_style_border_width(qr_box, 0, 0);
    lv_obj_set_style_pad_all(qr_box, 10, 0);
    lv_obj_clear_flag(qr_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(qr_box, LV_ALIGN_CENTER, 0, -24);

    s_qr_widget = lv_qrcode_create(qr_box);
    lv_qrcode_set_size(s_qr_widget, 186);
    lv_qrcode_set_dark_color(s_qr_widget, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(s_qr_widget, lv_color_hex(0xFFFFFF));
    lv_obj_center(s_qr_widget);

    s_lbl_qr_sub = lv_label_create(s_scr_qr);
    lv_label_set_text(s_lbl_qr_sub, "");
    lv_obj_set_style_text_color(s_lbl_qr_sub, lv_color_hex(0xCCCCCC), 0);
    lv_obj_set_style_text_font(s_lbl_qr_sub, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_lbl_qr_sub, 310);
    lv_obj_set_style_text_align(s_lbl_qr_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_lbl_qr_sub, LV_ALIGN_BOTTOM_MID, 0, -82);

    lv_obj_t *qr_menu_btn = lv_button_create(s_scr_qr);
    lv_obj_set_size(qr_menu_btn, 140, 42);
    lv_obj_set_style_radius(qr_menu_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(qr_menu_btn, lv_color_hex(0x2E2E2E), 0);
    lv_obj_set_style_shadow_width(qr_menu_btn, 0, 0);
    lv_obj_add_event_cb(qr_menu_btn, qr_btn_menu_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(qr_menu_btn, LV_ALIGN_BOTTOM_MID, 0, -28);

    lv_obj_t *qr_menu_lbl = lv_label_create(qr_menu_btn);
    lv_label_set_text(qr_menu_lbl, "Menu");
    lv_obj_set_style_text_color(qr_menu_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(qr_menu_lbl, &lv_font_montserrat_18, 0);
    lv_obj_center(qr_menu_lbl);

    // 3. Turntable Player Screen
    s_scr_player = create_dark_screen();
    lv_obj_add_event_cb(s_scr_player, player_event_cb, LV_EVENT_ALL, NULL);

    // Full-screen vinyl view driven directly by our fixed-point rotator
    s_vinyl_view = lv_obj_create(s_scr_player);
    lv_obj_set_size(s_vinyl_view, VINYL_W, VINYL_H);
    lv_obj_set_style_bg_opa(s_vinyl_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_vinyl_view, 0, 0);
    lv_obj_set_style_pad_all(s_vinyl_view, 0, 0);
    lv_obj_clear_flag(s_vinyl_view, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_vinyl_view);
    lv_obj_add_event_cb(s_vinyl_view, draw_vinyl_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_flag(s_vinyl_view, LV_OBJ_FLAG_HIDDEN);

    // Fallback vinyl center collar / hole shown only when no cover is loaded
    s_spindle_outer = lv_obj_create(s_scr_player);
    lv_obj_set_size(s_spindle_outer, VINYL_COLLAR_SIZE, VINYL_COLLAR_SIZE);
    lv_obj_set_style_radius(s_spindle_outer, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_spindle_outer, lv_color_hex(0x141414), 0);
    lv_obj_set_style_bg_opa(s_spindle_outer, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_spindle_outer, lv_color_hex(0x444444), 0);
    lv_obj_set_style_border_width(s_spindle_outer, 3, 0);
    lv_obj_clear_flag(s_spindle_outer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_spindle_outer);

    s_spindle_inner = lv_obj_create(s_spindle_outer);
    lv_obj_set_size(s_spindle_inner, VINYL_HOLE_SIZE, VINYL_HOLE_SIZE);
    lv_obj_set_style_radius(s_spindle_inner, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_spindle_inner, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_color(s_spindle_inner, lv_color_hex(0x888888), 0);
    lv_obj_set_style_border_width(s_spindle_inner, 2, 0);
    lv_obj_clear_flag(s_spindle_inner, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(s_spindle_inner);

    // Translucent grey overlay shown after a successful swipe until next API refresh
    s_dim_overlay = lv_obj_create(s_scr_player);
    lv_obj_set_size(s_dim_overlay, VINYL_W, VINYL_H);
    lv_obj_set_style_radius(s_dim_overlay, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dim_overlay, lv_color_hex(0x202020), 0);
    lv_obj_set_style_bg_opa(s_dim_overlay, LV_OPA_60, 0);
    lv_obj_set_style_border_width(s_dim_overlay, 0, 0);
    lv_obj_clear_flag(s_dim_overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_dim_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(s_dim_overlay);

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
    lv_obj_align(s_lbl_idle, LV_ALIGN_CENTER, 0, 92);

    // 4. Configuration Menu Screen
    s_scr_menu = create_dark_screen();

    lv_obj_t *menu_title = lv_label_create(s_scr_menu);
    lv_label_set_text(menu_title, "Configuration");
    lv_obj_set_style_text_color(menu_title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(menu_title, &lv_font_montserrat_22, 0);
    lv_obj_align(menu_title, LV_ALIGN_TOP_MID, 0, 52);

    lv_obj_t *col = lv_obj_create(s_scr_menu);
    lv_obj_set_size(col, 320, 260);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(col, 0, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 9, 0);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(col);

    create_menu_button(col, "Changer compte Spotify", 0x1DB954, menu_btn_spotify_cb);
    create_menu_button(col, "Modifier URL Spotify", 0x2E2E2E, menu_btn_spotify_url_cb);
    create_menu_button(col, "Changer de Wi-Fi", 0x2E2E2E, menu_btn_wifi_cb);
    lv_obj_t *btn_rot = create_menu_button(col, "Tourner 90° (270°)", 0x2E2E2E, menu_btn_rotate_cb);
    s_lbl_btn_rotate = lv_obj_get_child(btn_rot, 0);
    create_menu_button(col, "Retour", 0x1A1A1A, menu_btn_back_cb);

    s_lbl_menu_net = lv_label_create(s_scr_menu);
    lv_label_set_text(s_lbl_menu_net, "");
    lv_obj_set_style_text_color(s_lbl_menu_net, lv_color_hex(0x888888), 0);
    lv_obj_set_style_text_font(s_lbl_menu_net, &lv_font_montserrat_14, 0);
    lv_obj_align(s_lbl_menu_net, LV_ALIGN_BOTTOM_MID, 0, -48);

    // Sync rotation directly with LVGL display refresh
    s_disp = lv_display_get_default();
    if (s_disp) {
        lv_display_add_event_cb(s_disp, disp_refr_event_cb, LV_EVENT_REFR_START, NULL);
        lv_display_add_event_cb(s_disp, disp_refr_event_cb, LV_EVENT_REFR_READY, NULL);
    }
}

// ============================================================================
// Public API
// ============================================================================

esp_err_t ui_manager_init(ui_action_cb_t action_cb)
{
    s_action_cb = action_cb;
    init_circle_spans();

    s_cover_base_rgb565 = heap_caps_malloc(VINYL_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_cover_rgb565 = heap_caps_malloc(VINYL_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_cover_base_rgb565 || !s_cover_rgb565) {
        ESP_LOGE(TAG, "Failed to allocate PSRAM vinyl buffers (%u bytes each)", (unsigned)VINYL_BUF_BYTES);
        return ESP_ERR_NO_MEM;
    }

    if (lvgl_port_lock(0)) {
        s_glyph_buf = lv_draw_buf_create(48, 48, LV_COLOR_FORMAT_A8, 0);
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
        s_last_frame_us = 0;
        lv_screen_load(s_scr_player);
        if (s_is_playing && s_has_cover) {
            resume_spin_refresh();
        }
        lvgl_port_unlock();
    }
}

void ui_open_menu(void)
{
    if (lvgl_port_lock(0)) {
        open_config_menu();
        lvgl_port_unlock();
    }
}

esp_err_t ui_update_cover_and_track(const uint8_t *jpg_data, size_t jpg_len,
                                    const char *track_name, const char *artist_name)
{
    if (!jpg_data || jpg_len == 0 || !s_cover_base_rgb565 || !s_cover_rgb565) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t *tmp_buf = heap_caps_malloc(JPEG_OUT_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp_buf) {
        return ESP_ERR_NO_MEM;
    }

    esp_jpeg_image_cfg_t jpeg_cfg = {
        .indata = (uint8_t *)jpg_data,
        .indata_size = jpg_len,
        .outbuf = tmp_buf,
        .outbuf_size = JPEG_OUT_MAX_BYTES,
        .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0,
        .flags = {
            .swap_color_bytes = 0, // native little-endian RGB565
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
        if (track_name) {
            strlcpy(s_current_track, track_name, sizeof(s_current_track));
        }
        if (artist_name) {
            strlcpy(s_current_artist, artist_name, sizeof(s_current_artist));
        }

        const uint16_t *src = (const uint16_t *)tmp_buf;
        uint16_t *dst = s_cover_base_rgb565;

        // Bake scaled cover + anti-aliased symmetric vinyl geometry ONCE per album cover
        const float cx = VINYL_W * 0.5f;
        const float cy = VINYL_H * 0.5f;
        const float r_hole_in = (VINYL_HOLE_SIZE * 0.5f) - 2.0f;
        const float r_hole_rim = VINYL_HOLE_SIZE * 0.5f;
        const float r_collar_in = (VINYL_COLLAR_SIZE * 0.5f) - 3.0f;
        const float r_collar_rim = VINYL_COLLAR_SIZE * 0.5f;
        const float r_ring_in = (VINYL_TEXT_RING_SIZE * 0.5f) - VINYL_TEXT_RING_W;
        const float r_screen = VINYL_W * 0.5f;

        const uint16_t col_black = 0x0000;
        const uint16_t col_hole_rim = 0x8410;   // #888888
        const uint16_t col_collar_rim = 0x4208; // #444444
        const uint16_t col_collar_bg = 0x10A2;  // #141414

        for (uint16_t y = 0; y < VINYL_H; y++) {
            uint32_t sy = ((uint32_t)y * outimg.height) / VINYL_H;
            const uint16_t *src_row = src + sy * outimg.width;
            uint16_t *dst_row = dst + y * VINYL_W;
            float dy = (float)y + 0.5f - cy;
            float dy2 = dy * dy;

            for (uint16_t x = 0; x < VINYL_W; x++) {
                float dx = (float)x + 0.5f - cx;
                float r = sqrtf(dx * dx + dy2);

                uint32_t sx = ((uint32_t)x * outimg.width) / VINYL_W;
                uint16_t p = src_row[sx];

                // Anti-aliased translucent outer dark ring behind the curved song title
                if (r > r_ring_in - 1.0f) {
                    uint8_t ring_cov = (uint8_t)(255 - coverage_from_dist(r - r_ring_in));
                    p = blend_rgb565(p, col_black, (uint8_t)((ring_cov * 155U) >> 8));
                }

                // Anti-aliased center vinyl collar + rim
                if (r < r_collar_rim + 1.0f) {
                    uint8_t cov_rim = coverage_from_dist(r - r_collar_rim);
                    p = blend_rgb565(p, col_collar_rim, cov_rim);

                    uint8_t cov_bg = coverage_from_dist(r - r_collar_in);
                    p = blend_rgb565(p, col_collar_bg, cov_bg);

                    uint8_t cov_h_rim = coverage_from_dist(r - r_hole_rim);
                    p = blend_rgb565(p, col_hole_rim, cov_h_rim);

                    uint8_t cov_h_in = coverage_from_dist(r - r_hole_in);
                    p = blend_rgb565(p, col_black, cov_h_in);
                }

                // Anti-aliased outer circular screen edge
                if (r > r_screen - 1.5f) {
                    uint8_t cov_scr = coverage_from_dist(r - r_screen);
                    p = blend_rgb565(col_black, p, cov_scr);
                }

                dst_row[x] = p;
            }
        }

        bake_track_text_into_cover();

        lv_obj_add_flag(s_spindle_outer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_lbl_idle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_vinyl_view, LV_OBJ_FLAG_HIDDEN);
        s_has_cover = true;
        lv_obj_invalidate(s_vinyl_view);
        if (s_is_playing) {
            s_last_frame_us = 0;
            resume_spin_refresh();
        }
        lvgl_port_unlock();
    }

    free(tmp_buf);
    return ESP_OK;
}

esp_err_t ui_update_cover_jpeg(const uint8_t *jpg_data, size_t jpg_len)
{
    return ui_update_cover_and_track(jpg_data, jpg_len, NULL, NULL);
}

void ui_set_playing(bool is_playing)
{
    if (lvgl_port_lock(0)) {
        bool was_playing = s_is_playing;
        s_is_playing = is_playing;
        if (!s_has_cover) {
            s_last_frame_us = 0;
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
        } else if (is_playing) {
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
            if (!was_playing) {
                s_last_frame_us = 0;
            }
            resume_spin_refresh();
        } else {
            s_last_frame_us = 0;
            lv_obj_clear_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
}

void ui_set_loading_dim(bool dimmed)
{
    if (lvgl_port_lock(0)) {
        if (dimmed) {
            lv_obj_clear_flag(s_dim_overlay, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_dim_overlay, LV_OBJ_FLAG_HIDDEN);
        }
        lvgl_port_unlock();
    }
}

void ui_set_track_info(const char *track_name, const char *artist_name, bool has_track)
{
    if (lvgl_port_lock(0)) {
        if (!has_track) {
            s_has_cover = false;
            s_is_playing = false;
            s_last_frame_us = 0;
            s_current_track[0] = '\0';
            s_current_artist[0] = '\0';
            lv_obj_add_flag(s_vinyl_view, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_pause_badge, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_spindle_outer, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_lbl_idle, LV_OBJ_FLAG_HIDDEN);
        } else {
            bool changed = false;
            if (track_name && strcmp(track_name, s_current_track) != 0) {
                strlcpy(s_current_track, track_name, sizeof(s_current_track));
                changed = true;
            }
            if (artist_name && strcmp(artist_name, s_current_artist) != 0) {
                strlcpy(s_current_artist, artist_name, sizeof(s_current_artist));
                changed = true;
            }
            if (changed && s_has_cover) {
                bake_track_text_into_cover();
                lv_obj_invalidate(s_vinyl_view);
            }
        }
        lvgl_port_unlock();
    }
}

void ui_set_network_info(const char *ssid, const char *ip_str)
{
    strlcpy(s_net_ssid, ssid ? ssid : "", sizeof(s_net_ssid));
    strlcpy(s_net_ip, ip_str ? ip_str : "", sizeof(s_net_ip));
}

void ui_set_rotation_deg(uint16_t deg)
{
    lv_display_rotation_t rot = LV_DISPLAY_ROTATION_0;
    if (deg == 90) {
        rot = LV_DISPLAY_ROTATION_90;
    } else if (deg == 180) {
        rot = LV_DISPLAY_ROTATION_180;
    } else if (deg == 270) {
        rot = LV_DISPLAY_ROTATION_270;
    } else {
        deg = 0;
    }

    if (lvgl_port_lock(0)) {
        if (s_disp) {
            lv_display_set_rotation(s_disp, rot);
        }
        if (s_lbl_btn_rotate) {
            char buf[32];
            snprintf(buf, sizeof(buf), "Tourner 90° (%u°)", deg);
            lv_label_set_text(s_lbl_btn_rotate, buf);
        }
        lvgl_port_unlock();
    }
}

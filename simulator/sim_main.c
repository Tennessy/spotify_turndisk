#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>

#include "lvgl.h"
#include "ui_manager.h"

#define SIM_RES 466

typedef struct {
    const char *title;
    const char *artist;
    uint8_t theme_id;
} demo_track_t;

static const demo_track_t DEMO_TRACKS[] = {
    { "Midnight City",       "M83",              0 },
    { "Instant Crush",       "Daft Punk",        1 },
    { "La Vie En Rose",      "Edith Piaf",       2 },
    { "Blinding Lights",     "The Weeknd",       0 },
};
static const int NUM_DEMO_TRACKS = sizeof(DEMO_TRACKS) / sizeof(DEMO_TRACKS[0]);

static int s_track_idx = 0;
static bool s_is_playing = true;

static void load_demo_track(int idx)
{
    if (idx < 0) {
        idx = NUM_DEMO_TRACKS - 1;
    } else if (idx >= NUM_DEMO_TRACKS) {
        idx = 0;
    }
    s_track_idx = idx;

    const demo_track_t *t = &DEMO_TRACKS[s_track_idx];
    printf("[SIM] Track %d/%d: %s - %s\n", s_track_idx + 1, NUM_DEMO_TRACKS, t->artist, t->title);

    ui_set_track_info(t->title, t->artist, true);
    ui_update_cover_jpeg(&t->theme_id, 1);
    ui_set_playing(s_is_playing);
}

static void on_ui_action(ui_action_t action)
{
    switch (action) {
    case UI_ACTION_TOGGLE_PLAY_PAUSE:
        s_is_playing = !s_is_playing;
        printf("[SIM] %s\n", s_is_playing ? "PLAY" : "PAUSE");
        ui_set_playing(s_is_playing);
        break;
    case UI_ACTION_NEXT_TRACK:
        load_demo_track(s_track_idx + 1);
        break;
    case UI_ACTION_PREV_TRACK:
        load_demo_track(s_track_idx - 1);
        break;
    case UI_ACTION_CHANGE_SPOTIFY:
        printf("[SIM] Menu -> Change Spotify Account\n");
        ui_show_spotify_qr("http://192.168.1.42/auth", "Scannez pour lier Spotify\nhttp://192.168.1.42/auth");
        break;
    case UI_ACTION_CHANGE_WIFI:
        printf("[SIM] Menu -> Change Wi-Fi\n");
        ui_show_wifi_setup("TourneDisque-Setup", "192.168.4.1");
        break;
    }
}

/**
 * Draw a round physical-bezel mask overlay on top_layer so the preview matches
 * the real 466x466 round Waveshare 1.43" AMOLED display.
 */
static void add_round_bezel_mask(void)
{
    lv_obj_t *mask = lv_obj_create(lv_layer_top());
    lv_obj_set_size(mask, SIM_RES + 80, SIM_RES + 80);
    lv_obj_set_style_radius(mask, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(mask, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_opa(mask, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mask, 40, 0);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(mask);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    SDL_SetMainReady();
    lv_init();

    lv_display_t *disp = lv_sdl_window_create(SIM_RES, SIM_RES);
    lv_sdl_window_set_title(disp, "Spotify Tourne-Disque — Simulateur LVGL 466x466");
    lv_sdl_mouse_create();

    add_round_bezel_mask();

    ui_manager_init(on_ui_action);
    ui_set_network_info("DemoWiFi", "192.168.1.42");
    ui_show_player();
    load_demo_track(0);

    printf("\n=== Contrôles simulateur ===\n");
    printf("Souris : Clic = Play/Pause | Glisser G/D = Suiv/Prec | Appui long = Menu\n");
    printf("Clavier: Espace = Play/Pause | <- / -> = Prec/Suiv | P = Lecteur | Q = QR Spotify | W = QR Wi-Fi\n\n");

    SDL_Event evt;
    while (true) {
        // Handle keyboard shortcuts alongside LVGL's own SDL event pump
        while (SDL_PeepEvents(&evt, 1, SDL_GETEVENT, SDL_KEYDOWN, SDL_KEYDOWN) > 0) {
            switch (evt.key.keysym.sym) {
            case SDLK_SPACE:
                on_ui_action(UI_ACTION_TOGGLE_PLAY_PAUSE);
                break;
            case SDLK_RIGHT:
                on_ui_action(UI_ACTION_NEXT_TRACK);
                break;
            case SDLK_LEFT:
                on_ui_action(UI_ACTION_PREV_TRACK);
                break;
            case SDLK_p:
                ui_show_player();
                ui_set_playing(s_is_playing);
                break;
            case SDLK_q:
                ui_show_spotify_qr("http://192.168.1.42/auth", "Scannez pour lier Spotify\nhttp://192.168.1.42/auth");
                break;
            case SDLK_w:
                ui_show_wifi_setup("TourneDisque-Setup", "192.168.4.1");
                break;
            case SDLK_ESCAPE:
                return 0;
            default:
                break;
            }
        }

        uint32_t wait_ms = lv_timer_handler();
        if (wait_ms > 16) {
            wait_ms = 16;
        }
        if (wait_ms == 0) {
            wait_ms = 1;
        }
        SDL_Delay(wait_ms);
    }

    return 0;
}

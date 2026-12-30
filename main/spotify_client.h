#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_config.h"

#define SPOTIFY_ERR_AUTH_REQUIRED  ESP_ERR_INVALID_STATE

typedef struct {
    bool has_track;
    bool is_playing;
    char track_id[64];
    char track_name[128];
    char artist_name[128];
    char image_url[256];
} spotify_playback_t;

void spotify_client_init(const app_config_t *cfg);
void spotify_client_update_config(const app_config_t *cfg);
void spotify_client_clear_tokens(void);
bool spotify_client_has_refresh_token(void);

/**
 * Generate a PKCE code_verifier (64 chars) and its S256 Base64URL code_challenge (43 chars).
 */
esp_err_t spotify_generate_pkce(char *verifier, size_t verifier_len,
                                char *challenge, size_t challenge_len);

/**
 * Exchange an OAuth authorization code + PKCE verifier for access & refresh tokens.
 * Saves the refresh token into NVS automatically on success.
 */
esp_err_t spotify_exchange_code(const char *client_id, const char *redirect_uri,
                                const char *code, const char *code_verifier);

/**
 * Refresh the access token using the stored refresh token.
 * Returns SPOTIFY_ERR_AUTH_REQUIRED if the refresh token is missing, invalid, or revoked.
 */
esp_err_t spotify_refresh_token(void);

/**
 * Poll GET /v1/me/player.
 * Returns ESP_OK on success (including 204 No Content -> has_track = false).
 * Returns SPOTIFY_ERR_AUTH_REQUIRED if re-authentication (QR code) is needed.
 */
esp_err_t spotify_get_playback(spotify_playback_t *out);

/**
 * Playback controls (requires Spotify Premium).
 */
esp_err_t spotify_play(void);
esp_err_t spotify_pause(void);
esp_err_t spotify_next_track(void);
esp_err_t spotify_prev_track(void);

/**
 * Download an album cover JPEG into caller-provided buffer (typically in PSRAM).
 */
esp_err_t spotify_download_image(const char *url, uint8_t *out_buf, size_t max_len, size_t *out_len);

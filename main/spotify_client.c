#include "spotify_client.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#include "psa/crypto.h"
#else
#include "mbedtls/sha256.h"
#endif

static const char *TAG = "spotify";

static SemaphoreHandle_t s_mutex = NULL;
static char s_client_id[APP_SPOTIFY_CID_MAX] = "";
static char s_redirect_uri[APP_SPOTIFY_URI_MAX] = "";
static char s_refresh_token[APP_SPOTIFY_TOKEN_MAX] = "";
static char s_access_token[APP_SPOTIFY_TOKEN_MAX] = "";
static int64_t s_token_expiry_us = 0;

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    bool overflow;
} http_buf_t;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    http_buf_t *hb = (http_buf_t *)evt->user_data;
    if (!hb) {
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        if (hb->len + evt->data_len < hb->cap) {
            memcpy(hb->buf + hb->len, evt->data, evt->data_len);
            hb->len += evt->data_len;
            hb->buf[hb->len] = '\0';
        } else {
            hb->overflow = true;
        }
    }
    return ESP_OK;
}

static size_t url_encode(const char *src, char *dst, size_t dst_size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t pos = 0;
    while (*src && pos + 4 < dst_size) {
        unsigned char c = (unsigned char)*src++;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[pos++] = (char)c;
        } else {
            dst[pos++] = '%';
            dst[pos++] = hex[c >> 4];
            dst[pos++] = hex[c & 0x0F];
        }
    }
    dst[pos] = '\0';
    return pos;
}

void spotify_client_init(const app_config_t *cfg)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateRecursiveMutex();
    }
    spotify_client_update_config(cfg);
}

void spotify_client_update_config(const app_config_t *cfg)
{
    if (!cfg) {
        return;
    }
    if (s_mutex) {
        xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    }
    strlcpy(s_client_id, cfg->spotify_client_id, sizeof(s_client_id));
    strlcpy(s_redirect_uri, cfg->spotify_redirect_uri, sizeof(s_redirect_uri));
    strlcpy(s_refresh_token, cfg->spotify_refresh_token, sizeof(s_refresh_token));
    if (s_mutex) {
        xSemaphoreGiveRecursive(s_mutex);
    }
}

void spotify_client_clear_tokens(void)
{
    if (s_mutex) {
        xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    }
    s_refresh_token[0] = '\0';
    s_access_token[0] = '\0';
    s_token_expiry_us = 0;
    if (s_mutex) {
        xSemaphoreGiveRecursive(s_mutex);
    }
}

bool spotify_client_has_refresh_token(void)
{
    return s_refresh_token[0] != '\0';
}

esp_err_t spotify_generate_pkce(char *verifier, size_t verifier_len,
                                char *challenge, size_t challenge_len)
{
    if (verifier_len < 65 || challenge_len < 44) {
        return ESP_ERR_INVALID_ARG;
    }

    static const char charset[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    for (int i = 0; i < 64; i++) {
        verifier[i] = charset[esp_random() % (sizeof(charset) - 1)];
    }
    verifier[64] = '\0';

    uint8_t sha256[32];
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
    size_t hash_len = 0;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)verifier, 64,
                         sha256, sizeof(sha256), &hash_len) != PSA_SUCCESS) {
        return ESP_FAIL;
    }
#else
    mbedtls_sha256((const unsigned char *)verifier, 64, sha256, 0);
#endif

    size_t b64_len = 0;
    int ret = mbedtls_base64_encode((unsigned char *)challenge, challenge_len, &b64_len, sha256, 32);
    if (ret != 0) {
        return ESP_FAIL;
    }

    // Convert Base64 to Base64URL (strip '=' padding, '+' -> '-', '/' -> '_')
    for (size_t i = 0; i < b64_len; i++) {
        if (challenge[i] == '+') {
            challenge[i] = '-';
        } else if (challenge[i] == '/') {
            challenge[i] = '_';
        } else if (challenge[i] == '=') {
            challenge[i] = '\0';
            break;
        }
    }
    return ESP_OK;
}

static esp_err_t parse_token_response(const char *json_str)
{
    cJSON *root = cJSON_Parse(json_str);
    if (!root) {
        ESP_LOGE(TAG, "Failed to parse token JSON");
        return ESP_FAIL;
    }

    cJSON *err = cJSON_GetObjectItem(root, "error");
    if (cJSON_IsString(err)) {
        ESP_LOGE(TAG, "Spotify token error: %s", err->valuestring);
        cJSON_Delete(root);
        return SPOTIFY_ERR_AUTH_REQUIRED;
    }

    cJSON *access = cJSON_GetObjectItem(root, "access_token");
    cJSON *expires = cJSON_GetObjectItem(root, "expires_in");
    cJSON *refresh = cJSON_GetObjectItem(root, "refresh_token");

    if (!cJSON_IsString(access)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    strlcpy(s_access_token, access->valuestring, sizeof(s_access_token));
    int exp_sec = cJSON_IsNumber(expires) ? expires->valueint : 3600;
    // Refresh 2 minutes before actual expiration
    s_token_expiry_us = esp_timer_get_time() + (int64_t)(exp_sec - 120) * 1000000LL;

    if (cJSON_IsString(refresh) && refresh->valuestring[0] != '\0') {
        strlcpy(s_refresh_token, refresh->valuestring, sizeof(s_refresh_token));
        app_config_save_refresh_token(s_refresh_token);
    }

    cJSON_Delete(root);
    ESP_LOGI(TAG, "Spotify access token acquired (valid %ds)", exp_sec);
    return ESP_OK;
}

esp_err_t spotify_exchange_code(const char *client_id, const char *redirect_uri,
                                const char *code, const char *code_verifier)
{
    if (!client_id || !redirect_uri || !code || !code_verifier) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);

    char enc_uri[512];
    char enc_code[512];
    url_encode(redirect_uri, enc_uri, sizeof(enc_uri));
    url_encode(code, enc_code, sizeof(enc_code));

    char *post_body = malloc(1536);
    uint8_t *resp_buf = malloc(2048);
    if (!post_body || !resp_buf) {
        free(post_body);
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_ERR_NO_MEM;
    }

    snprintf(post_body, 1536,
             "grant_type=authorization_code&code=%s&redirect_uri=%s&client_id=%s&code_verifier=%s",
             enc_code, enc_uri, client_id, code_verifier);

    http_buf_t hb = { .buf = resp_buf, .len = 0, .cap = 2048, .overflow = false };
    resp_buf[0] = '\0';

    esp_http_client_config_t cfg = {
        .url = "https://accounts.spotify.com/api/token",
        .method = HTTP_METHOD_POST,
        .event_handler = http_event_handler,
        .user_data = &hb,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
    esp_http_client_set_post_field(client, post_body, strlen(post_body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err == ESP_OK && status == 200) {
        strlcpy(s_client_id, client_id, sizeof(s_client_id));
        strlcpy(s_redirect_uri, redirect_uri, sizeof(s_redirect_uri));
        err = parse_token_response((const char *)resp_buf);
    } else {
        ESP_LOGE(TAG, "Code exchange failed: err=%s status=%d body=%s",
                 esp_err_to_name(err), status, (const char *)resp_buf);
        err = ESP_FAIL;
    }

    free(post_body);
    free(resp_buf);
    xSemaphoreGiveRecursive(s_mutex);
    return err;
}

esp_err_t spotify_refresh_token(void)
{
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);

    if (s_refresh_token[0] == '\0' || s_client_id[0] == '\0') {
        xSemaphoreGiveRecursive(s_mutex);
        return SPOTIFY_ERR_AUTH_REQUIRED;
    }

    char enc_rtok[768];
    url_encode(s_refresh_token, enc_rtok, sizeof(enc_rtok));

    char *post_body = malloc(1024);
    uint8_t *resp_buf = malloc(2048);
    if (!post_body || !resp_buf) {
        free(post_body);
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_ERR_NO_MEM;
    }

    snprintf(post_body, 1024,
             "grant_type=refresh_token&refresh_token=%s&client_id=%s",
             enc_rtok, s_client_id);

    http_buf_t hb = { .buf = resp_buf, .len = 0, .cap = 2048, .overflow = false };
    resp_buf[0] = '\0';

    esp_http_client_config_t cfg = {
        .url = "https://accounts.spotify.com/api/token",
        .method = HTTP_METHOD_POST,
        .event_handler = http_event_handler,
        .user_data = &hb,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
    esp_http_client_set_post_field(client, post_body, strlen(post_body));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err == ESP_OK && status == 200) {
        err = parse_token_response((const char *)resp_buf);
    } else if (err == ESP_OK && (status == 400 || status == 401)) {
        ESP_LOGW(TAG, "Refresh token rejected (HTTP %d): %s", status, (const char *)resp_buf);
        s_access_token[0] = '\0';
        err = SPOTIFY_ERR_AUTH_REQUIRED;
    } else {
        ESP_LOGW(TAG, "Token refresh network error: err=%s status=%d", esp_err_to_name(err), status);
        err = ESP_FAIL;
    }

    free(post_body);
    free(resp_buf);
    xSemaphoreGiveRecursive(s_mutex);
    return err;
}

static esp_err_t ensure_valid_token(void)
{
    if (s_access_token[0] == '\0' || esp_timer_get_time() >= s_token_expiry_us) {
        return spotify_refresh_token();
    }
    return ESP_OK;
}

esp_err_t spotify_get_playback(spotify_playback_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);

    esp_err_t err = ensure_valid_token();
    if (err != ESP_OK) {
        xSemaphoreGiveRecursive(s_mutex);
        return err;
    }

    const size_t resp_cap = 16384;
    uint8_t *resp_buf = heap_caps_malloc(resp_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp_buf) {
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_ERR_NO_MEM;
    }

    char auth_hdr[APP_SPOTIFY_TOKEN_MAX + 16];
    int status = 0;

    for (int attempt = 0; attempt < 2; attempt++) {
        snprintf(auth_hdr, sizeof(auth_hdr), "Bearer %s", s_access_token);
        http_buf_t hb = { .buf = resp_buf, .len = 0, .cap = resp_cap, .overflow = false };
        resp_buf[0] = '\0';

        esp_http_client_config_t cfg = {
            .url = "https://api.spotify.com/v1/me/player",
            .method = HTTP_METHOD_GET,
            .event_handler = http_event_handler,
            .user_data = &hb,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = 8000,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        esp_http_client_set_header(client, "Authorization", auth_hdr);
        err = esp_http_client_perform(client);
        status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);

        if (err == ESP_OK && status == 401 && attempt == 0) {
            ESP_LOGW(TAG, "Access token expired (401), refreshing...");
            err = spotify_refresh_token();
            if (err != ESP_OK) {
                free(resp_buf);
                xSemaphoreGiveRecursive(s_mutex);
                return err;
            }
            continue;
        }
        break;
    }

    if (err != ESP_OK) {
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return err;
    }

    if (status == 204) {
        out->has_track = false;
        out->is_playing = false;
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_OK;
    }

    if (status == 401) {
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return SPOTIFY_ERR_AUTH_REQUIRED;
    }

    if (status != 200) {
        ESP_LOGW(TAG, "GET /v1/me/player returned HTTP %d", status);
        free(resp_buf);
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_FAIL;
    }

    cJSON *root = cJSON_Parse((const char *)resp_buf);
    free(resp_buf);
    if (!root) {
        xSemaphoreGiveRecursive(s_mutex);
        return ESP_FAIL;
    }

    cJSON *is_playing = cJSON_GetObjectItem(root, "is_playing");
    out->is_playing = cJSON_IsTrue(is_playing);

    cJSON *item = cJSON_GetObjectItem(root, "item");
    if (cJSON_IsObject(item)) {
        out->has_track = true;
        cJSON *id = cJSON_GetObjectItem(item, "id");
        cJSON *name = cJSON_GetObjectItem(item, "name");
        if (cJSON_IsString(id)) {
            strlcpy(out->track_id, id->valuestring, sizeof(out->track_id));
        }
        if (cJSON_IsString(name)) {
            strlcpy(out->track_name, name->valuestring, sizeof(out->track_name));
        }

        cJSON *artists = cJSON_GetObjectItem(item, "artists");
        if (cJSON_IsArray(artists) && cJSON_GetArraySize(artists) > 0) {
            cJSON *first = cJSON_GetArrayItem(artists, 0);
            cJSON *aname = cJSON_GetObjectItem(first, "name");
            if (cJSON_IsString(aname)) {
                strlcpy(out->artist_name, aname->valuestring, sizeof(out->artist_name));
            }
        }

        // Select ~300x300 cover image (ideal balance of speed & clarity on 466x466)
        cJSON *album = cJSON_GetObjectItem(item, "album");
        cJSON *images = album ? cJSON_GetObjectItem(album, "images") : NULL;
        if (cJSON_IsArray(images)) {
            int n = cJSON_GetArraySize(images);
            const char *chosen_url = NULL;
            for (int i = 0; i < n; i++) {
                cJSON *img = cJSON_GetArrayItem(images, i);
                cJSON *w = cJSON_GetObjectItem(img, "width");
                cJSON *u = cJSON_GetObjectItem(img, "url");
                if (cJSON_IsString(u)) {
                    if (!chosen_url) {
                        chosen_url = u->valuestring;
                    }
                    if (cJSON_IsNumber(w) && w->valueint >= 250 && w->valueint <= 400) {
                        chosen_url = u->valuestring;
                        break;
                    }
                }
            }
            if (chosen_url) {
                strlcpy(out->image_url, chosen_url, sizeof(out->image_url));
            }
        }
    }

    cJSON_Delete(root);
    xSemaphoreGiveRecursive(s_mutex);
    return ESP_OK;
}

static esp_err_t send_player_command(const char *url, esp_http_client_method_t method)
{
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);

    esp_err_t err = ensure_valid_token();
    if (err != ESP_OK) {
        xSemaphoreGiveRecursive(s_mutex);
        return err;
    }

    char auth_hdr[APP_SPOTIFY_TOKEN_MAX + 16];
    snprintf(auth_hdr, sizeof(auth_hdr), "Bearer %s", s_access_token);

    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 6000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_http_client_set_header(client, "Authorization", auth_hdr);
    esp_http_client_set_header(client, "Content-Length", "0");

    err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    xSemaphoreGiveRecursive(s_mutex);

    if (err == ESP_OK && (status == 200 || status == 202 || status == 204)) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "Player command %s failed: err=%s status=%d", url, esp_err_to_name(err), status);
    return (status == 401) ? SPOTIFY_ERR_AUTH_REQUIRED : ESP_FAIL;
}

esp_err_t spotify_play(void)
{
    return send_player_command("https://api.spotify.com/v1/me/player/play", HTTP_METHOD_PUT);
}

esp_err_t spotify_pause(void)
{
    return send_player_command("https://api.spotify.com/v1/me/player/pause", HTTP_METHOD_PUT);
}

esp_err_t spotify_next_track(void)
{
    return send_player_command("https://api.spotify.com/v1/me/player/next", HTTP_METHOD_POST);
}

esp_err_t spotify_prev_track(void)
{
    return send_player_command("https://api.spotify.com/v1/me/player/previous", HTTP_METHOD_POST);
}

esp_err_t spotify_download_image(const char *url, uint8_t *out_buf, size_t max_len, size_t *out_len)
{
    if (!url || !out_buf || !out_len || max_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_len = 0;

    http_buf_t hb = { .buf = out_buf, .len = 0, .cap = max_len, .overflow = false };
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .event_handler = http_event_handler,
        .user_data = &hb,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || status != 200 || hb.overflow || hb.len == 0) {
        ESP_LOGW(TAG, "Image download failed: err=%s status=%d len=%u overflow=%d",
                 esp_err_to_name(err), status, (unsigned)hb.len, hb.overflow);
        return ESP_FAIL;
    }

    *out_len = hb.len;
    return ESP_OK;
}

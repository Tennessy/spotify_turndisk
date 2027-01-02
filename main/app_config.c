#include "app_config.h"

#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "app_config";
static const char *NVS_NS = "turntable";

static void read_nvs_str(nvs_handle_t h, const char *key, char *dst, size_t max_len)
{
    size_t len = max_len;
    esp_err_t err = nvs_get_str(h, key, dst, &len);
    if (err != ESP_OK) {
        dst[0] = '\0';
    }
}

esp_err_t app_config_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash partition due to version/page issue");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

esp_err_t app_config_load(app_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->display_rot_deg = 270; // Default orientation (USB port at bottom on Waveshare 1.43")

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        read_nvs_str(h, "wifi_ssid", cfg->wifi_ssid, sizeof(cfg->wifi_ssid));
        read_nvs_str(h, "wifi_pass", cfg->wifi_pass, sizeof(cfg->wifi_pass));
        read_nvs_str(h, "sp_cid", cfg->spotify_client_id, sizeof(cfg->spotify_client_id));
        read_nvs_str(h, "sp_uri", cfg->spotify_redirect_uri, sizeof(cfg->spotify_redirect_uri));
        read_nvs_str(h, "sp_rtok", cfg->spotify_refresh_token, sizeof(cfg->spotify_refresh_token));
        uint16_t rot = 270;
        if (nvs_get_u16(h, "disp_rot", &rot) == ESP_OK &&
            (rot == 0 || rot == 90 || rot == 180 || rot == 270)) {
            cfg->display_rot_deg = rot;
        }
        nvs_close(h);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Failed to open NVS: %s", esp_err_to_name(err));
        return err;
    }

    // Apply Kconfig defaults if NVS values are empty
    if (cfg->spotify_client_id[0] == '\0' && strlen(CONFIG_SPOTIFY_DEFAULT_CLIENT_ID) > 0) {
        strlcpy(cfg->spotify_client_id, CONFIG_SPOTIFY_DEFAULT_CLIENT_ID, sizeof(cfg->spotify_client_id));
    }
    if (cfg->spotify_redirect_uri[0] == '\0' && strlen(CONFIG_SPOTIFY_DEFAULT_REDIRECT_URI) > 0) {
        strlcpy(cfg->spotify_redirect_uri, CONFIG_SPOTIFY_DEFAULT_REDIRECT_URI, sizeof(cfg->spotify_redirect_uri));
    }

    return ESP_OK;
}

esp_err_t app_config_save_wifi(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "wifi_ssid", ssid ? ssid : "");
    if (err == ESP_OK) {
        err = nvs_set_str(h, "wifi_pass", pass ? pass : "");
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Saved Wi-Fi credentials for SSID '%s'", ssid ? ssid : "");
    return err;
}

esp_err_t app_config_save_spotify_app(const char *client_id, const char *redirect_uri)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (client_id && client_id[0] != '\0') {
        err = nvs_set_str(h, "sp_cid", client_id);
    }
    if (err == ESP_OK && redirect_uri && redirect_uri[0] != '\0') {
        err = nvs_set_str(h, "sp_uri", redirect_uri);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

esp_err_t app_config_save_refresh_token(const char *refresh_token)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "sp_rtok", refresh_token ? refresh_token : "");
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Saved Spotify refresh token in NVS");
    return err;
}

esp_err_t app_config_clear_spotify_token(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_erase_key(h, "sp_rtok");
    err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Cleared Spotify refresh token from NVS");
    return err;
}

esp_err_t app_config_save_display_rot(uint16_t deg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u16(h, "disp_rot", deg);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Saved display rotation: %u deg", deg);
    return err;
}

bool app_config_has_wifi(const app_config_t *cfg)
{
    return cfg && cfg->wifi_ssid[0] != '\0';
}

bool app_config_has_spotify_app(const app_config_t *cfg)
{
    return cfg && cfg->spotify_client_id[0] != '\0' && cfg->spotify_redirect_uri[0] != '\0';
}

bool app_config_has_spotify_token(const app_config_t *cfg)
{
    return cfg && cfg->spotify_refresh_token[0] != '\0';
}

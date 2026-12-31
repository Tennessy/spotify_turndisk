#include "wifi_manager.h"
#include "dns_captive.h"

#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

static const char *TAG = "wifi_mgr";
static const int MAX_STA_RETRIES = 6;

static wifi_mgr_cb_t s_cb = NULL;
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;
static int s_retry_count = 0;
static bool s_connected = false;
static bool s_ap_mode = false;
static char s_ip_str[20] = "";

#define MAX_CACHED_APS 16
static wifi_ap_record_t s_cached_aps[MAX_CACHED_APS];
static uint16_t s_cached_ap_count = 0;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START && !s_ap_mode) {
            esp_wifi_connect();
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            s_connected = false;
            s_ip_str[0] = '\0';
            if (!s_ap_mode) {
                if (s_retry_count < MAX_STA_RETRIES) {
                    s_retry_count++;
                    ESP_LOGW(TAG, "Wi-Fi disconnected, retrying (%d/%d)...", s_retry_count, MAX_STA_RETRIES);
                    esp_wifi_connect();
                } else {
                    ESP_LOGE(TAG, "Wi-Fi connection failed after %d retries", MAX_STA_RETRIES);
                    if (s_cb) {
                        s_cb(WIFI_MGR_EVT_STA_FAILED, NULL);
                    }
                }
            }
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        s_connected = true;
        ESP_LOGI(TAG, "Connected to Wi-Fi! IP: %s", s_ip_str);
        if (s_cb) {
            s_cb(WIFI_MGR_EVT_STA_CONNECTED, s_ip_str);
        }
    }
}

esp_err_t wifi_manager_init(wifi_mgr_cb_t cb)
{
    s_cb = cb;

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    (void)s_sta_netif;
    (void)s_ap_netif;

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    return ESP_OK;
}

esp_err_t wifi_manager_start_sta(const char *ssid, const char *password)
{
    dns_captive_stop();
    esp_wifi_stop();

    s_ap_mode = false;
    s_connected = false;
    s_retry_count = 0;
    s_ip_str[0] = '\0';

    wifi_config_t wifi_cfg = { 0 };
    strlcpy((char *)wifi_cfg.sta.ssid, ssid, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, password ? password : "", sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = (password && password[0] != '\0')
                                      ? WIFI_AUTH_WPA2_PSK
                                      : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID '%s'...", ssid);
    return ESP_OK;
}

esp_err_t wifi_manager_start_ap(void)
{
    esp_wifi_stop();

    s_ap_mode = true;
    s_connected = false;
    strlcpy(s_ip_str, "192.168.4.1", sizeof(s_ip_str));

    wifi_config_t ap_cfg = { 0 };
    strlcpy((char *)ap_cfg.ap.ssid, WIFI_AP_SSID, sizeof(ap_cfg.ap.ssid));
    ap_cfg.ap.ssid_len = strlen(WIFI_AP_SSID);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;

    // APSTA mode allows scanning nearby Wi-Fi networks while serving the SoftAP
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Pre-scan nearby Wi-Fi networks before clients connect (avoids AP channel-hop drops)
    wifi_manager_refresh_scan_cache();

    dns_captive_start();
    ESP_LOGI(TAG, "SoftAP '%s' started on 192.168.4.1 (%u networks cached)",
             WIFI_AP_SSID, s_cached_ap_count);

    if (s_cb) {
        s_cb(WIFI_MGR_EVT_AP_STARTED, s_ip_str);
    }
    return ESP_OK;
}

esp_err_t wifi_manager_scan(wifi_ap_record_t *out_records, uint16_t *inout_count)
{
    if (!out_records || !inout_count || *inout_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_scan_config_t scan_cfg = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = 80,
        .scan_time.active.max = 150,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
        *inout_count = 0;
        return err;
    }

    return esp_wifi_scan_get_ap_records(inout_count, out_records);
}

esp_err_t wifi_manager_refresh_scan_cache(void)
{
    wifi_ap_record_t raw[24];
    uint16_t raw_count = 24;
    esp_err_t err = wifi_manager_scan(raw, &raw_count);
    if (err != ESP_OK) {
        return err;
    }

    // Deduplicate SSIDs (keep strongest RSSI, esp_wifi returns sorted by RSSI desc)
    uint16_t out_n = 0;
    for (uint16_t i = 0; i < raw_count && out_n < MAX_CACHED_APS; i++) {
        if (raw[i].ssid[0] == '\0') {
            continue;
        }
        bool dup = false;
        for (uint16_t j = 0; j < out_n; j++) {
            if (strcmp((const char *)s_cached_aps[j].ssid, (const char *)raw[i].ssid) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            s_cached_aps[out_n++] = raw[i];
        }
    }
    s_cached_ap_count = out_n;
    ESP_LOGI(TAG, "Cached %u unique Wi-Fi networks", s_cached_ap_count);
    return ESP_OK;
}

void wifi_manager_get_cached_scan(const wifi_ap_record_t **out_records, uint16_t *out_count)
{
    if (out_records) {
        *out_records = s_cached_aps;
    }
    if (out_count) {
        *out_count = s_cached_ap_count;
    }
}

bool wifi_manager_is_connected(void)
{
    return s_connected;
}

bool wifi_manager_is_ap_mode(void)
{
    return s_ap_mode;
}

void wifi_manager_get_ip(char *buf, size_t len)
{
    if (buf && len > 0) {
        strlcpy(buf, s_ip_str, len);
    }
}

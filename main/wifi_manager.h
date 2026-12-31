#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_wifi_types.h"

#define WIFI_AP_SSID "TourneDisque-Setup"

typedef enum {
    WIFI_MGR_EVT_STA_CONNECTED,
    WIFI_MGR_EVT_STA_FAILED,
    WIFI_MGR_EVT_AP_STARTED,
} wifi_mgr_event_t;

typedef void (*wifi_mgr_cb_t)(wifi_mgr_event_t evt, const char *ip_str);

esp_err_t wifi_manager_init(wifi_mgr_cb_t cb);
esp_err_t wifi_manager_start_sta(const char *ssid, const char *password);
esp_err_t wifi_manager_start_ap(void);
esp_err_t wifi_manager_scan(wifi_ap_record_t *out_records, uint16_t *inout_count);
esp_err_t wifi_manager_refresh_scan_cache(void);
void wifi_manager_get_cached_scan(const wifi_ap_record_t **out_records, uint16_t *out_count);

bool wifi_manager_is_connected(void);
bool wifi_manager_is_ap_mode(void);
void wifi_manager_get_ip(char *buf, size_t len);

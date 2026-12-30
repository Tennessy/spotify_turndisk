#pragma once

#include "esp_err.h"

/**
 * Start a lightweight UDP DNS server on port 53 that resolves all A queries
 * to the ESP32 SoftAP IP (192.168.4.1), triggering smartphone captive portals.
 */
esp_err_t dns_captive_start(void);
void dns_captive_stop(void);

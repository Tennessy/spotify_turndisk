#include "dns_captive.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "dns_captive";
static TaskHandle_t s_dns_task = NULL;
static int s_sock = -1;
static volatile bool s_running = false;

static void dns_task(void *arg)
{
    uint8_t rx_buf[512];
    uint8_t tx_buf[512];
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    while (s_running) {
        int len = recvfrom(s_sock, rx_buf, sizeof(rx_buf), 0,
                           (struct sockaddr *)&client_addr, &addr_len);
        if (len < 12) {
            if (!s_running) {
                break;
            }
            continue;
        }

        // Build minimal DNS response pointing to 192.168.4.1
        if (len + 16 > (int)sizeof(tx_buf)) {
            continue;
        }
        memcpy(tx_buf, rx_buf, len);

        // Flags: Standard response, No error
        tx_buf[2] = 0x81;
        tx_buf[3] = 0x80;
        // Answer count = 1
        tx_buf[6] = 0x00;
        tx_buf[7] = 0x01;
        // Authority & Additional = 0
        tx_buf[8] = 0x00;
        tx_buf[9] = 0x00;
        tx_buf[10] = 0x00;
        tx_buf[11] = 0x00;

        // Append answer: pointer to name at offset 12 (0xC00C)
        int pos = len;
        tx_buf[pos++] = 0xC0;
        tx_buf[pos++] = 0x0C;
        // Type A (0x0001)
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x01;
        // Class IN (0x0001)
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x01;
        // TTL = 60 seconds
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x3C;
        // RDLENGTH = 4
        tx_buf[pos++] = 0x00;
        tx_buf[pos++] = 0x04;
        // IP = 192.168.4.1
        tx_buf[pos++] = 192;
        tx_buf[pos++] = 168;
        tx_buf[pos++] = 4;
        tx_buf[pos++] = 1;

        sendto(s_sock, tx_buf, pos, 0, (struct sockaddr *)&client_addr, addr_len);
    }

    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t dns_captive_start(void)
{
    if (s_running) {
        return ESP_OK;
    }

    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "Failed to create UDP socket");
        return ESP_FAIL;
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(s_sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "Failed to bind DNS port 53");
        close(s_sock);
        s_sock = -1;
        return ESP_FAIL;
    }

    s_running = true;
    xTaskCreate(dns_task, "dns_captive", 3072, NULL, 3, &s_dns_task);
    ESP_LOGI(TAG, "Captive portal DNS server started on port 53");
    return ESP_OK;
}

void dns_captive_stop(void)
{
    if (!s_running) {
        return;
    }
    s_running = false;
    if (s_sock >= 0) {
        shutdown(s_sock, SHUT_RDWR);
    }
    ESP_LOGI(TAG, "Captive portal DNS server stopped");
}

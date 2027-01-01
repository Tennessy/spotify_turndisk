#include "jpeg_decoder.h"

#include <math.h>
#include <stdint.h>

static uint16_t rgb_to_565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

esp_err_t esp_jpeg_decode(const esp_jpeg_image_cfg_t *cfg, esp_jpeg_image_output_t *out)
{
    if (!cfg || !cfg->outbuf || !out) {
        return ESP_ERR_INVALID_ARG;
    }

    const uint16_t w = 300;
    const uint16_t h = 300;
    if (cfg->outbuf_size < (size_t)w * h * sizeof(uint16_t)) {
        return ESP_ERR_NO_MEM;
    }

    uint8_t theme = 0;
    if (cfg->indata && cfg->indata_size >= 1) {
        theme = cfg->indata[0] % 3;
    }

    uint16_t *px = (uint16_t *)cfg->outbuf;
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;

    for (uint16_t y = 0; y < h; y++) {
        for (uint16_t x = 0; x < w; x++) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float r = sqrtf(dx * dx + dy * dy) / (w * 0.5f);
            float t = (float)y / (float)h;
            float s = (float)x / (float)w;

            float rf, gf, bf;
            if (theme == 0) {
                // Sunset synthwave cover
                rf = 255.0f * (0.95f - 0.55f * t);
                gf = 180.0f * (1.0f - t) * (0.7f + 0.3f * s);
                bf = 220.0f * (0.25f + 0.70f * t);
            } else if (theme == 1) {
                // Deep ocean emerald cover
                rf = 20.0f + 90.0f * (1.0f - r) * s;
                gf = 190.0f * (0.85f - 0.45f * t);
                bf = 230.0f * (0.35f + 0.60f * s);
            } else {
                // Warm amber / vinyl classic cover
                rf = 240.0f * (0.95f - 0.35f * r);
                gf = 155.0f * (1.0f - 0.55f * t);
                bf = 55.0f + 120.0f * (1.0f - s) * t;
            }

            // Diagonal light stripe so rotation angle is unmistakably visible
            float diag = fabsf(dx + dy * 0.6f);
            if (diag < 28.0f && r > 0.3f) {
                rf = fminf(255.0f, rf + 60.0f);
                gf = fminf(255.0f, gf + 55.0f);
                bf = fminf(255.0f, bf + 50.0f);
            }

            // Subtle vinyl groove modulation
            float groove = 0.94f + 0.06f * sinf(r * 140.0f);
            rf *= groove;
            gf *= groove;
            bf *= groove;

            // Clamp
            uint8_t R = (uint8_t)(rf < 0 ? 0 : (rf > 255 ? 255 : rf));
            uint8_t G = (uint8_t)(gf < 0 ? 0 : (gf > 255 ? 255 : gf));
            uint8_t B = (uint8_t)(bf < 0 ? 0 : (bf > 255 ? 255 : bf));

            px[y * w + x] = rgb_to_565(R, G, B);
        }
    }

    out->width = w;
    out->height = h;
    return ESP_OK;
}

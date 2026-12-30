#include "web_portal.h"
#include "app_config.h"
#include "spotify_client.h"
#include "wifi_manager.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"

static const char *TAG = "web_portal";

static httpd_handle_t s_server = NULL;
static web_portal_cb_t s_cb = NULL;

// Active PKCE session state (kept in RAM only)
static char s_pkce_verifier[80] = "";
static char s_oauth_state[48] = "";

static void url_decode(const char *src, char *dst, size_t dst_size)
{
    size_t pos = 0;
    while (*src && pos + 1 < dst_size) {
        if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = { src[1], src[2], '\0' };
            dst[pos++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else if (*src == '+') {
            dst[pos++] = ' ';
            src++;
        } else {
            dst[pos++] = *src++;
        }
    }
    dst[pos] = '\0';
}

static size_t url_encode_str(const char *src, char *dst, size_t dst_size)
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

static bool extract_form_field(const char *body, const char *key, char *out, size_t out_size)
{
    size_t key_len = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            p += key_len + 1;
            const char *end = strchr(p, '&');
            size_t raw_len = end ? (size_t)(end - p) : strlen(p);
            char *tmp = malloc(raw_len + 1);
            if (!tmp) {
                return false;
            }
            memcpy(tmp, p, raw_len);
            tmp[raw_len] = '\0';
            url_decode(tmp, out, out_size);
            free(tmp);
            return true;
        }
        p = strchr(p, '&');
        if (p) {
            p++;
        }
    }
    out[0] = '\0';
    return false;
}

// ============================================================================
// HTML Pages
// ============================================================================

static const char *HTML_HEAD =
    "<!DOCTYPE html><html lang='fr'><head><meta charset='UTF-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Spotify Tourne-Disque</title>"
    "<style>"
    "*{box-sizing:border-box;margin:0;padding:0}"
    "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;"
    "background:#121212;color:#fff;min-height:100vh;display:flex;align-items:center;"
    "justify-content:center;padding:20px}"
    ".card{background:#1e1e1e;border-radius:20px;padding:28px 22px;max-width:440px;width:100%;"
    "box-shadow:0 12px 32px rgba(0,0,0,.45)}"
    "h1{font-size:1.35rem;margin-bottom:8px;text-align:center}"
    "p.sub{color:#b3b3b3;font-size:.9rem;text-align:center;margin-bottom:20px}"
    "label{display:block;font-size:.82rem;color:#b3b3b3;margin:12px 0 6px}"
    "input,select{width:100%;padding:12px 14px;border-radius:10px;border:1px solid #333;"
    "background:#2a2a2a;color:#fff;font-size:.95rem}"
    "button,.btn{display:block;width:100%;margin-top:18px;padding:13px;border:none;"
    "border-radius:999px;background:#1db954;color:#000;font-weight:700;font-size:.95rem;"
    "cursor:pointer;text-align:center;text-decoration:none}"
    "button.sec{background:#333;color:#fff;margin-top:10px}"
    ".sep{border-top:1px solid #333;margin:20px 0}"
    ".ok{color:#1db954;text-align:center;font-size:1.1rem;margin:12px 0}"
    ".err{color:#ff6b6b;text-align:center;font-size:.95rem;margin:12px 0}"
    "</style></head><body><div class='card'>";

static const char *HTML_FOOT = "</div></body></html>";

// ============================================================================
// Handlers
// ============================================================================

static esp_err_t handle_root(httpd_req_t *req)
{
    app_config_t cfg;
    app_config_load(&cfg);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, HTML_HEAD);

    if (wifi_manager_is_ap_mode()) {
        httpd_resp_sendstr_chunk(req,
            "<h1>Configuration Wi-Fi</h1>"
            "<p class='sub'>Connectez votre tourne-disque à votre réseau Wi-Fi.</p>"
            "<form method='POST' action='/api/wifi'>"
            "<label>Réseau Wi-Fi</label>"
            "<select id='ssidSel' onchange=\"document.getElementById('ssid').value=this.value\">"
            "<option value=''>Recherche des réseaux...</option></select>"
            "<label>Nom du réseau (SSID)</label>"
            "<input id='ssid' name='ssid' required placeholder='MonWiFi'>"
            "<label>Mot de passe Wi-Fi</label>"
            "<input name='pass' type='password' placeholder='Mot de passe'>"
            "<div class='sep'></div>"
            "<label>Spotify Client ID (optionnel si déjà configuré)</label>"
            "<input name='cid' value='");
        httpd_resp_sendstr_chunk(req, cfg.spotify_client_id);
        httpd_resp_sendstr_chunk(req,
            "' placeholder='32 caractères du Spotify Dashboard'>"
            "<label>Redirect URI (GitHub Pages)</label>"
            "<input name='uri' value='");
        httpd_resp_sendstr_chunk(req, cfg.spotify_redirect_uri);
        httpd_resp_sendstr_chunk(req,
            "' placeholder='https://user.github.io/repo/callback.html'>"
            "<button type='submit'>Enregistrer et connecter</button>"
            "</form>"
            "<script>"
            "fetch('/api/scan').then(r=>r.json()).then(list=>{"
            "const s=document.getElementById('ssidSel');"
            "s.innerHTML='<option value=\"\">-- Choisir un réseau --</option>';"
            "list.forEach(n=>{const o=document.createElement('option');"
            "o.value=n.ssid;o.textContent=n.ssid+' ('+n.rssi+' dBm)';s.appendChild(o);});"
            "}).catch(()=>{});"
            "</script>");
    } else {
        httpd_resp_sendstr_chunk(req,
            "<h1>Spotify Tourne-Disque</h1>"
            "<p class='sub'>Connecté au Wi-Fi. Configurez votre application Spotify ci-dessous.</p>"
            "<a class='btn' href='/auth'>Se connecter à Spotify</a>"
            "<div class='sep'></div>"
            "<form method='POST' action='/api/spotify-config'>"
            "<label>Spotify Client ID</label>"
            "<input name='cid' required value='");
        httpd_resp_sendstr_chunk(req, cfg.spotify_client_id);
        httpd_resp_sendstr_chunk(req,
            "'><label>Redirect URI (GitHub Pages)</label>"
            "<input name='uri' required value='");
        httpd_resp_sendstr_chunk(req, cfg.spotify_redirect_uri);
        httpd_resp_sendstr_chunk(req,
            "'><button type='submit' class='sec'>Mettre à jour la config Spotify</button></form>");
    }

    httpd_resp_sendstr_chunk(req, HTML_FOOT);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t handle_scan(httpd_req_t *req)
{
    wifi_ap_record_t records[16];
    uint16_t count = 16;
    wifi_manager_scan(records, &count);

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        if (records[i].ssid[0] == '\0') {
            continue;
        }
        cJSON *obj = cJSON_CreateObject();
        cJSON_AddStringToObject(obj, "ssid", (const char *)records[i].ssid);
        cJSON_AddNumberToObject(obj, "rssi", records[i].rssi);
        cJSON_AddItemToArray(arr, obj);
    }

    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json ? json : "[]");
    free(json);
    return ESP_OK;
}

static esp_err_t handle_save_wifi(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0 || total > 1024) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    char *body = malloc(total + 1);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    int received = httpd_req_recv(req, body, total);
    if (received <= 0) {
        free(body);
        return ESP_FAIL;
    }
    body[received] = '\0';

    char ssid[APP_WIFI_SSID_MAX];
    char pass[APP_WIFI_PASS_MAX];
    char cid[APP_SPOTIFY_CID_MAX];
    char uri[APP_SPOTIFY_URI_MAX];

    extract_form_field(body, "ssid", ssid, sizeof(ssid));
    extract_form_field(body, "pass", pass, sizeof(pass));
    extract_form_field(body, "cid", cid, sizeof(cid));
    extract_form_field(body, "uri", uri, sizeof(uri));
    free(body);

    if (ssid[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID required");
        return ESP_FAIL;
    }

    app_config_save_wifi(ssid, pass);
    if (cid[0] != '\0' || uri[0] != '\0') {
        app_config_save_spotify_app(cid, uri);
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, HTML_HEAD);
    httpd_resp_sendstr_chunk(req,
        "<h1>Wi-Fi enregistré !</h1>"
        "<p class='ok'>Connexion en cours au réseau Wi-Fi...</p>"
        "<p class='sub'>Vous pouvez fermer cette page et reconnecter votre téléphone à votre Wi-Fi habituel.</p>");
    httpd_resp_sendstr_chunk(req, HTML_FOOT);
    httpd_resp_sendstr_chunk(req, NULL);

    if (s_cb) {
        s_cb(WEB_PORTAL_EVT_WIFI_SAVED);
    }
    return ESP_OK;
}

static esp_err_t handle_save_spotify_config(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0 || total > 1024) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    char *body = malloc(total + 1);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    int received = httpd_req_recv(req, body, total);
    if (received <= 0) {
        free(body);
        return ESP_FAIL;
    }
    body[received] = '\0';

    char cid[APP_SPOTIFY_CID_MAX];
    char uri[APP_SPOTIFY_URI_MAX];
    extract_form_field(body, "cid", cid, sizeof(cid));
    extract_form_field(body, "uri", uri, sizeof(uri));
    free(body);

    app_config_save_spotify_app(cid, uri);

    if (s_cb) {
        s_cb(WEB_PORTAL_EVT_SPOTIFY_CONFIG_SAVED);
    }

    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_spotify_auth(httpd_req_t *req)
{
    app_config_t cfg;
    app_config_load(&cfg);

    if (!app_config_has_spotify_app(&cfg)) {
        // Redirect to "/" so user can fill in Client ID & Redirect URI first
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "/");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }

    char challenge[64];
    if (spotify_generate_pkce(s_pkce_verifier, sizeof(s_pkce_verifier),
                              challenge, sizeof(challenge)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "PKCE generation failed");
        return ESP_FAIL;
    }

    char ip[20];
    wifi_manager_get_ip(ip, sizeof(ip));
    snprintf(s_oauth_state, sizeof(s_oauth_state), "%s_%08lx",
             ip, (unsigned long)esp_random());

    char enc_uri[512];
    url_encode_str(cfg.spotify_redirect_uri, enc_uri, sizeof(enc_uri));

    const char *scopes =
        "user-read-playback-state%20user-modify-playback-state%20user-read-currently-playing";

    char *auth_url = malloc(1280);
    if (!auth_url) {
        return ESP_ERR_NO_MEM;
    }

    snprintf(auth_url, 1280,
             "https://accounts.spotify.com/authorize?"
             "response_type=code"
             "&client_id=%s"
             "&scope=%s"
             "&redirect_uri=%s"
             "&state=%s"
             "&code_challenge_method=S256"
             "&code_challenge=%s"
             "&show_dialog=true",
             cfg.spotify_client_id, scopes, enc_uri, s_oauth_state, challenge);

    ESP_LOGI(TAG, "Redirecting smartphone to Spotify OAuth (state=%s)", s_oauth_state);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", auth_url);
    httpd_resp_send(req, NULL, 0);
    free(auth_url);
    return ESP_OK;
}

static esp_err_t handle_spotify_callback(httpd_req_t *req)
{
    size_t qlen = httpd_req_get_url_query_len(req) + 1;
    if (qlen <= 1 || qlen > 1024) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing query params");
        return ESP_FAIL;
    }

    char *query = malloc(qlen);
    char *code = malloc(512);
    char state[64] = "";
    if (!query || !code) {
        free(query);
        free(code);
        return ESP_ERR_NO_MEM;
    }

    httpd_req_get_url_query_str(req, query, qlen);
    bool has_code = (httpd_query_key_value(query, "code", code, 512) == ESP_OK);
    bool has_state = (httpd_query_key_value(query, "state", state, sizeof(state)) == ESP_OK);
    free(query);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, HTML_HEAD);

    if (!has_code || !has_state || s_oauth_state[0] == '\0' || strcmp(state, s_oauth_state) != 0) {
        ESP_LOGW(TAG, "Invalid OAuth callback state");
        httpd_resp_sendstr_chunk(req,
            "<h1>Erreur d'authentification</h1>"
            "<p class='err'>Session expirée ou état invalide. Veuillez rescanner le QR code.</p>"
            "<a class='btn' href='/auth'>Réessayer</a>");
        httpd_resp_sendstr_chunk(req, HTML_FOOT);
        httpd_resp_sendstr_chunk(req, NULL);
        free(code);
        return ESP_OK;
    }

    app_config_t cfg;
    app_config_load(&cfg);

    char decoded_code[512];
    url_decode(code, decoded_code, sizeof(decoded_code));
    free(code);

    esp_err_t err = spotify_exchange_code(cfg.spotify_client_id, cfg.spotify_redirect_uri,
                                          decoded_code, s_pkce_verifier);
    s_pkce_verifier[0] = '\0';
    s_oauth_state[0] = '\0';

    if (err == ESP_OK) {
        httpd_resp_sendstr_chunk(req,
            "<h1>Connecté à Spotify !</h1>"
            "<p class='ok'>Votre tourne-disque est prêt.</p>"
            "<p class='sub'>Vous pouvez fermer cette page et lancer une musique sur Spotify.</p>");
        if (s_cb) {
            s_cb(WEB_PORTAL_EVT_SPOTIFY_CONNECTED);
        }
    } else {
        httpd_resp_sendstr_chunk(req,
            "<h1>Échec de connexion</h1>"
            "<p class='err'>Impossible d'échanger le code Spotify. Vérifiez votre Client ID et Redirect URI.</p>"
            "<a class='btn' href='/'>Vérifier la configuration</a>");
    }

    httpd_resp_sendstr_chunk(req, HTML_FOOT);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t handle_not_found(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    if (wifi_manager_is_ap_mode()) {
        // Captive portal redirect to 192.168.4.1
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }
    httpd_resp_send_404(req);
    return ESP_FAIL;
}

esp_err_t web_portal_start(web_portal_cb_t cb)
{
    s_cb = cb;
    if (s_server) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 10;
    config.stack_size = 8192;
    config.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                   .method = HTTP_GET,  .handler = handle_root },
        { .uri = "/api/scan",           .method = HTTP_GET,  .handler = handle_scan },
        { .uri = "/api/wifi",           .method = HTTP_POST, .handler = handle_save_wifi },
        { .uri = "/api/spotify-config", .method = HTTP_POST, .handler = handle_save_spotify_config },
        { .uri = "/auth",               .method = HTTP_GET,  .handler = handle_spotify_auth },
        { .uri = "/callback",           .method = HTTP_GET,  .handler = handle_spotify_callback },
    };

    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_server, &uris[i]);
    }
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, handle_not_found);

    ESP_LOGI(TAG, "Web portal started on port 80");
    return ESP_OK;
}

void web_portal_stop(void)
{
    if (s_server) {
        httpd_stop(s_server);
        s_server = NULL;
        ESP_LOGI(TAG, "Web portal stopped");
    }
}

// Wi-Fi, the phone setup network, internet time, the settings web page, weather and updates over Wi-Fi.
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <math.h>
#include <sys/socket.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include <fcntl.h>
#include "lwip/sockets.h"
#include "driver/temperature_sensor.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "knob.h"
#include "icons.h"

net_info_t net;
static esp_netif_t *sta, *ap;
static httpd_handle_t server;
static volatile bool net_web_close_later; static int64_t web_last, setup_done_at, retry_at; static int retries; static bool joining; static bool sntp_on, dns_on;
extern const char web_html[] asm("_binary_web_html_start");

// ---- Wi-Fi
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        net.state = retries > 4 ? NET_FAILED : NET_CONNECTING; net.ip[0] = 0; if (net.setup && !joining) return; retry_at = esp_timer_get_time() + (retries < 6 ? 2 : 30) * 1000000LL; retries++;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data; snprintf(net.ip, sizeof net.ip, IPSTR, IP2STR(&e->ip_info.ip)); net.state = NET_ONLINE; retries = 0; cloud_weather_now();
        wifi_ap_record_t r; if (esp_wifi_sta_get_ap_info(&r) == ESP_OK) { net.rssi = r.rssi; snprintf(net.ssid, sizeof net.ssid, "%s", (char *)r.ssid); }
        if (!sntp_on) { esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org"); esp_netif_sntp_init(&c); sntp_on = true; }
        if (net.setup) setup_done_at = esp_timer_get_time() + 20 * 1000000LL;   // let the phone show the result, then close
        LOG("wifi online %s", net.ip);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) net.setup_joined = true;
}
static bool have_credentials(void) { wifi_config_t c = {0}; return esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0]; }
void net_start(void) {
    ESP_ERROR_CHECK(esp_netif_init()); ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta = esp_netif_create_default_wifi_sta(); ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(sta, "desk-knob");
    wifi_init_config_t c = WIFI_INIT_CONFIG_DEFAULT(); ESP_ERROR_CHECK(esp_wifi_init(&c)); esp_wifi_set_storage(WIFI_STORAGE_FLASH);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL); esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA); esp_wifi_start(); esp_wifi_set_ps(WIFI_PS_NONE);   // no power saving while the screen is on: replies arrive without waiting for a beacon
    if (have_credentials()) { wifi_config_t w; esp_wifi_get_config(WIFI_IF_STA, &w); snprintf(net.ssid, sizeof net.ssid, "%s", (char *)w.sta.ssid); net.state = NET_CONNECTING; esp_wifi_connect(); }
}

void net_power_save(bool on) { static int now = -1; if (now != on) { now = on; esp_wifi_set_ps(on ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE); } }

// ---- setup network: a tiny DNS server sends every name to the knob, so phones open the page by themselves
static void dns_task(void *arg) {
    int s = socket(AF_INET, SOCK_DGRAM, 0); struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53)};
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a)) { LOG("dns failed"); vTaskDelete(NULL); }
    struct timeval tv = {.tv_sec = 1}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint8_t b[512];
    while (dns_on) {
        struct sockaddr_in from; socklen_t fl = sizeof from; int n = recvfrom(s, b, sizeof b - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12 || (b[2] & 0x80)) continue;
        int q = 12; while (q < n && b[q]) q += b[q] + 1; q += 5; if (q > n) continue;
        b[2] = 0x81; b[3] = 0x80; b[6] = 0; b[7] = 1; b[8] = b[9] = b[10] = b[11] = 0;
        uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1}; memcpy(b + q, ans, sizeof ans);
        sendto(s, b, q + sizeof ans, 0, (struct sockaddr *)&from, fl);
    }
    close(s); vTaskDelete(NULL);
}
void net_setup(bool on) {
    if (on == net.setup) return;
    if (on) {
        for (int i = 0; i < 8; i++) net.setup_pass[i] = '0' + esp_random() % 10; net.setup_pass[8] = 0;
        wifi_config_t a = {.ap = {.ssid = "Desk knob setup", .ssid_len = 15, .channel = 1, .max_connection = 2, .authmode = WIFI_AUTH_WPA2_PSK}};
        memcpy(a.ap.password, net.setup_pass, 9);
        retry_at = 0; esp_wifi_disconnect();   // stop searching for the old network, so the setup network stays on one channel
        esp_err_t e1 = esp_wifi_set_mode(WIFI_MODE_APSTA), e2 = esp_wifi_set_config(WIFI_IF_AP, &a);
        wifi_mode_t m; esp_wifi_get_mode(&m); uint8_t ch; wifi_second_chan_t sc; esp_wifi_get_channel(&ch, &sc);
        LOG("setup network: mode %s, config %s, now mode %d channel %d", esp_err_to_name(e1), esp_err_to_name(e2), m, ch);
        net.setup = true; net.setup_joined = false; setup_done_at = 0; dns_on = true; xTaskCreatePinnedToCore(dns_task, "dns", 3072, NULL, 3, NULL, 0); net_web(true);
    } else { dns_on = false; net.setup = false; joining = false; esp_wifi_set_mode(WIFI_MODE_STA); if (!net.ip[0]) { net_web(false); if (have_credentials()) { retries = 0; esp_wifi_connect(); } } }
    LOG("setup network %s", on ? "on" : "off");
}

// ---- device stats, for the settings page and the knob's About page
float chip_temp(void) {
    static temperature_sensor_handle_t t; static bool tried; float c = -100;
    if (!tried) { tried = true; temperature_sensor_config_t k = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80); if (temperature_sensor_install(&k, &t) || temperature_sensor_enable(t)) t = NULL; }
    if (t) temperature_sensor_get_celsius(t, &c); return c;
}
int sockets_used(void) { int n = 0; for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; fd++) if (fcntl(fd, F_GETFL, 0) >= 0) n++; return n; }
const char *reset_text(void) {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "Power on"; case ESP_RST_SW: return "Restarted by the knob"; case ESP_RST_PANIC: return "Crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "Watchdog"; case ESP_RST_BROWNOUT: return "Low power";
    case ESP_RST_USB: return "USB"; case ESP_RST_DEEPSLEEP: return "Wake from sleep"; case ESP_RST_EXT: return "Reset button"; default: return "Other";
    }
}
static void add_dev(cJSON *o) {
    esp_chip_info_t ci; esp_chip_info(&ci); const esp_partition_t *run = esp_ota_get_running_partition();
    cJSON_AddNumberToObject(o, "temp", (int)lroundf(chip_temp())); cJSON_AddStringToObject(o, "reset", reset_text());
    cJSON_AddNumberToObject(o, "int_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024); cJSON_AddNumberToObject(o, "int_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024);
    cJSON_AddNumberToObject(o, "int_total", heap_caps_get_total_size(MALLOC_CAP_INTERNAL) / 1024);
    cJSON_AddNumberToObject(o, "ps_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024); cJSON_AddNumberToObject(o, "ps_total", heap_caps_get_total_size(MALLOC_CAP_SPIRAM) / 1024);
    cJSON_AddNumberToObject(o, "sockets", sockets_used()); cJSON_AddNumberToObject(o, "sockets_max", CONFIG_LWIP_MAX_SOCKETS);
    cJSON_AddNumberToObject(o, "cores", ci.cores); cJSON_AddNumberToObject(o, "rev", ci.revision / 100.0); cJSON_AddStringToObject(o, "idf", esp_get_idf_version());
    cJSON_AddStringToObject(o, "slot", run ? run->label : "?"); cJSON_AddNumberToObject(o, "app_kb", run ? run->size / 1024 : 0);
    cJSON_AddBoolToObject(o, "ha", ha.connected); cJSON_AddBoolToObject(o, "ha_set", ha.configured); cJSON_AddBoolToObject(o, "spotify", spotify.linked);
    cJSON_AddBoolToObject(o, "helper", HELPER_ON()); cJSON_AddBoolToObject(o, "usb", usb_host_awake());
}

// ---- settings page
static bool on_setup_network(httpd_req_t *r) {   // the request came in on the knob's own setup network, not the home network
    struct sockaddr_in6 a; socklen_t n = sizeof a; int fd = httpd_req_to_sockfd(r);
    if (getsockname(fd, (struct sockaddr *)&a, &n)) return false;
    uint32_t ip = a.sin6_family == AF_INET ? ((struct sockaddr_in *)&a)->sin_addr.s_addr : a.sin6_addr.un.u32_addr[3];   // IPv4, or IPv4 mapped into IPv6
    return ip == htonl(0xC0A80401);   // 192.168.4.1
}
static int bad_codes; static int64_t locked_until;
static bool allowed(httpd_req_t *r) {
    if (net.setup && on_setup_network(r)) return true;   // the setup network has its own password, shown only on the knob
    int64_t t = esp_timer_get_time();
    if (t < locked_until) { httpd_resp_set_status(r, "429 Too Many Requests"); httpd_resp_sendstr(r, "{\"error\":\"locked\"}"); return false; }
    char c[8] = ""; httpd_req_get_hdr_value_str(r, "X-Code", c, sizeof c);
    if (!net.code[0] || strcmp(c, net.code)) {   // five wrong codes: locked for a minute, then the page closes, so guessing cannot work
        if (c[0] && ++bad_codes >= 5) { bad_codes = 0; locked_until = t + 60 * 1000000LL; LOG("settings page: 5 wrong codes, locked"); if (++net.lockouts >= 3) { net.lockouts = 0; locked_until = 0; net_web_close_later = true; } }
        httpd_resp_set_status(r, "403 Forbidden"); httpd_resp_sendstr(r, "{\"error\":\"code\"}"); return false;
    }
    bad_codes = 0; return true;
}
static char *body(httpd_req_t *r, size_t max) {
    if (r->content_len > max) return NULL;
    char *b = calloc(1, r->content_len + 1); size_t got = 0;
    while (b && got < r->content_len) { int k = httpd_req_recv(r, b + got, r->content_len - got); if (k <= 0) { free(b); return NULL; } got += k; }
    return b;
}
static esp_err_t json(httpd_req_t *r, cJSON *j) { char *s = cJSON_PrintUnformatted(j); httpd_resp_set_type(r, "application/json"); httpd_resp_set_hdr(r, "Cache-Control", "no-store"); httpd_resp_sendstr(r, s); free(s); cJSON_Delete(j); return ESP_OK; }
static void add_cfg(cJSON *o, const cfg_t *c) {
    cJSON_AddNumberToObject(o, "bright", c->bright); cJSON_AddNumberToObject(o, "face", c->face); cJSON_AddNumberToObject(o, "os", c->os); cJSON_AddNumberToObject(o, "screens", c->screens);
    cJSON_AddNumberToObject(o, "dim", slp.dim); cJSON_AddNumberToObject(o, "off", slp.off); cJSON_AddNumberToObject(o, "night", slp.night); cJSON_AddNumberToObject(o, "nstart", slp.nstart); cJSON_AddNumberToObject(o, "nend", slp.nend); cJSON_AddNumberToObject(o, "nmode", slp.nmode);
    cJSON_AddNumberToObject(o, "lat", c->lat); cJSON_AddNumberToObject(o, "lon", c->lon); cJSON_AddStringToObject(o, "tz", c->tz); cJSON_AddStringToObject(o, "tzname", c->tzname); cJSON_AddStringToObject(o, "place", c->place);
}
static esp_err_t page(httpd_req_t *r) { web_last = esp_timer_get_time(); httpd_resp_set_type(r, "text/html; charset=utf-8"); httpd_resp_set_hdr(r, "Cache-Control", "no-store"); return httpd_resp_sendstr(r, web_html); }
static esp_err_t elsewhere(httpd_req_t *r) { httpd_resp_set_status(r, "302 Found"); httpd_resp_set_hdr(r, "Location", net.setup && !net.ip[0] ? "http://192.168.4.1/" : "/"); return httpd_resp_sendstr(r, ""); }
static esp_err_t state(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    cJSON *j = cJSON_CreateObject(); cJSON_AddStringToObject(j, "version", knob_version); cJSON_AddBoolToObject(j, "setup", net.setup);
    cJSON_AddStringToObject(j, "ssid", net.ssid); cJSON_AddStringToObject(j, "ip", net.ip); cJSON_AddNumberToObject(j, "rssi", net.rssi);
    cJSON_AddStringToObject(j, "wifi", net.state == NET_ONLINE ? "online" : net.state == NET_CONNECTING ? "connecting" : net.state == NET_FAILED ? "failed" : "off");
    cJSON_AddNumberToObject(j, "uptime", esp_timer_get_time() / 1000000); cJSON_AddNumberToObject(j, "reset", esp_reset_reason()); cJSON_AddNumberToObject(j, "psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    cJSON *a = cJSON_AddArrayToObject(j, "apps"); for (int i = 0; i < APP_COUNT; i++) cJSON_AddItemToArray(a, cJSON_CreateString(app_names[i]));
    if (weather.valid) { cJSON *w = cJSON_AddObjectToObject(j, "weather"); cJSON_AddNumberToObject(w, "temp", weather.temp); cJSON_AddStringToObject(w, "text", weather_text(weather.code)); }
    add_dev(cJSON_AddObjectToObject(j, "dev"));
    add_cfg(cJSON_AddObjectToObject(j, "cfg"), &cfg); return json(r, j);
}
static esp_err_t settings(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 2048); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b);
    if (!j) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad settings"); return ESP_OK; }
    cfg_t c = cfg; cJSON *v;
#define NUM(k, f, lo, hi) if ((v = cJSON_GetObjectItem(j, k)) && cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi) c.f = v->valuedouble
#define STR(k, f) if ((v = cJSON_GetObjectItem(j, k)) && cJSON_IsString(v) && strlen(v->valuestring) < sizeof c.f) strcpy(c.f, v->valuestring)
    NUM("bright", bright, 4, 100); NUM("face", face, 0, 1); NUM("os", os, 0, 1); NUM("screens", screens, 1, 255); NUM("lat", lat, -90, 90); NUM("lon", lon, -180, 180);
    STR("tz", tz); STR("tzname", tzname); STR("place", place);
    sleep_cfg_t z = slp;
#define SNUM(k, f, lo, hi) if ((v = cJSON_GetObjectItem(j, k)) && cJSON_IsNumber(v) && v->valuedouble >= lo && v->valuedouble <= hi) z.f = v->valuedouble
    SNUM("dim", dim, 0, 60); SNUM("off", off, 0, 240); SNUM("night", night, 0, 1); SNUM("nstart", nstart, 0, 1439); SNUM("nend", nend, 0, 1439); SNUM("nmode", nmode, 0, 1);
    cJSON_Delete(j); slp_web = z; cfg_web = c; cfg_web_pending = true; cloud_weather_now();
    httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}");
}
static esp_err_t scan(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    wifi_scan_config_t sc = {.show_hidden = false}; uint16_t n = 20; wifi_ap_record_t *l = calloc(n, sizeof *l); cJSON *a = cJSON_CreateArray();
    if (l && esp_wifi_scan_start(&sc, true) == ESP_OK && esp_wifi_scan_get_ap_records(&n, l) == ESP_OK)
        for (int i = 0; i < n; i++) {
            bool dup = false; for (int k = 0; k < i; k++) if (!strcmp((char *)l[k].ssid, (char *)l[i].ssid)) dup = true;
            if (dup || !l[i].ssid[0]) continue;
            cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "ssid", (char *)l[i].ssid); cJSON_AddNumberToObject(o, "rssi", l[i].rssi); cJSON_AddBoolToObject(o, "open", l[i].authmode == WIFI_AUTH_OPEN); cJSON_AddItemToArray(a, o);
        }
    free(l); return json(r, a);
}
static esp_err_t join(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 512); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b);
    cJSON *s = j ? cJSON_GetObjectItem(j, "ssid") : NULL, *p = j ? cJSON_GetObjectItem(j, "pass") : NULL;
    if (!cJSON_IsString(s) || !cJSON_IsString(p) || !*s->valuestring || strlen(s->valuestring) > 32 || strlen(p->valuestring) > 63) { cJSON_Delete(j); httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad network"); return ESP_OK; }
    wifi_config_t w = {0}; strlcpy((char *)w.sta.ssid, s->valuestring, sizeof w.sta.ssid); strlcpy((char *)w.sta.password, p->valuestring, sizeof w.sta.password);
    w.sta.threshold.authmode = *p->valuestring ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN; cJSON_Delete(j);
    snprintf(net.ssid, sizeof net.ssid, "%s", (char *)w.sta.ssid); net.ip[0] = 0; retries = 0; net.state = NET_CONNECTING;
    joining = true; esp_wifi_disconnect(); esp_wifi_set_config(WIFI_IF_STA, &w); esp_wifi_connect();
    httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}");
}
static esp_err_t update(httpd_req_t *r) {   // new firmware: written to the other slot; the knob falls back if it does not start
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    const esp_partition_t *p = esp_ota_get_next_update_partition(NULL); esp_ota_handle_t h; if (!p || esp_ota_begin(p, OTA_WITH_SEQUENTIAL_WRITES, &h)) { httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no slot"); return ESP_OK; }
    char *b = malloc(4096); size_t left = r->content_len; bool ok = b && left > 0; LOG("update: receiving %u bytes", (unsigned)left);
    while (ok && left) { int k = httpd_req_recv(r, b, left < 4096 ? left : 4096); if (k == HTTPD_SOCK_ERR_TIMEOUT) continue; if (k <= 0 || esp_ota_write(h, b, k)) ok = false; else left -= k; }
    free(b); if (!ok) { esp_ota_abort(h); httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "upload failed"); return ESP_OK; }
    if (esp_ota_end(h) || esp_ota_set_boot_partition(p)) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "not a valid firmware file"); return ESP_OK; }
    httpd_resp_sendstr(r, "{\"ok\":true}"); LOG("update: restarting"); vTaskDelay(pdMS_TO_TICKS(500)); esp_restart(); return ESP_OK;
}
static esp_err_t sp_state(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    cJSON *j = cJSON_CreateObject(); cJSON_AddBoolToObject(j, "linked", spotify.linked); cJSON_AddStringToObject(j, "client", spotify_client()); cJSON_AddNumberToObject(j, "days", spotify_days_left());
    cJSON_AddStringToObject(j, "problem", spotify.problem); cJSON_AddStringToObject(j, "device", spotify.device); return json(r, j);
}
static esp_err_t sp_begin(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 256); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b); cJSON *c = cJSON_GetObjectItem(j, "client");
    static char url[512]; bool ok = cJSON_IsString(c) && spotify_begin(c->valuestring, url, sizeof url); cJSON_Delete(j);
    if (!ok) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "That does not look like a Client ID"); return ESP_OK; }
    cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "url", url); return json(r, o);
}
static esp_err_t sp_finish(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 2048); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b); cJSON *u = cJSON_GetObjectItem(j, "url");
    char err[96] = "No address received"; bool ok = cJSON_IsString(u) && spotify_finish(u->valuestring, err, sizeof err); cJSON_Delete(j);
    if (!ok) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, err); return ESP_OK; }
    httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}");
}
static esp_err_t sp_forget(httpd_req_t *r) { if (!allowed(r)) return ESP_OK; spotify_forget(); httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}"); }
static esp_err_t ha_state(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    cJSON *j = cJSON_CreateObject(); ha_describe(j); return json(r, j);   // never includes the token itself
}
static esp_err_t ha_link(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 1024); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b); cJSON *u = cJSON_GetObjectItem(j, "url"), *t = cJSON_GetObjectItem(j, "token");
    char err[96] = "Missing address"; bool ok = cJSON_IsString(u) && ha_setup(u->valuestring, cJSON_IsString(t) ? t->valuestring : NULL, err, sizeof err); cJSON_Delete(j);
    if (!ok) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, err); return ESP_OK; }
    httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}");
}
static esp_err_t ha_choose(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    char *b = body(r, 2048); cJSON *j = b ? cJSON_Parse(b) : NULL; free(b); cJSON *l = cJSON_GetObjectItem(j, "controls");
    const char *ids[HA_MAX]; int n = 0; for (int i = 0; i < cJSON_GetArraySize(l) && n < HA_MAX; i++) { const char *s = cJSON_GetStringValue(cJSON_GetArrayItem(l, i)); if (s) ids[n++] = s; }
    ha_pick(ids, n, cJSON_GetStringValue(cJSON_GetObjectItem(j, "bell")), cJSON_GetStringValue(cJSON_GetObjectItem(j, "cam"))); cJSON_Delete(j);
    httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":true}");
}
static esp_err_t ha_list(httpd_req_t *r) {
    web_last = esp_timer_get_time(); if (!allowed(r)) return ESP_OK;
    int cap = 64 * 1024; char *out = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM), err[96] = "No memory"; int n = out ? ha_entities(out, cap, err, sizeof err) : -1;
    if (n < 0) { free(out); httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, err); return ESP_OK; }
    httpd_resp_set_type(r, "text/plain; charset=utf-8"); httpd_resp_send(r, out, n); free(out); return ESP_OK;
}
static esp_err_t restart(httpd_req_t *r) { if (!allowed(r)) return ESP_OK; httpd_resp_sendstr(r, "{\"ok\":true}"); vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); return ESP_OK; }
static esp_err_t forget(httpd_req_t *r) {   // erase Wi-Fi details and settings
    if (!allowed(r)) return ESP_OK; httpd_resp_sendstr(r, "{\"ok\":true}"); vTaskDelay(pdMS_TO_TICKS(300)); esp_wifi_restore(); nvs_flash_erase(); esp_restart(); return ESP_OK;
}
void net_web(bool on) {
    if (on == (server != NULL)) { if (on) web_last = esp_timer_get_time(); return; }
    if (on) {
        snprintf(net.code, sizeof net.code, "%06lu", (unsigned long)(esp_random() % 1000000));
        httpd_config_t c = HTTPD_DEFAULT_CONFIG(); c.max_uri_handlers = 20; c.max_open_sockets = 4; c.stack_size = 8192; c.lru_purge_enable = true; c.uri_match_fn = httpd_uri_match_wildcard; c.core_id = 0; c.recv_wait_timeout = 10;
        if (httpd_start(&server, &c)) { server = NULL; return; }
        httpd_uri_t u[] = {{"/", HTTP_GET, page}, {"/api/state", HTTP_GET, state}, {"/api/settings", HTTP_POST, settings}, {"/api/scan", HTTP_GET, scan}, {"/api/wifi", HTTP_POST, join},
                           {"/api/update", HTTP_POST, update}, {"/api/restart", HTTP_POST, restart}, {"/api/forget", HTTP_POST, forget}, {"/api/spotify", HTTP_GET, sp_state}, {"/api/spotify/begin", HTTP_POST, sp_begin},
                           {"/api/spotify/finish", HTTP_POST, sp_finish}, {"/api/spotify/forget", HTTP_POST, sp_forget},
                           {"/api/ha", HTTP_GET, ha_state}, {"/api/ha/link", HTTP_POST, ha_link}, {"/api/ha/choose", HTTP_POST, ha_choose}, {"/api/ha/entities", HTTP_GET, ha_list}, {"/*", HTTP_GET, elsewhere}};
        for (int i = 0; i < sizeof u / sizeof *u; i++) httpd_register_uri_handler(server, &u[i]);
        web_last = esp_timer_get_time();
    } else { httpd_stop(server); server = NULL; net.code[0] = 0; }
    net.web = on; LOG("settings page %s", on ? "on" : "off");
}

void net_tick(void) {
    int64_t t = esp_timer_get_time();
    if (!net.setup && retry_at && t > retry_at && (net.state == NET_CONNECTING || net.state == NET_FAILED)) { retry_at = 0; esp_wifi_connect(); }
    if (net.setup && setup_done_at && t > setup_done_at) net_setup(false);
    if (server && !net.setup && t - web_last > 10 * 60 * 1000000LL) net_web(false);   // closes itself when unused
    if (server && net_web_close_later) { net_web_close_later = false; net_web(false); LOG("settings page closed after repeated wrong codes"); }
}

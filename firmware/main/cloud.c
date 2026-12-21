// Weather (Open-Meteo) and Spotify (Web API). One task polls and sends commands; a second one only downloads covers,
// so a slow cover never holds up a press. Connections stay open between requests (one per server).
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "mbedtls/base64.h"
#include "esp_jpeg_dec.h"
#include "knob.h"
#include "icons.h"

#define NOW() esp_timer_get_time()
weather_t weather; spotify_t spotify; volatile bool music_visible, screen_off;
static volatile bool weather_now;
static QueueHandle_t cmds;
typedef struct { sp_cmd_t c; int v; } cmd_t;

// ---- HTTPS with kept-alive connections; the body goes into a PSRAM buffer
typedef http_conn_t conn_t; typedef http_resp_t resp_t;
#define request http_request
static esp_err_t on_event(esp_http_client_event_t *e) {
    resp_t *r = e->user_data; if (!r) return ESP_OK;
    if (e->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(e->header_key, "Retry-After")) r->retry_after = atoi(e->header_value);
    else if (e->event_id == HTTP_EVENT_ON_DATA && r->buf) { int k = LV_MIN(e->data_len, r->cap - 1 - r->len); if (k > 0) { memcpy(r->buf + r->len, e->data, k); r->len += k; } }
    return ESP_OK;
}
bool http_request(conn_t *c, const char *method, const char *url, const char *token, const char *body, const char *ctype, resp_t *r) {
    char host[48] = ""; const char *p = strstr(url, "://"); if (p) { p += 3; int i = 0; while (p[i] && p[i] != '/' && i < 47) { host[i] = p[i]; i++; } host[i] = 0; }
    for (int attempt = 0; attempt < 2; attempt++) {
        r->len = 0; r->status = 0; r->retry_after = 0; if (r->buf) r->buf[0] = 0;
        if (c->h && strcmp(c->host, host)) { esp_http_client_cleanup(c->h); c->h = NULL; }
        if (!c->h) {
            esp_http_client_config_t k = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 8000, .user_agent = "desk-knob", .event_handler = on_event,
                                          .buffer_size = 4096, .buffer_size_tx = 1536, .keep_alive_enable = true};
            if (!(c->h = esp_http_client_init(&k))) return false; strlcpy(c->host, host, sizeof c->host);
        } else esp_http_client_set_url(c->h, url);
        esp_http_client_set_user_data(c->h, r);
        esp_http_client_set_method(c->h, !strcmp(method, "POST") ? HTTP_METHOD_POST : !strcmp(method, "PUT") ? HTTP_METHOD_PUT : HTTP_METHOD_GET);
        char auth[600]; if (token) { snprintf(auth, sizeof auth, "Bearer %s", token); esp_http_client_set_header(c->h, "Authorization", auth); } else esp_http_client_delete_header(c->h, "Authorization");
        if (body) { esp_http_client_set_header(c->h, "Content-Type", ctype ? ctype : "application/x-www-form-urlencoded"); esp_http_client_set_post_field(c->h, body, strlen(body)); }
        else { esp_http_client_delete_header(c->h, "Content-Type"); esp_http_client_set_post_field(c->h, NULL, 0); }
        if (esp_http_client_perform(c->h) == ESP_OK) { r->status = esp_http_client_get_status_code(c->h); if (r->buf) r->buf[r->len] = 0; return true; }
        esp_http_client_cleanup(c->h); c->h = NULL;   // the server may have closed a kept connection: once more on a fresh one
    }
    return false;
}
static conn_t api, accounts, meteo;   // used only by the cloud task
void http_close(http_conn_t *c) { if (c->h) { esp_http_client_cleanup(c->h); c->h = NULL; } }   // for servers used rarely: give the socket back

// ---- weather
const char *weather_text(int c) {
    return c == 0 ? "Clear" : c <= 2 ? "Partly cloudy" : c == 3 ? "Cloudy" : c <= 48 ? "Fog" : c <= 57 ? "Drizzle" : c <= 67 ? "Rain" : c <= 77 ? "Snow" : c <= 82 ? "Showers" : c <= 86 ? "Snow showers" : "Thunderstorm";
}
const lv_image_dsc_t *weather_icon(int c, bool day) {
    return c <= 1 ? (day ? &ic_sun : &ic_moon) : c <= 3 ? &ic_cloud : c <= 48 ? &ic_fog : c <= 67 ? &ic_rain : c <= 77 ? &ic_snow : c <= 82 ? &ic_rain : c <= 86 ? &ic_snow : &ic_storm;
}
void cloud_weather_now(void) { weather_now = true; }
static int num(cJSON *a, int i) { cJSON *v = cJSON_GetArrayItem(a, i); return cJSON_IsNumber(v) ? (int)lroundf(v->valuedouble) : 0; }
static int numx(cJSON *a, int i, float k) { cJSON *v = cJSON_GetArrayItem(a, i); return cJSON_IsNumber(v) ? (int)lroundf(v->valuedouble * k) : 0; }
static int minutes(const char *s) { return s && strlen(s) >= 16 ? atoi(s + 11) * 60 + atoi(s + 14) : -1; }   // "2026-12-21T07:42"
static void weather_get(resp_t *r) {
    char url[640]; snprintf(url, sizeof url, "https://api.open-meteo.com/v1/forecast?latitude=%.3f&longitude=%.3f"
        "&current=temperature_2m,apparent_temperature,weather_code,is_day,wind_speed_10m,wind_direction_10m,wind_gusts_10m,uv_index"
        "&hourly=temperature_2m,precipitation_probability,precipitation,weather_code,is_day&forecast_hours=13"
        "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,precipitation_sum,sunrise,sunset,uv_index_max&forecast_days=4"
        "&minutely_15=precipitation&forecast_minutely_15=8&timezone=auto", cfg.lat, cfg.lon);
    if (!request(&meteo, "GET", url, NULL, NULL, NULL, r) || r->status != 200) { LOG("weather request failed (%d)", r->status); return; }
    cJSON *j = cJSON_Parse(r->buf), *c = cJSON_GetObjectItem(j, "current"), *h = cJSON_GetObjectItem(j, "hourly"), *d = cJSON_GetObjectItem(j, "daily"), *q = cJSON_GetObjectItem(j, "minutely_15");
    cJSON *t = cJSON_GetObjectItem(c, "temperature_2m"), *w = cJSON_GetObjectItem(c, "weather_code");
    if (cJSON_IsNumber(t) && cJSON_IsNumber(w)) {
        static weather_t x; memset(&x, 0, sizeof x); x.valid = true; x.temp = (int)lroundf(t->valuedouble); x.code = w->valueint; x.at = NOW();
        cJSON *v; if ((v = cJSON_GetObjectItem(c, "is_day"))) x.day = v->valueint; if ((v = cJSON_GetObjectItem(c, "apparent_temperature"))) x.feels = lroundf(v->valuedouble);
        if ((v = cJSON_GetObjectItem(c, "wind_speed_10m"))) x.wind = lroundf(v->valuedouble);
        if ((v = cJSON_GetObjectItem(c, "wind_direction_10m"))) x.wind_dir = lroundf(v->valuedouble);
        if ((v = cJSON_GetObjectItem(c, "wind_gusts_10m"))) x.gust = lroundf(v->valuedouble);
        if ((v = cJSON_GetObjectItem(c, "uv_index"))) x.uv = lroundf(v->valuedouble);
        cJSON *ht = cJSON_GetObjectItem(h, "time"); x.hours = LV_MIN(13, cJSON_GetArraySize(ht));
        for (int i = 0; i < x.hours; i++) {
            const char *s = cJSON_GetStringValue(cJSON_GetArrayItem(ht, i)); x.h_hour[i] = s && strlen(s) >= 13 ? atoi(s + 11) : 0;
            x.h_temp[i] = num(cJSON_GetObjectItem(h, "temperature_2m"), i); x.h_rain[i] = num(cJSON_GetObjectItem(h, "precipitation_probability"), i); x.h_code[i] = num(cJSON_GetObjectItem(h, "weather_code"), i);
            x.h_mm10[i] = numx(cJSON_GetObjectItem(h, "precipitation"), i, 10); x.h_day[i] = num(cJSON_GetObjectItem(h, "is_day"), i);
        }
        cJSON *dt = cJSON_GetObjectItem(d, "time"); x.days = LV_MIN(4, cJSON_GetArraySize(dt));
        for (int i = 0; i < x.days; i++) {
            const char *s = cJSON_GetStringValue(cJSON_GetArrayItem(dt, i)); struct tm z = {0};
            if (s && sscanf(s, "%d-%d-%d", &z.tm_year, &z.tm_mon, &z.tm_mday) == 3) { z.tm_year -= 1900; z.tm_mon--; z.tm_hour = 12; mktime(&z); x.d_wday[i] = z.tm_wday; }
            x.d_hi[i] = num(cJSON_GetObjectItem(d, "temperature_2m_max"), i); x.d_lo[i] = num(cJSON_GetObjectItem(d, "temperature_2m_min"), i);
            x.d_code[i] = num(cJSON_GetObjectItem(d, "weather_code"), i); x.d_rain[i] = num(cJSON_GetObjectItem(d, "precipitation_probability_max"), i);
            x.d_mm10[i] = numx(cJSON_GetObjectItem(d, "precipitation_sum"), i, 10); x.d_uv[i] = num(cJSON_GetObjectItem(d, "uv_index_max"), i);
            x.d_rise[i] = minutes(cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItem(d, "sunrise"), i)));
            x.d_set[i] = minutes(cJSON_GetStringValue(cJSON_GetArrayItem(cJSON_GetObjectItem(d, "sunset"), i)));
        }
        cJSON *qt = cJSON_GetObjectItem(q, "time"); x.quarters = LV_MIN(8, cJSON_GetArraySize(qt));
        for (int i = 0; i < x.quarters; i++) { x.q_min[i] = minutes(cJSON_GetStringValue(cJSON_GetArrayItem(qt, i))); x.q_mm100[i] = numx(cJSON_GetObjectItem(q, "precipitation"), i, 100); }
        x.hi = x.d_hi[0]; x.lo = x.d_lo[0]; weather = x; LOG("weather %d C %s", x.temp, weather_text(x.code));
    }
    cJSON_Delete(j);
}

// ---- Spotify sign-in (PKCE: no client secret is stored on the knob)
static char client[40], refresh[400], verifier[72], sp_access[400]; static int64_t access_until; static int32_t linked_day;
const char *spotify_client(void) { return client; }
static void sp_load(void) {
    nvs_handle_t h; if (nvs_open("spotify", NVS_READONLY, &h)) return;
    size_t n = sizeof client; nvs_get_str(h, "client", client, &n); n = sizeof refresh; if (nvs_get_str(h, "refresh", refresh, &n)) refresh[0] = 0; nvs_get_i32(h, "day", &linked_day); nvs_close(h);
    spotify.linked = refresh[0] != 0;
}
static volatile bool sp_dirty;   // the cloud task's stack is in PSRAM, so flash writes happen in the UI task (cloud_save)
static void sp_save_now(void) {
    nvs_handle_t h; if (nvs_open("spotify", NVS_READWRITE, &h)) return;
    nvs_set_str(h, "client", client); nvs_set_str(h, "refresh", refresh); nvs_set_i32(h, "day", linked_day); nvs_commit(h); nvs_close(h);
}
void cloud_save(void) { if (sp_dirty) { sp_dirty = false; sp_save_now(); } }   // from the UI task
int spotify_days_left(void) { if (!spotify.linked || !linked_day || time(NULL) < 1700000000) return -1; return 180 - (int)(time(NULL) / 86400 - linked_day); }
static void b64url(const uint8_t *in, size_t n, char *out, size_t m) {
    size_t o = 0; mbedtls_base64_encode((uint8_t *)out, m, &o, in, n); out[o] = 0;
    for (char *c = out; *c; c++) { if (*c == '+') *c = '-'; else if (*c == '/') *c = '_'; else if (*c == '=') { *c = 0; break; } }
}
bool spotify_begin(const char *id, char *url, size_t n) {
    if (strlen(id) < 16 || strlen(id) >= sizeof client) return false;
    for (const char *c = id; *c; c++) if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f') || (*c >= 'A' && *c <= 'F'))) return false;
    strcpy(client, id); static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    for (int i = 0; i < 64; i++) verifier[i] = abc[esp_random() % 62]; verifier[64] = 0;
    uint8_t d[32]; mbedtls_sha256((uint8_t *)verifier, 64, d, 0); char ch[64]; b64url(d, 32, ch, sizeof ch);
    snprintf(url, n, "https://accounts.spotify.com/authorize?response_type=code&client_id=%s&scope=user-read-playback-state%%20user-modify-playback-state%%20user-read-currently-playing&redirect_uri=http%%3A%%2F%%2F127.0.0.1%%3A8888%%2Fcallback&code_challenge_method=S256&code_challenge=%s", client, ch);
    return true;
}
static bool take_tokens(resp_t *r, char *err, size_t n) {
    cJSON *j = cJSON_Parse(r->buf), *a = cJSON_GetObjectItem(j, "access_token"), *f = cJSON_GetObjectItem(j, "refresh_token"), *e = cJSON_GetObjectItem(j, "expires_in");
    bool ok = r->status == 200 && cJSON_IsString(a) && strlen(a->valuestring) < sizeof sp_access;
    if (ok) { strcpy(sp_access, a->valuestring); access_until = NOW() + (cJSON_IsNumber(e) ? e->valueint - 60 : 3000) * 1000000LL;
        if (cJSON_IsString(f) && strlen(f->valuestring) < sizeof refresh) { strcpy(refresh, f->valuestring); sp_dirty = true; } }
    else if (err) { cJSON *d = cJSON_GetObjectItem(j, "error_description"); snprintf(err, n, "Spotify said: %s", cJSON_IsString(d) ? d->valuestring : "sign-in failed"); }
    cJSON_Delete(j); return ok;
}
static resp_t big;   // shared PSRAM buffer for replies (the cloud task only)
bool spotify_finish(const char *ret, char *err, size_t n) {   // runs in the settings page's task
    const char *c = strstr(ret, "code="); if (!c || !verifier[0]) { snprintf(err, n, "Paste the whole address that starts with http://127.0.0.1"); return false; }
    char code[400]; int k = 0; for (c += 5; *c && *c != '&' && k < (int)sizeof code - 1; c++) code[k++] = *c; code[k] = 0;
    char form[700]; snprintf(form, sizeof form, "grant_type=authorization_code&code=%s&redirect_uri=http%%3A%%2F%%2F127.0.0.1%%3A8888%%2Fcallback&client_id=%s&code_verifier=%s", code, client, verifier);
    static resp_t r; if (!r.buf) { r.cap = 4096; r.buf = heap_caps_malloc(r.cap, MALLOC_CAP_SPIRAM); }
    conn_t once = {0}; bool sent = request(&once, "POST", "https://accounts.spotify.com/api/token", NULL, form, NULL, &r); if (once.h) esp_http_client_cleanup(once.h);
    if (!sent) { snprintf(err, n, "Could not reach Spotify"); return false; }
    if (!take_tokens(&r, err, n)) return false;
    linked_day = time(NULL) > 1700000000 ? time(NULL) / 86400 : 0; verifier[0] = 0; sp_save_now(); spotify.linked = true; spotify.problem[0] = 0; LOG("spotify linked"); return true;
}
void spotify_forget(void) { refresh[0] = sp_access[0] = 0; access_until = 0; linked_day = 0; sp_dirty = true; spotify.linked = spotify.active = false; }
static bool token(resp_t *r) {
    if (sp_access[0] && NOW() < access_until) return true;
    if (!refresh[0]) return false;
    char form[600]; snprintf(form, sizeof form, "grant_type=refresh_token&refresh_token=%s&client_id=%s", refresh, client);
    if (!request(&accounts, "POST", "https://accounts.spotify.com/api/token", NULL, form, NULL, r)) return false;
    bool got = take_tokens(r, NULL, 0); http_close(&accounts); if (got) return true;
    if (r->status == 400) { snprintf(spotify.problem, sizeof spotify.problem, "Sign in to Spotify again on the settings page"); spotify_forget(); }
    return false;
}

// ---- covers: decoded straight to 480 px, kept in a small cache so the next and previous songs are ready before you skip
#define SLOTS 4
typedef struct { char url[160]; uint16_t *pix; lv_image_dsc_t dsc; uint32_t accent, used; bool ok; } cover_t;
static cover_t slot[SLOTS]; static uint32_t use_n;
static SemaphoreHandle_t cover_lock; static TaskHandle_t cover_task_h;
static char want[3][160];   // current, next, previous
static volatile const char *cover_step = "idle"; static volatile int64_t cover_step_at;
#define STEP(x) do { cover_step = x; cover_step_at = NOW(); } while (0)

typedef struct { char title[96], artist[96], url[160]; } track_t;
static track_t nb[2], cur;  // next and previous song, for showing them the moment you skip; and the one playing
static cover_t *cached(const char *url) { for (int i = 0; i < SLOTS; i++) if (slot[i].ok && *url && !strcmp(slot[i].url, url)) return &slot[i]; return NULL; }
static void show_cover(cover_t *c) {   // cloud or cover task: make this the current cover
    if (spotify.cover == &c->dsc && spotify.cover_ok) return;
    c->used = ++use_n; spotify.accent = c->accent; spotify.cover = &c->dsc; spotify.cover_ok = true; spotify.cover_seq++;
}
static bool cover_fetch(conn_t *cn, resp_t *img, const char *url) {
    int64_t t0 = NOW(); if (!request(cn, "GET", url, NULL, NULL, NULL, img) || img->status != 200 || img->len < 100) { LOG("cover download failed (answer %d, %d bytes)", img->status, img->len); return false; }
    STEP("decoding");
    int64_t t1 = NOW(); cover_t *s = NULL;
    xSemaphoreTake(cover_lock, portMAX_DELAY);   // the oldest slot that nobody is looking at or waiting for
    for (int i = 0; i < SLOTS; i++) {
        cover_t *c = &slot[i]; bool busy = spotify.cover == &c->dsc; for (int k = 0; k < 3; k++) if (c->ok && *want[k] && !strcmp(c->url, want[k])) busy = true;
        if (!busy && (!s || !c->ok || (s->ok && c->used < s->used))) s = c;
    }
    if (s) { s->ok = false; s->url[0] = 0; }
    xSemaphoreGive(cover_lock);
    if (!s) return false;
    jpeg_dec_config_t c = DEFAULT_JPEG_DEC_CONFIG(); c.output_type = JPEG_PIXEL_FORMAT_RGB565_LE; jpeg_dec_handle_t d;
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)img->buf, .inbuf_len = img->len}; jpeg_dec_header_info_t info;
    if (jpeg_dec_open(&c, &d) != JPEG_ERR_OK) return false;
    if (jpeg_dec_parse_header(d, &io, &info) != JPEG_ERR_OK) { jpeg_dec_close(d); return false; }
    int w = info.width, h = info.height;
    if (w >= 480 && h >= 480 && w % 8 == 0 && h % 8 == 0) { jpeg_dec_close(d); c.scale.width = 480; c.scale.height = 480; w = h = 480; io.inbuf_remain = 0; io.inbuf = (uint8_t *)img->buf; io.inbuf_len = img->len;
        if (jpeg_dec_open(&c, &d) != JPEG_ERR_OK || jpeg_dec_parse_header(d, &io, &info) != JPEG_ERR_OK) return false; }
    if (w > 480 || h > 480) { jpeg_dec_close(d); LOG("cover size %dx%d not supported", w, h); return false; }
    if (!s->pix) s->pix = heap_caps_aligned_calloc(16, 1, 480 * 480 * 2, MALLOC_CAP_SPIRAM);
    io.outbuf = (uint8_t *)s->pix; jpeg_error_t e = jpeg_dec_process(d, &io); jpeg_dec_close(d);
    if (e != JPEG_ERR_OK) { LOG("cover decode failed %d", e); return false; }
    uint32_t r = 0, g = 0, b = 0, n = 0;   // average colour, brightened so it reads on black
    for (int y = 0; y < h; y += 8) for (int x = 0; x < w; x += 8) { uint16_t p = s->pix[y * w + x]; r += p >> 11; g += p >> 5 & 63; b += p & 31; n++; }
    r = r * 255 / 31 / n; g = g * 255 / 63 / n; b = b * 255 / 31 / n; uint32_t m = LV_MAX(r, LV_MAX(g, b)); if (m < 1) m = 1;
    float f = m < 200 ? 200.0f / m : 1; r = LV_MIN(255, r * f); g = LV_MIN(255, g * f); b = LV_MIN(255, b * f);
    s->dsc = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = w, .h = h, .stride = w * 2}, .data_size = w * h * 2, .data = (uint8_t *)s->pix};
    s->accent = r << 16 | g << 8 | b; s->used = ++use_n; strlcpy(s->url, url, sizeof s->url); s->ok = true;
    LOG("cover ready: download %lld ms, decode %lld ms, %d KB", (t1 - t0) / 1000, (NOW() - t1) / 1000, img->len / 1024);
    return true;
}
void cover_debug(void) {
    bool locked = xSemaphoreTake(cover_lock, pdMS_TO_TICKS(200)) == pdTRUE; if (locked) xSemaphoreGive(cover_lock);
    LOG("cover: step=%s for %lld s, lock %s, want0=%d chars cached=%d, next=%d prev=%d, cover_ok=%d seq=%lu, task state %d",
        cover_step, (NOW() - cover_step_at) / 1000000, locked ? "free" : "HELD", (int)strlen(want[0]), want[0][0] && cached(want[0]) != NULL, want[1][0] != 0, want[2][0] != 0,
        spotify.cover_ok, (unsigned long)spotify.cover_seq, cover_task_h ? (int)eTaskGetState(cover_task_h) : -1);
}
static void cover_task(void *arg) {
    static resp_t img; img.cap = 320 * 1024; img.buf = heap_caps_malloc(img.cap, MALLOC_CAP_SPIRAM); conn_t cn = {0};
    for (;;) {
        STEP("waiting"); ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
        for (int k = 0; k < 3; k++) {   // current first, then the neighbours
            char u[160]; xSemaphoreTake(cover_lock, portMAX_DELAY); strlcpy(u, want[k], sizeof u); xSemaphoreGive(cover_lock);
            if (!*u || cached(u)) continue;
            STEP("fetching"); bool ok = cover_fetch(&cn, &img, u); STEP("fetched");
            xSemaphoreTake(cover_lock, portMAX_DELAY); cover_t *c = ok ? cached(want[0]) : NULL; if (c) show_cover(c); xSemaphoreGive(cover_lock);
            k = -1;   // the wish list may have changed meanwhile: start over with the current song
            if (!ok) break;
        }
    }
}
static void wish(int k, const char *url) {
    xSemaphoreTake(cover_lock, portMAX_DELAY);
    bool changed = strcmp(want[k], url); if (changed) strlcpy(want[k], url, sizeof want[k]);
    if (k == 0) { cover_t *c = cached(url); if (c) show_cover(c); else if (!*url && spotify.cover_ok) { spotify.cover_ok = false; spotify.cover_seq++; } }
    xSemaphoreGive(cover_lock);
    if (changed && cover_task_h) xTaskNotifyGive(cover_task_h);
}
bool spotify_neighbour(int dir, char *title, char *artist, size_t n) {   // UI: show the next or previous song at once, if its cover is ready
    track_t *t = &nb[dir > 0 ? 0 : 1]; bool ok = false;
    xSemaphoreTake(cover_lock, portMAX_DELAY);
    cover_t *c = *t->url ? cached(t->url) : NULL;
    if (c) { strlcpy(title, t->title, n); strlcpy(artist, t->artist, n); strlcpy(want[0], t->url, sizeof want[0]); show_cover(c); ok = true; }
    xSemaphoreGive(cover_lock);
    return ok;
}

// ---- playback state and commands
static int64_t next_poll, hold_until, next_devices, next_queue; static char track_id[64], resume_id[72];
static void track_of(cJSON *it, track_t *t) {
    snprintf(t->title, sizeof t->title, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(it, "name")) ?: "");
    cJSON *ar = cJSON_GetObjectItem(it, "artists"), *show = cJSON_GetObjectItem(it, "show"); char a[96] = "";
    for (int i = 0; i < cJSON_GetArraySize(ar) && strlen(a) < 60; i++) { if (i) strlcat(a, ", ", sizeof a); strlcat(a, cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ar, i), "name")) ?: "", sizeof a); }
    if (!a[0] && show) snprintf(a, sizeof a, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(show, "name")) ?: "");
    snprintf(t->artist, sizeof t->artist, "%s", a);
    cJSON *imgs = cJSON_GetObjectItem(cJSON_GetObjectItem(it, "album"), "images"); if (!imgs) imgs = cJSON_GetObjectItem(it, "images");
    const char *best = NULL; int bw = 0; for (int i = 0; i < cJSON_GetArraySize(imgs); i++) { cJSON *m = cJSON_GetArrayItem(imgs, i); cJSON *wv = cJSON_GetObjectItem(m, "width"); int ww = cJSON_IsNumber(wv) ? wv->valueint : 0; if (ww > bw && ww <= 640) { bw = ww; best = cJSON_GetStringValue(cJSON_GetObjectItem(m, "url")); } }
    snprintf(t->url, sizeof t->url, "%s", best ?: "");
}
static void sp_poll(resp_t *r) {
    if (!token(r)) return;
    if (!request(&api, "GET", "https://api.spotify.com/v1/me/player?market=from_token&additional_types=episode", sp_access, NULL, NULL, r)) return;
    if (r->status == 429) { next_poll = NOW() + LV_MAX(r->retry_after, 5) * 1000000LL; LOG("spotify asks to wait %d s", r->retry_after); return; }
    if (r->status == 401) { access_until = 0; return; }
    if (r->status == 204 || r->len < 2) { spotify.active = false; spotify.playing = false; return; }
    if (r->status != 200) return;
    cJSON *j = cJSON_Parse(r->buf); if (!j) { LOG("spotify reply too large or broken"); return; }
    cJSON *it = cJSON_GetObjectItem(j, "item"), *dev = cJSON_GetObjectItem(j, "device"), *v;
    spotify.active = true; spotify.starting = 0;
    if (NOW() > hold_until) { spotify.playing = cJSON_IsTrue(cJSON_GetObjectItem(j, "is_playing")); if (cJSON_IsNumber(v = cJSON_GetObjectItem(dev, "volume_percent"))) spotify.volume = v->valueint; }
    spotify.has_volume = cJSON_IsNumber(cJSON_GetObjectItem(dev, "volume_percent"));
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(j, "progress_ms"))) spotify.progress_ms = v->valueint;
    spotify.at = NOW(); snprintf(spotify.device, sizeof spotify.device, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(dev, "name")) ?: "");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(dev, "id")); if (id) strlcpy(resume_id, id, sizeof resume_id), strlcpy(spotify.resume, spotify.device, sizeof spotify.resume);
    if (it) {
        if (cJSON_IsNumber(v = cJSON_GetObjectItem(it, "duration_ms"))) spotify.duration_ms = v->valueint;
        track_t t; track_of(it, &t); const char *tid = cJSON_GetStringValue(cJSON_GetObjectItem(it, "id")) ?: t.title;
        if (strcmp(tid, track_id)) {   // a new song: the one before becomes "previous", and look up what comes next
            if (*track_id) { nb[1] = cur; wish(2, nb[1].url); }
            strlcpy(track_id, tid, sizeof track_id); cur = t; nb[0].url[0] = 0; next_queue = NOW() + 1500000;
        }
        strlcpy(spotify.title, t.title, sizeof spotify.title); strlcpy(spotify.artist, t.artist, sizeof spotify.artist);
        wish(0, t.url);
    }
    cJSON_Delete(j);
}
static void sp_queue(resp_t *r) {   // what plays next, so its cover can be fetched before you skip
    if (!token(r) || !request(&api, "GET", "https://api.spotify.com/v1/me/player/queue", sp_access, NULL, NULL, r)) return;
    if (r->status != 200) { LOG("spotify queue answered %d", r->status); next_queue = NOW() + 600 * 1000000LL; return; }
    cJSON *j = cJSON_Parse(r->buf); cJSON *n = cJSON_GetArrayItem(cJSON_GetObjectItem(j, "queue"), 0);
    if (n) { track_t t; track_of(n, &t); nb[0] = t; wish(1, t.url); } else if (!j) LOG("spotify queue reply too large (%d bytes)", r->len);
    cJSON_Delete(j);
}
static void sp_devices(resp_t *r) {   // nothing playing: which device could resume
    if (!token(r) || !request(&api, "GET", "https://api.spotify.com/v1/me/player/devices", sp_access, NULL, NULL, r)) return;
    if (r->status != 200) { LOG("spotify devices answered %d", r->status); spotify.resume[0] = 0; return; }
    cJSON *j = cJSON_Parse(r->buf), *l = cJSON_GetObjectItem(j, "devices"), *best = NULL; int score = -1;
    for (int i = 0; i < cJSON_GetArraySize(l); i++) {
        cJSON *d = cJSON_GetArrayItem(l, i); const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(d, "type")) ?: "";
        if (cJSON_IsTrue(cJSON_GetObjectItem(d, "is_restricted"))) continue;
        int s = cJSON_IsTrue(cJSON_GetObjectItem(d, "is_active")) ? 4 : !strcasecmp(type, "Computer") ? 3 : !strcasecmp(type, "Smartphone") ? 2 : 1;
        if (s > score) { score = s; best = d; }
    }
    if (best) { strlcpy(resume_id, cJSON_GetStringValue(cJSON_GetObjectItem(best, "id")) ?: "", sizeof resume_id); strlcpy(spotify.resume, cJSON_GetStringValue(cJSON_GetObjectItem(best, "name")) ?: "", sizeof spotify.resume); }
    else spotify.resume[0] = 0;
    cJSON_Delete(j);
}
void spotify_cmd(sp_cmd_t c, int v) { if (cmds) { cmd_t x = {c, v}; xQueueSend(cmds, &x, 0); } }
static void send_cmd(cmd_t x, resp_t *r) {
    if (!token(r)) return;
    char url[120], body[120]; const char *m = "PUT", *b = "", *ct = NULL; int64_t t0 = NOW();
    switch (x.c) {
    case SP_PLAY: strcpy(url, "https://api.spotify.com/v1/me/player/play"); break;
    case SP_PAUSE: strcpy(url, "https://api.spotify.com/v1/me/player/pause"); break;
    case SP_NEXT: strcpy(url, "https://api.spotify.com/v1/me/player/next"); m = "POST"; break;
    case SP_PREV: strcpy(url, "https://api.spotify.com/v1/me/player/previous"); m = "POST"; break;
    case SP_RESTART: strcpy(url, "https://api.spotify.com/v1/me/player/seek?position_ms=0"); break;
    case SP_VOLUME: snprintf(url, sizeof url, "https://api.spotify.com/v1/me/player/volume?volume_percent=%d", x.v); break;
    case SP_RESUME: if (!*resume_id) return; strcpy(url, "https://api.spotify.com/v1/me/player"); snprintf(body, sizeof body, "{\"device_ids\":[\"%s\"],\"play\":true}", resume_id); b = body; ct = "application/json"; break;
    }
    bool ok = request(&api, m, url, sp_access, b, ct, r);
    LOG("spotify command %d answered %d in %lld ms", x.c, r->status, (NOW() - t0) / 1000);
    if (ok && r->status == 404) { snprintf(spotify.problem, sizeof spotify.problem, "Start Spotify on a device first"); spotify.starting = 0; } else spotify.problem[0] = 0;
    if (x.c == SP_NEXT || x.c == SP_PREV || x.c == SP_RESUME || x.c == SP_RESTART) next_poll = NOW() + 350000; else hold_until = NOW() + 2500000;   // let Spotify catch up before believing it again
}
static void task(void *arg) {
    big.cap = 160 * 1024; big.buf = heap_caps_malloc(big.cap, MALLOC_CAP_SPIRAM); int64_t next_weather = 0, vol_sent = 0; int vol = -1;
    for (;;) {
        cmd_t x; int64_t t = NOW();
        while (xQueueReceive(cmds, &x, pdMS_TO_TICKS(vol >= 0 ? 10 : 40))) {
            if (x.c == SP_VOLUME) vol = x.v;   // only the latest value counts, sent at most every 150 ms
            else if (net.state == NET_ONLINE) send_cmd(x, &big);
            if (vol >= 0 && NOW() - vol_sent > 150000) break;
        }
        if (vol >= 0 && NOW() - vol_sent > 150000 && net.state == NET_ONLINE) { cmd_t v = {SP_VOLUME, vol}; vol = -1; vol_sent = NOW(); send_cmd(v, &big); continue; }
        if (vol >= 0 || net.state != NET_ONLINE || uxQueueMessagesWaiting(cmds)) continue;
        t = NOW();
        if ((cfg.lat || cfg.lon) && (weather_now || t > next_weather)) { weather_now = false; weather_get(&big); http_close(&meteo); next_weather = t + 15 * 60 * 1000000LL; continue; }
        if (!spotify.linked) continue;
        if (t > next_poll) { next_poll = t + (screen_off ? 60000000 : music_visible ? (spotify.starting ? 800000 : 2500000) : 15000000); sp_poll(&big); continue; }
        if (spotify.active && next_queue && t > next_queue && !screen_off) { next_queue = 0; sp_queue(&big); continue; }
        if (!spotify.active && music_visible && t > next_devices) { next_devices = t + 15000000; sp_devices(&big); }
    }
}
void cloud_start(void) {
    sp_load(); cmds = xQueueCreate(16, sizeof(cmd_t)); cover_lock = xSemaphoreCreateMutex();
    // Both stacks in PSRAM: internal RAM is scarce, and neither task writes flash itself.
    if (xTaskCreatePinnedToCoreWithCaps(task, "cloud", 12288, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) LOG("boot: could not start the cloud task");
    if (xTaskCreatePinnedToCoreWithCaps(cover_task, "cover", 12288, NULL, 2, &cover_task_h, 0, MALLOC_CAP_SPIRAM) != pdPASS) LOG("boot: could not start the cover task");
}

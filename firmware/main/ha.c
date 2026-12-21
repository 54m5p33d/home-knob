// Home Assistant: live state over its websocket API (so a doorbell press arrives at once), commands,
// the device list for the settings page, and doorbell camera pictures. The token is kept on the knob only.
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_websocket_client.h"
#include "esp_http_client.h"
#include "nvs.h"
#include "cJSON.h"
#include "esp_jpeg_dec.h"
#include "knob.h"

#define NOW() esp_timer_get_time()
ha_t ha; volatile bool bell_visible;
static char url[96], tok[400], bell_id[64], cam_id[64];
static esp_websocket_client_handle_t ws;
static volatile bool restart, want_states, want_photo, bad_token; static int64_t photo_until;
static int next_id = 10, sub_id;
typedef struct { int i, pct; bool dim; } ha_cmd_t;
static QueueHandle_t q;
static char *rx; static int rx_len;
#define RX_CAP (48 * 1024)

// ---- settings, in their own storage area
static void load(void) {
    nvs_handle_t h; if (nvs_open("ha", NVS_READONLY, &h)) return;
    size_t n = sizeof url; nvs_get_str(h, "url", url, &n); n = sizeof tok; nvs_get_str(h, "token", tok, &n);
    n = sizeof bell_id; nvs_get_str(h, "bell", bell_id, &n); n = sizeof cam_id; nvs_get_str(h, "cam", cam_id, &n);
    char ids[HA_MAX][64]; n = sizeof ids; if (!nvs_get_blob(h, "ents", ids, &n)) for (int i = 0; i < (int)(n / 64) && i < HA_MAX; i++) if (ids[i][0]) { strlcpy(ha.it[ha.n].id, ids[i], 64); strlcpy(ha.it[ha.n].name, strchr(ids[i], '.') ? strchr(ids[i], '.') + 1 : ids[i], 40); ha.n++; }
    nvs_close(h);
}
static void save(void) {
    nvs_handle_t h; if (nvs_open("ha", NVS_READWRITE, &h)) return;
    char ids[HA_MAX][64] = {{0}}; for (int i = 0; i < ha.n; i++) strlcpy(ids[i], ha.it[i].id, 64);
    nvs_set_str(h, "url", url); nvs_set_str(h, "token", tok); nvs_set_str(h, "bell", bell_id); nvs_set_str(h, "cam", cam_id); nvs_set_blob(h, "ents", ids, sizeof ids);
    nvs_commit(h); nvs_close(h);
}
static void kinds(void) {
    for (int i = 0; i < ha.n; i++) { const char *d = ha.it[i].id;
        ha.it[i].kind = !strncmp(d, "light.", 6) ? HA_LIGHT : !strncmp(d, "scene.", 6) ? HA_SCENE : !strncmp(d, "script.", 7) ? HA_SCRIPT : HA_SWITCH; }
    ha.configured = url[0] && tok[0]; ha.bell_set = bell_id[0]; ha.cam_set = cam_id[0];
}

// ---- state from Home Assistant
__attribute__((unused)) static void apply(cJSON *s, cJSON *from) {
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(s, "entity_id")), *st = cJSON_GetStringValue(cJSON_GetObjectItem(s, "state"));
    if (!id || !st) return; cJSON *at = cJSON_GetObjectItem(s, "attributes"); const char *fn = cJSON_GetStringValue(cJSON_GetObjectItem(at, "friendly_name"));
    if (!strcmp(id, bell_id)) {
        if (fn) strlcpy(ha.bell_name, fn, sizeof ha.bell_name);
        const char *was = from ? cJSON_GetStringValue(cJSON_GetObjectItem(from, "state")) : NULL; if (!from) return;   // only changes ring
        bool ring = !strncmp(id, "binary_sensor.", 14) ? !strcmp(st, "on") && (!was || strcmp(was, "on")) : strcmp(st, "unavailable") && strcmp(st, "unknown") && (!was || strcmp(was, st));
        if (ring) { ha.ring_seq++; want_photo = true; photo_until = NOW() + 40000000; LOG("doorbell"); }
        return;
    }
    for (int i = 0; i < ha.n; i++) if (!strcmp(ha.it[i].id, id)) {
        ha_item_t *it = &ha.it[i]; it->avail = strcmp(st, "unavailable") != 0; it->on = !strcmp(st, "on"); it->known = true; if (fn) strlcpy(it->name, fn, sizeof it->name);
        cJSON *b = cJSON_GetObjectItem(at, "brightness"), *modes = cJSON_GetObjectItem(at, "supported_color_modes");
        if (it->kind == HA_LIGHT) {
            bool dim = cJSON_IsNumber(b); for (int k = 0; k < cJSON_GetArraySize(modes); k++) if (strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(modes, k)) ?: "onoff", "onoff")) dim = true;
            it->dimmable = dim; if (cJSON_IsNumber(b)) it->bright = (b->valueint * 100 + 127) / 255; else if (!it->on) it->bright = 0;
        }
    }
}
// subscribe_entities sends short keys: "s" state, "a" attributes; changes come as "+" (new values) and "-" (removed attributes)
static char bell_state[40];
static void compact(const char *id, cJSON *s, cJSON *a, cJSON *removed, bool initial) {
    if (!id) return; const char *st = cJSON_GetStringValue(s), *fn = cJSON_GetStringValue(cJSON_GetObjectItem(a, "friendly_name"));
    if (!strcmp(id, bell_id)) {
        if (fn) strlcpy(ha.bell_name, fn, sizeof ha.bell_name);
        if (!st) return;
        bool ring = !initial && (!strncmp(id, "binary_sensor.", 14) ? !strcmp(st, "on") && strcmp(bell_state, "on") : strcmp(st, "unavailable") && strcmp(st, "unknown") && strcmp(bell_state, st));
        strlcpy(bell_state, st, sizeof bell_state);
        if (ring) { ha.ring_seq++; want_photo = true; photo_until = NOW() + 40000000; LOG("doorbell"); }
        return;
    }
    for (int i = 0; i < ha.n; i++) if (!strcmp(ha.it[i].id, id)) {
        ha_item_t *it = &ha.it[i]; it->known = true; if (fn) strlcpy(it->name, fn, sizeof it->name);
        if (st) { it->avail = strcmp(st, "unavailable") != 0; it->on = !strcmp(st, "on"); }
        if (it->kind == HA_LIGHT) {
            cJSON *b = cJSON_GetObjectItem(a, "brightness"), *modes = cJSON_GetObjectItem(a, "supported_color_modes"), *r;
            if (cJSON_IsNumber(b)) { it->bright = (b->valueint * 100 + 127) / 255; it->dimmable = true; }
            for (int k = 0; k < cJSON_GetArraySize(modes); k++) if (strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(modes, k)) ?: "onoff", "onoff")) it->dimmable = true;
            cJSON_ArrayForEach(r, removed) if (!strcmp(cJSON_GetStringValue(r) ?: "", "brightness")) it->bright = 0;
            if (!it->on) it->bright = 0;
        }
    }
}
static void ws_send(const char *s) { if (ws && esp_websocket_client_is_connected(ws)) esp_websocket_client_send_text(ws, s, strlen(s), pdMS_TO_TICKS(1000)); }
static void subscribe(void) {   // subscribe_entities works for non-admin users (subscribe_trigger does not) and starts with the current states
    cJSON *j = cJSON_CreateObject(); sub_id = next_id++; cJSON_AddNumberToObject(j, "id", sub_id); cJSON_AddStringToObject(j, "type", "subscribe_entities");
    cJSON *l = cJSON_AddArrayToObject(j, "entity_ids");
    for (int i = 0; i < ha.n; i++) cJSON_AddItemToArray(l, cJSON_CreateString(ha.it[i].id));
    if (bell_id[0]) cJSON_AddItemToArray(l, cJSON_CreateString(bell_id));
    if (cJSON_GetArraySize(l)) { char *s = cJSON_PrintUnformatted(j); ws_send(s); free(s); }
    cJSON_Delete(j);
}
static void handle(const char *m) {
    cJSON *j = cJSON_Parse(m); if (!j) { LOG("home assistant: message too large (%d bytes)", rx_len); return; }
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(j, "type")) ?: "";
    if (!strcmp(type, "auth_required")) { char *a = malloc(strlen(tok) + 48); if (a) { sprintf(a, "{\"type\":\"auth\",\"access_token\":\"%s\"}", tok); ws_send(a); free(a); } }
    else if (!strcmp(type, "auth_ok")) { ha.connected = true; bad_token = false; snprintf(ha.status, sizeof ha.status, "Connected"); subscribe(); want_states = true; LOG("home assistant connected"); }
    else if (!strcmp(type, "auth_invalid")) { ha.connected = false; bad_token = true; snprintf(ha.status, sizeof ha.status, "The token was not accepted"); LOG("home assistant: token not accepted"); }
    else if (!strcmp(type, "event") && cJSON_GetObjectItem(j, "id") && cJSON_GetObjectItem(j, "id")->valueint == sub_id) {
        cJSON *ev = cJSON_GetObjectItem(j, "event"), *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(ev, "a")) compact(e->string, cJSON_GetObjectItem(e, "s"), cJSON_GetObjectItem(e, "a"), NULL, true);   // current states
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(ev, "c")) { cJSON *plus = cJSON_GetObjectItem(e, "+");                                          // changes
            compact(e->string, cJSON_GetObjectItem(plus, "s"), cJSON_GetObjectItem(plus, "a"), cJSON_GetObjectItem(cJSON_GetObjectItem(e, "-"), "a"), false); }
    } else if (!strcmp(type, "result") && !cJSON_IsTrue(cJSON_GetObjectItem(j, "success"))) {
        cJSON *e = cJSON_GetObjectItem(j, "error"); LOG("home assistant refused: %s", cJSON_GetStringValue(cJSON_GetObjectItem(e, "message")) ?: "?");
    }
    cJSON_Delete(j);
}
static void on_ws(void *arg, esp_event_base_t base, int32_t id, void *data) {
    esp_websocket_event_data_t *d = data;
    if (id == WEBSOCKET_EVENT_CONNECTED) snprintf(ha.status, sizeof ha.status, "Signing in");
    else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_ERROR) {
        static int64_t logged; if (ha.connected || esp_timer_get_time() - logged > 60000000) { logged = esp_timer_get_time();
            LOG("home assistant %s (socket errno %d, internal free %u)", id == WEBSOCKET_EVENT_ERROR ? "error" : "disconnected", d ? d->error_handle.esp_transport_sock_errno : 0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)); } ha.connected = false; if (!bad_token) snprintf(ha.status, sizeof ha.status, "Cannot reach Home Assistant"); }
    else if (id == WEBSOCKET_EVENT_DATA && (d->op_code == 1 || d->op_code == 0) && d->data_len > 0) {   // a message may arrive in pieces
        if (d->payload_offset == 0) rx_len = 0;
        int k = LV_MIN(d->data_len, RX_CAP - 1 - rx_len); if (k > 0) { memcpy(rx + rx_len, d->data_ptr, k); rx_len += k; }
        if (d->payload_offset + d->data_len < d->payload_len) return;
        rx[rx_len] = 0; handle(rx); rx_len = 0;
    }
}
static void ws_open(void) {
    if (ws) { esp_websocket_client_stop(ws); esp_websocket_client_destroy(ws); ws = NULL; }
    ha.connected = false; if (!ha.configured || net.state != NET_ONLINE) return;
    char u[128]; bool tls = !strncmp(url, "https://", 8); snprintf(u, sizeof u, "%s%s/api/websocket", tls ? "wss://" : "ws://", url + (tls ? 8 : 7));
    esp_websocket_client_config_t c = {.uri = u, .buffer_size = 4096, .task_stack = 6144, .task_prio = 3, .reconnect_timeout_ms = 5000, .network_timeout_ms = 10000, .ping_interval_sec = 20};
    if (tls) c.crt_bundle_attach = esp_crt_bundle_attach;
    ws = esp_websocket_client_init(&c); if (!ws) { LOG("home assistant: no memory for the connection"); return; }
    esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, on_ws, NULL); esp_websocket_client_start(ws); snprintf(ha.status, sizeof ha.status, "Connecting");
}

// ---- commands from the knob
void ha_toggle(int i) { if (q && i >= 0 && i < ha.n) { ha_cmd_t c = {i, 0, false}; xQueueSend(q, &c, 0); } }
void ha_dim(int i, int pct) { if (q && i >= 0 && i < ha.n) { ha_cmd_t c = {i, pct, true}; xQueueSend(q, &c, 0); } }
void ha_debug(void) {   // tests: what the link is doing (never prints the token)
    const char *h = strstr(url, "://"); LOG("ha: configured=%d connected=%d ws=%s status='%s' scheme=%.5s host_len=%d controls=%d bell=%d cam=%d online=%d first_known=%d first_on=%d bell_state=%s",
        ha.configured, ha.connected, ws ? (esp_websocket_client_is_connected(ws) ? "open" : "closed") : "none", ha.status, url, h ? (int)strlen(h + 3) : 0, ha.n, ha.bell_set, ha.cam_set, net.state == NET_ONLINE, ha.n ? ha.it[0].known : -1, ha.n ? ha.it[0].on : -1, bell_state[0] ? "set" : "none");
}
void ha_ring_test(void) { ha.ring_seq++; want_photo = true; photo_until = NOW() + 40000000; }
static void call(int i, const char *service, int pct) {
    ha_item_t *it = &ha.it[i]; char dom[24]; strlcpy(dom, it->id, sizeof dom); char *p = strchr(dom, '.'); if (p) *p = 0;
    char m[320]; int id = next_id++;
    if (pct >= 0) snprintf(m, sizeof m, "{\"id\":%d,\"type\":\"call_service\",\"domain\":\"%s\",\"service\":\"%s\",\"service_data\":{\"brightness_pct\":%d},\"target\":{\"entity_id\":\"%s\"}}", id, dom, service, pct, it->id);
    else snprintf(m, sizeof m, "{\"id\":%d,\"type\":\"call_service\",\"domain\":\"%s\",\"service\":\"%s\",\"target\":{\"entity_id\":\"%s\"}}", id, dom, service, it->id);
    ws_send(m);
}

// ---- doorbell picture: asked from Home Assistant at screen size, cropped to the circle's square
static uint16_t *pic[2]; static lv_image_dsc_t pdsc[2]; static int pk;
static void photo(http_conn_t *cn, http_resp_t *r) {
    char u[200]; snprintf(u, sizeof u, "%s/api/camera_proxy/%s?width=480", url, cam_id); int64_t t0 = NOW();
    if (!http_request(cn, "GET", u, tok, NULL, NULL, r) || r->status != 200 || r->len < 200) { LOG("doorbell picture failed (%d)", r->status); return; }
    jpeg_dec_config_t c = DEFAULT_JPEG_DEC_CONFIG(); c.output_type = JPEG_PIXEL_FORMAT_RGB565_LE; jpeg_dec_handle_t d; jpeg_dec_header_info_t info;
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)r->buf, .inbuf_len = r->len};
    if (jpeg_dec_open(&c, &d) != JPEG_ERR_OK) return;
    if (jpeg_dec_parse_header(d, &io, &info) != JPEG_ERR_OK) { jpeg_dec_close(d); return; }
    int w = info.width, h = info.height, mn = LV_MIN(w, h); jpeg_dec_close(d);
    if (mn >= 480) {   // shrink so the short side is 480, then keep the top 480 x 480 (faces are in the upper part of a doorbell view)
        int sw = (w * 480 / mn + 7) & ~7, sh = (h * 480 / mn + 7) & ~7; if (sw * 8 < w || sh * 8 < h) { LOG("doorbell picture too large %dx%d", w, h); return; }
        if (sw != w || sh != h) { c.scale.width = sw; c.scale.height = sh; }
        if (sw > 480 || sh > 480) { c.clipper.width = 480; c.clipper.height = 480; } w = h = 480;
    } else if (w > 480 || h > 480) return;
    io = (jpeg_dec_io_t){.inbuf = (uint8_t *)r->buf, .inbuf_len = r->len};
    if (jpeg_dec_open(&c, &d) != JPEG_ERR_OK || jpeg_dec_parse_header(d, &io, &info) != JPEG_ERR_OK) return;
    int k = pk ^ 1; if (!pic[k]) pic[k] = heap_caps_aligned_calloc(16, 1, 480 * 480 * 2, MALLOC_CAP_SPIRAM);
    io.outbuf = (uint8_t *)pic[k]; jpeg_error_t e = jpeg_dec_process(d, &io); jpeg_dec_close(d);
    if (e != JPEG_ERR_OK) { LOG("doorbell picture decode failed %d", e); return; }
    pdsc[k] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = w, .h = h, .stride = w * 2}, .data_size = w * h * 2, .data = (uint8_t *)pic[k]};
    pk = k; ha.photo = &pdsc[k]; ha.photo_seq++; LOG("doorbell picture %dx%d in %lld ms", w, h, (NOW() - t0) / 1000);
}

__attribute__((unused)) static void states(http_conn_t *cn, http_resp_t *r) {   // starting values, by plain HTTP
    for (int i = 0; i < ha.n; i++) {
        char u[200]; snprintf(u, sizeof u, "%s/api/states/%s", url, ha.it[i].id);
        if (http_request(cn, "GET", u, tok, NULL, NULL, r) && r->status == 200) { cJSON *j = cJSON_Parse(r->buf); if (j) apply(j, NULL); cJSON_Delete(j); }
        else if (r->status == 404) { snprintf(ha.it[i].name, sizeof ha.it[i].name, "Not found"); ha.it[i].avail = false; ha.it[i].known = true; }
    }
    if (bell_id[0]) { char u[200]; snprintf(u, sizeof u, "%s/api/states/%s", url, bell_id); if (http_request(cn, "GET", u, tok, NULL, NULL, r) && r->status == 200) { cJSON *j = cJSON_Parse(r->buf); if (j) apply(j, NULL); cJSON_Delete(j); } }
}

static void task(void *arg) {
    static http_resp_t r; r.cap = 600 * 1024; r.buf = heap_caps_malloc(r.cap, MALLOC_CAP_SPIRAM); http_conn_t cn = {0};
    int pend[HA_MAX]; for (int i = 0; i < HA_MAX; i++) pend[i] = -1; int64_t dim_sent = 0, next_photo = 0; bool was_online = false;
    for (;;) {
        ha_cmd_t c; bool dims = false; for (int i = 0; i < ha.n; i++) if (pend[i] >= 0) dims = true;
        while (xQueueReceive(q, &c, pdMS_TO_TICKS(dims ? 20 : 60))) {
            if (c.dim) pend[c.i] = c.pct;   // only the latest brightness counts, sent at most every 150 ms
            else { ha_item_t *it = &ha.it[c.i]; call(c.i, it->kind == HA_SCENE || it->kind == HA_SCRIPT ? "turn_on" : "toggle", -1); }
        }
        if (NOW() - dim_sent > 150000) for (int i = 0; i < ha.n; i++) if (pend[i] >= 0) { call(i, pend[i] ? "turn_on" : "turn_off", pend[i] ? pend[i] : -1); pend[i] = -1; dim_sent = NOW(); }
        bool online = net.state == NET_ONLINE;
        if (restart || online != was_online) { restart = false; was_online = online; bad_token = false; if (cn.h) { esp_http_client_cleanup(cn.h); cn.h = NULL; } ws_open(); continue; }
        if (!ha.configured || !online) continue;
        if (want_states && ha.connected) { want_states = false; }   // subscribe_entities sends the starting states itself
        if (cam_id[0] && (want_photo || (bell_visible && NOW() < photo_until && NOW() > next_photo))) { want_photo = false; next_photo = NOW() + 2000000; photo(&cn, &r); }
        if (cn.h && !bell_visible && !want_photo) http_close(&cn);   // keep the camera connection only while the doorbell screen is up
    }
}
void ha_start(void) {
    load(); kinds(); rx = heap_caps_malloc(RX_CAP, MALLOC_CAP_SPIRAM); q = xQueueCreate(16, sizeof(ha_cmd_t));
    snprintf(ha.status, sizeof ha.status, ha.configured ? "Connecting" : "Not set up");
    if (xTaskCreatePinnedToCoreWithCaps(task, "ha", 8192, NULL, 2, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) LOG("boot: could not start the Home Assistant task");
}

// ---- settings page (runs in the web server's task)
void ha_describe(void *o) {
    cJSON *j = o; cJSON_AddStringToObject(j, "url", url); cJSON_AddBoolToObject(j, "token", tok[0] != 0); cJSON_AddBoolToObject(j, "connected", ha.connected); cJSON_AddStringToObject(j, "status", ha.status);
    cJSON *l = cJSON_AddArrayToObject(j, "controls"); for (int i = 0; i < ha.n; i++) cJSON_AddItemToArray(l, cJSON_CreateString(ha.it[i].id));
    cJSON_AddStringToObject(j, "bell", bell_id); cJSON_AddStringToObject(j, "cam", cam_id);
}
bool ha_setup(const char *u, const char *t, char *err, size_t n) {
    if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) { snprintf(err, n, "The address starts with http:// or https://"); return false; }
    if (strlen(u) >= sizeof url) { snprintf(err, n, "That address is too long"); return false; }
    char clean[96]; strlcpy(clean, u, sizeof clean); size_t k = strlen(clean); while (k && clean[k - 1] == '/') clean[--k] = 0;
    const char *use = t && *t ? t : tok; if (!*use) { snprintf(err, n, "Add an access token"); return false; }
    if (strlen(use) >= sizeof tok) { snprintf(err, n, "That token is too long"); return false; }
    static http_resp_t r; if (!r.buf) { r.cap = 4096; r.buf = heap_caps_malloc(r.cap, MALLOC_CAP_SPIRAM); }
    char test[128]; snprintf(test, sizeof test, "%s/api/", clean); http_conn_t once = {0};
    bool ok = http_request(&once, "GET", test, use, NULL, NULL, &r); if (once.h) esp_http_client_cleanup(once.h);
    if (!ok) { snprintf(err, n, "The knob cannot reach %s", clean); return false; }
    if (r.status == 401) { snprintf(err, n, "Home Assistant did not accept the token"); return false; }
    if (r.status != 200) { snprintf(err, n, "Home Assistant answered %d", r.status); return false; }
    strlcpy(url, clean, sizeof url); if (use != tok) strlcpy(tok, use, sizeof tok); save(); kinds(); restart = true; return true;
}
void ha_pick(const char *const *ids, int n, const char *bell, const char *cam) {
    ha.n = 0; for (int i = 0; i < n && ha.n < HA_MAX; i++) if (strchr(ids[i], '.') && strlen(ids[i]) < 64) { memset(&ha.it[ha.n], 0, sizeof ha.it[0]); strlcpy(ha.it[ha.n].id, ids[i], 64); strlcpy(ha.it[ha.n].name, strchr(ids[i], '.') + 1, 40); ha.n++; }
    strlcpy(bell_id, bell && strlen(bell) < 64 ? bell : "", sizeof bell_id); strlcpy(cam_id, cam && strlen(cam) < 64 ? cam : "", sizeof cam_id);
    save(); kinds(); restart = true;
}
int ha_entities(char *out, int cap, char *err, size_t n) {   // lines "entity_id|name" for the settings page; works for non-admin users
    if (!ha.configured) { snprintf(err, n, "Connect Home Assistant first"); return -1; }
    size_t big = LV_MIN(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) - 64 * 1024, 2 * 1024 * 1024);
    http_resp_t r = {.cap = (int)big, .buf = heap_caps_malloc(big, MALLOC_CAP_SPIRAM)}; if (!r.buf) { snprintf(err, n, "Not enough memory on the knob"); return -1; }
    char u[128]; snprintf(u, sizeof u, "%s/api/states", url); http_conn_t once = {0};
    bool ok = http_request(&once, "GET", u, tok, NULL, NULL, &r); if (once.h) esp_http_client_cleanup(once.h);
    LOG("home assistant device list: %d bytes, answer %d", r.len, r.status);
    if (!ok || r.status != 200) { free(r.buf); snprintf(err, n, !ok ? "Cannot reach Home Assistant" : r.status == 401 ? "Home Assistant did not accept the token" : "Home Assistant answered %d", r.status); return -1; }
    // A light scan instead of a full JSON parse: each state starts with "entity_id", and its name is the "friendly_name" before the next one.
    static const char *const doms[] = {"light.", "switch.", "scene.", "script.", "input_boolean.", "fan.", "camera.", "binary_sensor.", "event."};
    int len = 0; char *p = r.buf, *end = r.buf + r.len;
    while ((p = strstr(p, "\"entity_id\":\"")) && p < end) {
        p += 13; char *q = strchr(p, '"'); if (!q) break; char id[64]; int il = LV_MIN((int)(q - p), 63); memcpy(id, p, il); id[il] = 0;
        char *next = strstr(q, "\"entity_id\":\""); if (!next) next = end; char save = *next; *next = 0;
        bool want = false; for (int k = 0; k < 9; k++) if (!strncmp(id, doms[k], strlen(doms[k]))) want = true;
        if (want && (!strncmp(id, "binary_sensor.", 14) || !strncmp(id, "event.", 6)))
            want = strstr(id, "doorbell") || strstr(id, "ring") || strstr(q, "\"device_class\":\"doorbell\"");
        if (want) {
            char name[64] = ""; char *f = strstr(q, "\"friendly_name\":\"");
            if (f) { f += 17; int k = 0; while (*f && *f != '"' && k < 63) { if (*f == '\\' && f[1]) f++; name[k++] = *f++; } name[k] = 0; }
            int w = snprintf(out + len, cap - len, "%s|%s\n", id, name[0] ? name : id); if (w > 0 && len + w < cap) len += w;
        }
        *next = save; p = next;
    }
    free(r.buf); return len;
}

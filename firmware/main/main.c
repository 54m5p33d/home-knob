// Desk knob: Home, clocks, music keys, app dial, timer, call controls, settings.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_check.h"
#include "esp_ota_ops.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "knob.h"
#include "icons.h"

#define VERSION "1.0"
#ifndef FORCE_PROGRAMMING
#define FORCE_PROGRAMMING 0
#endif
#define C(x) lv_color_hex(x)
#define BG 0x000000
#define SURF 0x181818
#define RAISED 0x282828
#define HAIR 0x303030
#define TRACK 0x202020
#define TXT2 0xA0A0A0
#define TXT3 0x686868
#define EMBER 0xFF6838
#define PEACH 0xFFB098
#define BLUE 0x4898F8
#define GREEN 0x30D058
#define RED 0xFF4038
#define NOW() esp_timer_get_time()
#define SEC 1000000LL

enum { A_MUSIC, A_DIAL, A_TIMER, A_CALL, A_SET, A_WX, A_SMART, A_PC, APPS, A_HOME = APPS, A_ALERT, A_SETUP, A_BELL, SCREENS };
typedef struct {
    const char *name; const lv_image_dsc_t *icon;
    void (*build)(lv_obj_t *s); void (*refresh)(void);
    void (*turn)(int d); void (*press)(void);
    bool (*page)(int d);          // previous/next; false if there is none
    bool (*tap)(int x, int y);    // true if a drawn control was hit
} app_t;
static const app_t app[SCREENS];
static lv_obj_t *scr[SCREENS];
static int cur = A_HOME;

// Everything the screens show. Copied as a whole so an abandoned swipe can be undone.
static struct {
    bool idle; int sel;                                  // Home
    int left_ms, total_ms; bool run; int64_t end;        // Timer
    int set_page, tool, call_page, wx_page, sleep_edit, ha_page, pc_page, pc_stat; bool set_edit; int64_t note_until, leave_armed; char note[32];
} st = {.sel = A_TIMER, .left_ms = 25 * 60000, .total_ms = 25 * 60000};
static int64_t save_at;
cfg_t cfg = {.bright = 70, .screens = 31, .tz = "CET-1CEST,M3.5.0,M10.5.0/3"}, cfg_web; volatile bool cfg_web_pending;
const char *const app_names[] = {"Music", "App dial", "Timer", "Call", "Settings", "Weather", "Smart home", "Computer"};
const char *const knob_version = VERSION;
#define SKY 0x78C8F0
static void cfg_load(void) {
    nvs_handle_t h; if (nvs_open("knob", NVS_READONLY, &h)) return;
    size_t n = sizeof cfg; cfg_t c; if (!nvs_get_blob(h, "cfg", &c, &n) && n == sizeof cfg) cfg = c;
    else { static const char *k[] = {"bright", "face", "os", "profile"}; int32_t v; for (int i = 0; i < 4; i++) if (!nvs_get_i32(h, k[i], &v)) ((int *)&cfg)[i] = v; }   // settings from before 0.4
    nvs_close(h); cfg.screens |= 1 << A_SET;
}
static void cfg_migrate(void) {   // 0.5 adds Weather: show it once, then respect the choice
    nvs_handle_t h; if (nvs_open("knob", NVS_READWRITE, &h)) return; int32_t v; if (nvs_get_i32(h, "wx_added", &v)) { cfg.screens |= 1 << A_WX; nvs_set_i32(h, "wx_added", 1); nvs_set_blob(h, "cfg", &cfg, sizeof cfg); nvs_commit(h); }
    if (nvs_get_i32(h, "pc_added", &v)) { cfg.screens |= 1 << A_PC; nvs_set_i32(h, "pc_added", 1); nvs_set_blob(h, "cfg", &cfg, sizeof cfg); nvs_commit(h); }   // 0.8 adds Computer
    if (nvs_get_i32(h, "ha_added", &v)) { cfg.screens |= 1 << A_SMART; nvs_set_i32(h, "ha_added", 1); nvs_set_blob(h, "cfg", &cfg, sizeof cfg); nvs_commit(h); }   // 0.7 adds Smart home
    nvs_close(h);
}
sleep_cfg_t slp = {.dim = 2, .off = 10, .nstart = 23 * 60, .nend = 7 * 60}, slp_web;
static void slp_load(void) { nvs_handle_t h; if (nvs_open("knob", NVS_READONLY, &h)) return; sleep_cfg_t z; size_t n = sizeof z; if (!nvs_get_blob(h, "sleep", &z, &n) && n == sizeof z) slp = z; nvs_close(h); }
static void cfg_save(void) { nvs_handle_t h; if (nvs_open("knob", NVS_READWRITE, &h)) return; nvs_set_blob(h, "cfg", &cfg, sizeof cfg); nvs_set_blob(h, "sleep", &slp, sizeof slp); nvs_commit(h); nvs_close(h); }

// ---- backlight: eased between levels; awake, dimmed (idle clock) or off
enum { AWAKE, DIMMED, OFF };
static int pw = AWAKE; static float bl_now, bl_to, bl_rate;
static void backlight_to(float pct, int ms) { bl_to = pct; bl_rate = fabsf(pct - bl_now) / (ms > 0 ? ms : 1); if (ms <= 0) { bl_now = pct; display_backlight(pct); } }
static void backlight_step(void) {
    static int64_t last; int64_t t = esp_timer_get_time(); float dt = (t - last) / 1000.0f; last = t; if (bl_now == bl_to) return;
    float k = bl_rate * dt; if (fabsf(bl_to - bl_now) <= k) bl_now = bl_to; else bl_now += bl_to > bl_now ? k : -k;
    display_backlight(bl_now); if (pw == OFF && bl_now <= 0) display_pause(true);
}
static int clampi(int v, int a, int b) { return v < a ? a : v > b ? b : v; }

// ---- small drawing helpers
static lv_obj_t *text(lv_obj_t *p, const lv_font_t *f, uint32_t c, int y) {
    lv_obj_t *l = lv_label_create(p); lv_obj_set_style_text_font(l, f, 0); lv_obj_set_style_text_color(l, C(c), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0); lv_obj_align(l, LV_ALIGN_CENTER, 0, y); lv_label_set_text(l, ""); return l;
}
static void put(lv_obj_t *l, const char *t) { if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); }
static lv_obj_t *disc(lv_obj_t *p, int d, uint32_t c, int x, int y) {
    lv_obj_t *o = lv_obj_create(p); lv_obj_remove_style_all(o); lv_obj_set_size(o, d, d); lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, C(c), 0); lv_obj_set_style_bg_opa(o, 255, 0); lv_obj_align(o, LV_ALIGN_CENTER, x, y); return o;
}
static lv_obj_t *icon(lv_obj_t *p, const lv_image_dsc_t *i, uint32_t c) {
    lv_obj_t *o = lv_image_create(p); lv_image_set_src(o, i); lv_obj_set_style_image_recolor(o, C(c), 0); lv_obj_set_style_image_recolor_opa(o, 255, 0); lv_obj_center(o); return o;
}
static lv_obj_t *rim(lv_obj_t *p, uint32_t track, uint32_t c, int w, bool full) {
    lv_obj_t *a = lv_arc_create(p); lv_obj_set_size(a, 468, 468); lv_obj_center(a); lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_arc_set_rotation(a, full ? 270 : 135); lv_arc_set_bg_angles(a, 0, full ? 360 : 270); lv_arc_set_range(a, 0, 1000); lv_arc_set_value(a, 0);
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN); lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, C(track), LV_PART_MAIN); lv_obj_set_style_arc_color(a, C(c), LV_PART_INDICATOR); return a;
}
static void arc_exec(void *o, int32_t v) { lv_arc_set_value(o, v); }
static void arc_to(lv_obj_t *a, int v, bool ease) {
    int from = lv_arc_get_value(a); lv_anim_delete(a, arc_exec);
    if (!ease || from == v) { if (from != v) lv_arc_set_value(a, v); return; }
    lv_anim_t n; lv_anim_init(&n); lv_anim_set_var(&n, a); lv_anim_set_exec_cb(&n, arc_exec); lv_anim_set_values(&n, from, v);
    lv_anim_set_duration(&n, 110); lv_anim_set_path_cb(&n, lv_anim_path_ease_out); lv_anim_start(&n);
}
static lv_obj_t *pills(lv_obj_t *p, lv_obj_t **d, int n, int y) {   // page dots: the current one is a pill
    lv_obj_t *row = lv_obj_create(p); lv_obj_remove_style_all(row); lv_obj_set_size(row, 200, 10); lv_obj_align(row, LV_ALIGN_CENTER, 0, y);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW); lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER); lv_obj_set_style_pad_column(row, 8, 0);
    for (int i = 0; i < n; i++) { d[i] = lv_obj_create(row); lv_obj_remove_style_all(d[i]); lv_obj_set_size(d[i], 8, 8); lv_obj_set_style_radius(d[i], 4, 0); lv_obj_set_style_bg_opa(d[i], 255, 0); }
    return row;
}
static void dots(lv_obj_t **d, int n, int on) { for (int i = 0; i < n; i++) { lv_obj_set_width(d[i], i == on ? 22 : 8); lv_obj_set_style_bg_color(d[i], C(i == on ? 0xFFFFFF : 0x484848), 0); } }

// Numbers drawn in fixed-width cells, so 14:59 to 14:58 never shifts sideways.
typedef struct { const lv_font_t *f; uint32_t c; char s[24]; } tnum_t;
static void tnum_draw(lv_event_t *e) {   // digits and ':' get fixed cells; anything else (such as °) its own width
    lv_obj_t *o = lv_event_get_target(e); tnum_t *t = lv_obj_get_user_data(o); lv_layer_t *l = lv_event_get_layer(e); lv_area_t a; lv_obj_get_coords(o, &a);
    int cell = lv_font_get_glyph_width(t->f, '0', 0), w = 0; uint32_t cps[24]; int at[25], n = 0, i = 0;
    while (t->s[i] && n < 24) {   // decode UTF-8
        uint8_t c = t->s[i]; int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4; uint32_t u = len == 1 ? c : c & (0x3F >> (len - 1));
        for (int k = 1; k < len && t->s[i + k]; k++) u = u << 6 | (t->s[i + k] & 0x3F);
        at[n] = i; cps[n++] = u; i += len;
    }
    at[n] = i;
    int cw[24]; for (int k = 0; k < n; k++) { cw[k] = cps[k] >= '0' && cps[k] <= '9' ? cell : lv_font_get_glyph_width(t->f, cps[k], 0); w += cw[k]; }
    int x = (a.x1 + a.x2 + 1) / 2 - w / 2; lv_draw_label_dsc_t d; lv_draw_label_dsc_init(&d); d.font = t->f; d.color = C(t->c); d.align = LV_TEXT_ALIGN_CENTER;
    for (int k = 0; k < n; k++) { char g[5] = {0}; memcpy(g, t->s + at[k], LV_MIN(4, at[k + 1] - at[k])); d.text = g; d.text_local = 1; lv_area_t r = {x, a.y1, x + cw[k] - 1, a.y2}; lv_draw_label(l, &d, &r); x += cw[k]; }
}
static lv_obj_t *tnum(lv_obj_t *p, const lv_font_t *f, uint32_t c, int y) {
    lv_obj_t *o = lv_obj_create(p); lv_obj_remove_style_all(o); lv_obj_set_size(o, 460, lv_font_get_line_height(f)); lv_obj_align(o, LV_ALIGN_CENTER, 0, y);
    tnum_t *t = calloc(1, sizeof *t); t->f = f; t->c = c; lv_obj_set_user_data(o, t); lv_obj_add_event_cb(o, tnum_draw, LV_EVENT_DRAW_MAIN, NULL); return o;
}
static void tnum_set(lv_obj_t *o, const char *s) { tnum_t *t = lv_obj_get_user_data(o); if (strncmp(t->s, s, sizeof t->s - 1)) { strlcpy(t->s, s, sizeof t->s); lv_obj_invalidate(o); } }
static void tnum_color(lv_obj_t *o, uint32_t c) { tnum_t *t = lv_obj_get_user_data(o); if (t->c != c) { t->c = c; lv_obj_invalidate(o); } }
static bool in(int x, int y, int cx, int cy, int r) { x -= cx; y -= cy; return x * x + y * y <= r * r; }

typedef struct { int n, major, r0, r1, rm; uint32_t c, cm; int w, wm; } scale_t;
static void scale_draw(lv_event_t *e) {
    const scale_t *k = lv_event_get_user_data(e); lv_layer_t *l = lv_event_get_layer(e); lv_draw_line_dsc_t d; lv_draw_line_dsc_init(&d);
    const lv_area_t *clip = &l->_clip_area;
    for (int i = 0; i < k->n; i++) {
        bool m = i % k->major == 0; float a = i * 2 * M_PI / k->n, sn = sinf(a), cs = cosf(a); int r0 = m ? k->rm : k->r0;
        d.p1.x = lroundf(240 + r0 * sn); d.p1.y = lroundf(240 - r0 * cs); d.p2.x = lroundf(240 + k->r1 * sn); d.p2.y = lroundf(240 - k->r1 * cs);
        int x0 = LV_MIN(d.p1.x, d.p2.x) - 4, x1 = LV_MAX(d.p1.x, d.p2.x) + 4, y0 = LV_MIN(d.p1.y, d.p2.y) - 4, y1 = LV_MAX(d.p1.y, d.p2.y) + 4;
        if (x1 < clip->x1 || x0 > clip->x2 || y1 < clip->y1 || y0 > clip->y2) continue;
        d.color = C(m ? k->cm : k->c); d.width = m ? k->wm : k->w; d.round_start = d.round_end = 1; lv_draw_line(l, &d);
    }
}
static void scale(lv_obj_t *p, const scale_t *k) { lv_obj_t *o = lv_obj_create(p); lv_obj_remove_style_all(o); lv_obj_set_size(o, W, H); lv_obj_add_event_cb(o, scale_draw, LV_EVENT_DRAW_MAIN, (void *)k); }

// ---- transitions: LVGL draws the new screen once, the panel feeder animates it
static bool ease_in;
static void frame_anim(mix_t m, int from, int to, int cx, int cy, int dur) {
    int64_t t0 = NOW(); uint32_t f0 = dstat.frames; int n = 0;
    for (;;) {
        float t = (NOW() - t0) / (dur * 1000.0f); if (t > 1) t = 1;
        float e = ease_in ? t * t * t : 1 - (1 - t) * (1 - t) * (1 - t);
        display_mix(m, from + (int)((to - from) * e), cx, cy); n++; if (t >= 1) break;
    }
    LOG("transition drew %d of %lu frames in %lld ms", n, (unsigned long)(dstat.frames - f0), (NOW() - t0) / 1000);
}
static const int ring_order[APPS] = {A_MUSIC, A_WX, A_PC, A_SMART, A_DIAL, A_TIMER, A_CALL, A_SET};
static int shown_apps(int *l) { int n = 0; for (int k = 0; k < APPS; k++) { int i = ring_order[k]; if (cfg.screens >> i & 1) l[n++] = i; } return n; }
static int slot(int app, int *n) { int l[APPS]; *n = shown_apps(l); for (int i = 0; i < *n; i++) if (l[i] == app) return i; return -1; }
static void icon_pos(int app, int *x, int *y) {
    int n, i = slot(app, &n); if (i < 0) { *x = *y = 240; return; }
    float a = i * 2 * M_PI / n; *x = 240 + lroundf(182 * sinf(a)); *y = 240 - lroundf(182 * cosf(a));
}
static int far_radius(int x, int y) { return 242 + (int)sqrtf((x - 240) * (x - 240) + (y - 240) * (y - 240)); }
static void show(int to) {   // circular reveal from, or back into, the screen's Home icon
    int x = 240, y = 240, old = cur; bool closing = to == A_HOME && old != A_ALERT;
    if (old < APPS) icon_pos(old, &x, &y); else if (to < APPS && old == A_HOME) icon_pos(to, &x, &y);
    if (closing && old < APPS) st.sel = old;
    cur = to; app[to].refresh(); lv_screen_load(scr[to]); int64_t t = NOW();
    if (!display_prepare()) return;
    LOG("drew %s in %lld ms", app[to].name, (NOW() - t) / 1000);
    int r = far_radius(x, y);
    if (closing) { ease_in = true; frame_anim(MIX_IRIS_OUT, r, 0, x, y, 240); ease_in = false; } else frame_anim(MIX_IRIS_IN, 40, r, x, y, 280);
    display_commit();
}
static void page(int d);
static void home_mode(bool idle) {
    if (st.idle == idle) return;
    st.idle = idle; app[A_HOME].refresh(); if (!display_prepare()) return;
    if (idle) frame_anim(MIX_IRIS_IN, 0, 242, 240, 240, 320); else frame_anim(MIX_IRIS_OUT, 242, 0, 240, 240, 320);
    display_commit();
}
static void page(int d) {
    typeof(st) keep = st; typeof(cfg) kc = cfg;
    if (!app[cur].page || !app[cur].page(d)) { st = keep; cfg = kc; return; }
    app[cur].refresh(); if (!display_prepare()) return;
    frame_anim(MIX_SLIDE, 0, -d * W, 0, 0, 220); display_commit();
}
static void rubber(int x0, int lim, bool (*done)(int d)) {   // no page that way: the screen gives a little, then springs back
    int p = 0; while (finger.on) { int dx = finger.x - x0; float f = dx / (float)lim; p = (int)(lim * f / (1 + fabsf(f))); display_rubber(p); }   // resistance grows with distance
    int d = p < 0 ? 1 : -1; bool go = done && abs(p) > lim / 3 && done(d);
    for (int64_t t0 = NOW();;) { float t = (NOW() - t0) / 170000.0f; if (t > 1) t = 1; float e = 1 - (1 - t) * (1 - t) * (1 - t); display_rubber((int)(p * (1 - e))); if (t >= 1) break; }
    (void)go;
}
static bool music_swipe(int d);
static void drag(int x0, int dx) {   // the next page follows the finger, and keeps the finger's speed when let go
    int d = dx < 0 ? 1 : -1; typeof(st) keep = st; typeof(cfg) kc = cfg;
    if (cur == A_MUSIC && spotify.linked && net.state == NET_ONLINE) { rubber(x0, 140, music_swipe); input_flush(); return; }   // Spotify: swipe skips, the new cover slides in when ready
    if (!app[cur].page || !app[cur].page(d)) { st = keep; cfg = kc; rubber(x0, 90, NULL); input_flush(); LOG("swipe: no page"); return; }
    app[cur].refresh(); if (!display_prepare()) return;
    int p = 0, lastx = finger.x; float v = 0; int64_t lt = NOW();
    while (finger.on) {
        int x = finger.x; p = d > 0 ? clampi(x - x0, -W, 0) : clampi(x - x0, 0, W); display_mix(MIX_SLIDE, p, 0, 0);
        int64_t t = NOW(); if (t > lt) v = v * .5f + .5f * (x - lastx) * 1000.0f / (t - lt); lastx = x; lt = t;   // pixels per ms
    }
    bool go = abs(p) > W / 4 || (abs(p) > 24 && -d * v > .4f);
    int left = go ? W - abs(p) : abs(p); float sp = fabsf(v); int dur = sp > .2f ? (int)(3 * left / sp) : 220; dur = clampi(dur, 90, 260);   // ease-out that starts at the finger's speed
    if (go) { frame_anim(MIX_SLIDE, p, -d * W, 0, 0, dur); display_commit(); }
    else { frame_anim(MIX_SLIDE, p, 0, 0, 0, clampi(dur, 120, 200)); st = keep; cfg = kc; display_cancel(); app[cur].refresh(); }
    input_flush(); LOG("swipe %s in %d ms", go ? "done" : "cancelled", dur);
}

// ---- Home: ring of screens, or just the clock
#define LAMP 0xFFC870
#define IRIS 0xA8B0FF
static const uint32_t accent[APPS] = {PEACH, BLUE, EMBER, GREEN, 0xFFFFFF, SKY, LAMP, IRIS};
static lv_obj_t *h_ring, *h_dig, *h_ana, *h_glyph[APPS], *h_sel, *h_selg, *h_mark, *h_time, *h_name, *h_date, *h_info;
static lv_obj_t *a_wx, *a_wic, *a_wt, *a_whl, *a_wrain, *c_time, *c_date, *c_foot, *c_wic, *c_tick, *a_foot, *hand_h, *hand_m, *hand_s;
static lv_point_precise_t ph[2], pm[2], ps[2], pt[2];
static int timer_left(void);
static void mmss(char *b, size_t n, int ms) { int s = (ms + 999) / 1000; snprintf(b, n, "%d:%02d", s / 60, s % 60); }
static bool clock_set(void) { return time(NULL) > 1700000000; }
static void clock_text(char *t, size_t n, char *d, size_t m) {
    time_t now = time(NULL); struct tm l; localtime_r(&now, &l);
    if (clock_set()) { strftime(t, n, "%H:%M", &l); if (d) strftime(d, m, "%a %e %b", &l); } else { snprintf(t, n, "--:--"); if (d) snprintf(d, m, "Time not set"); }
}
static lv_obj_t *group(lv_obj_t *s) { lv_obj_t *g = lv_obj_create(s); lv_obj_remove_style_all(g); lv_obj_set_size(g, W, H); return g; }
static lv_obj_t *line(lv_obj_t *p, lv_point_precise_t *pts, int w, uint32_t c) { lv_obj_t *l = lv_line_create(p); lv_line_set_points(l, pts, 2); lv_obj_set_style_line_width(l, w, 0); lv_obj_set_style_line_color(l, C(c), 0); lv_obj_set_style_line_rounded(l, true, 0); return l; }
static void hand(lv_obj_t *l, lv_point_precise_t *p, float a, int len, int tail) { p[0] = (lv_point_precise_t){240 - tail * sinf(a), 240 + tail * cosf(a)}; p[1] = (lv_point_precise_t){240 + len * sinf(a), 240 - len * cosf(a)}; lv_line_set_points(l, p, 2); }
static const scale_t minutes = {60, 5, 210, 216, 206, HAIR, TXT3, 2, 3}, dial_marks = {60, 5, 210, 216, 200, HAIR, 0xC8C8C8, 2, 5};
static float sel_angle;
// ---- weather helpers shared by the clocks and the Weather screen
static int now_min(void) { time_t n = time(NULL); struct tm l; localtime_r(&n, &l); return l.tm_hour * 60 + l.tm_min; }
static bool wet_at(int ahead) {   // is rain expected this many minutes from now? 15-minute data first, then hourly chances
    int m = (now_min() + ahead) % 1440;
    for (int i = 0; i < weather.quarters; i++) { int d = (m - weather.q_min[i] + 1440) % 1440; if (d < 15) return weather.q_mm100[i] >= 10; }
    for (int i = 0; i < weather.hours; i++) if (weather.h_hour[i] == m / 60) return weather.h_rain[i] >= 40;
    return false;
}
static int rain_spans(int *s, int *e, int max) {   // rain in the next 11 hours, as minutes from now
    int n = 0; bool on = false;
    for (int k = 0; k <= 44 && n < max; k++) {
        bool w = k < 44 && wet_at(k * 15);
        if (w && !on) { s[n] = k * 15; on = true; } else if (!w && on) { e[n++] = k * 15; on = false; }
    }
    return n;
}
static void hhmm(char *b, size_t n, int m) { m = (m % 1440 + 1440) % 1440; snprintf(b, n, "%02d:%02d", m / 60, m % 60); }
static void rain_label(char *b, size_t n) {   // "Rain 14:00–17:00" for the round clock
    int s[6], e[6]; b[0] = 0; if (!weather.valid || !clock_set() || !rain_spans(s, e, 6)) return;
    int m = now_min(); char x[8], y[8]; hhmm(y, sizeof y, (m + e[0] + 7) / 15 * 15);
    if (s[0] == 0) snprintf(b, n, "Rain until %s", y); else { hhmm(x, sizeof x, (m + s[0] + 7) / 15 * 15); snprintf(b, n, "Rain %s–%s", x, y); }
}
static void wx_headline(char *b, size_t n) {   // the one fact worth reading first
    int m = now_min();
    if (weather.quarters && clock_set()) {
        bool w0 = weather.q_mm100[0] >= 10;
        for (int i = 1; i < weather.quarters; i++) if ((weather.q_mm100[i] >= 10) != w0) {
            int d = (weather.q_min[i] - m + 1440) % 1440; if (d > 0 && d <= 120) { if (d < 60) snprintf(b, n, w0 ? "Rain stops in %d min" : "Rain in %d min", d); else { char t[8]; hhmm(t, sizeof t, weather.q_min[i]); snprintf(b, n, w0 ? "Rain until %s" : "Rain from %s", t); } return; } break; }
        if (w0) { snprintf(b, n, "Raining now"); return; }
    }
    for (int i = 1; i < weather.hours; i++) if (weather.h_rain[i] >= 40) { snprintf(b, n, "Rain from %02d:00", weather.h_hour[i]); return; }
    if (!weather.days || !clock_set()) { b[0] = 0; return; }
    char t[8];
    if (m >= weather.d_rise[0] && m < weather.d_set[0]) { hhmm(t, sizeof t, weather.d_set[0]); snprintf(b, n, "Sunset %s", t); }
    else { hhmm(t, sizeof t, m < weather.d_rise[0] ? weather.d_rise[0] : weather.d_rise[1]); snprintf(b, n, "Sunrise %s", t); }
}
// Rain in the next hours, drawn on the round clock as arcs that start at the real time, with a drop where it begins.
static void rain_draw(lv_event_t *e) {
    if (!weather.valid || !clock_set()) return; lv_layer_t *l = lv_event_get_layer(e); lv_draw_arc_dsc_t d; lv_draw_arc_dsc_init(&d);
    d.center.x = 240; d.center.y = 240; d.radius = 194; d.width = 5; d.rounded = 1; d.color = C(0x58A8F8);
    int s[6], en[6], n = rain_spans(s, en, 6), m = now_min();
    for (int i = 0; i < n; i++) {
        int a0 = ((m + s[i]) % 720) / 2 - 90, a1 = ((m + en[i]) % 720) / 2 - 90; if (a1 == a0) a1 += 2;
        d.start_angle = (a0 + 360) % 360; d.end_angle = (a1 + 360) % 360; lv_draw_arc(l, &d);
        float a = ((m + s[i]) % 720) * M_PI / 360; lv_draw_rect_dsc_t r; lv_draw_rect_dsc_init(&r); r.bg_color = C(SKY); r.radius = LV_RADIUS_CIRCLE;
        int cx = 240 + lroundf(192 * sinf(a)) - 0, cy = 240 - lroundf(192 * cosf(a)); lv_area_t z = {cx - 6, cy - 6, cx + 6, cy + 6}; lv_draw_rect(l, &r, &z);
    }
}
static float hand_gap(float a, float h, float m) { float g = 7; for (int k = 0; k < 2; k++) { float b = k ? m : h, x = fabsf(fmodf(a - b + 3 * M_PI, 2 * M_PI) - M_PI); if (x < g) g = x; } return g; }
static void sel_exec(void *o, int32_t v) {   // v in tenths of a degree
    float a = v / 10.0f * M_PI / 180; lv_obj_align(h_sel, LV_ALIGN_CENTER, lroundf(182 * sinf(a)), -lroundf(182 * cosf(a)));
    lv_arc_set_rotation(h_mark, (int)lroundf(v / 10.0f) - 90 - 20 + 360);
}
static void home_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); h_ring = group(s); h_dig = group(s); h_ana = group(s);
    h_mark = lv_arc_create(h_ring); lv_obj_set_size(h_mark, 468, 468); lv_obj_center(h_mark); lv_obj_remove_style(h_mark, NULL, LV_PART_KNOB); lv_obj_remove_flag(h_mark, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_bg_angles(h_mark, 0, 40); lv_arc_set_angles(h_mark, 0, 40); lv_obj_set_style_arc_opa(h_mark, 0, LV_PART_MAIN); lv_obj_set_style_arc_width(h_mark, 6, LV_PART_INDICATOR);
    for (int i = 0; i < APPS; i++) { int x, y; icon_pos(i, &x, &y); h_glyph[i] = icon(h_ring, app[i].icon, TXT2); lv_obj_align(h_glyph[i], LV_ALIGN_CENTER, x - 240, y - 240); }
    h_sel = disc(h_ring, 84, EMBER, 0, -182); h_selg = icon(h_sel, app[0].icon, BG);
    h_date = text(h_ring, &c20, TXT2, -78); h_time = tnum(h_ring, &n84, 0xFFFFFF, -22); h_name = text(h_ring, &h28, EMBER, 42); h_info = text(h_ring, &c20, TXT3, 78);
    scale(h_dig, &minutes); c_tick = line(h_dig, pt, 4, EMBER);
    c_date = text(h_dig, &l26, TXT2, -104); c_time = tnum(h_dig, &n136, 0xFFFFFF, 0); c_foot = text(h_dig, &l26, PEACH, 100); c_wic = icon(h_dig, &ic_sun, TXT2); lv_image_set_scale(c_wic, 192);
    scale(h_ana, &dial_marks); lv_obj_t *rain = lv_obj_create(h_ana); lv_obj_remove_style_all(rain); lv_obj_set_size(rain, W, H); lv_obj_add_event_cb(rain, rain_draw, LV_EVENT_DRAW_MAIN, NULL);
    a_foot = text(h_ana, &c20, TXT3, 100); lv_obj_set_style_text_letter_space(a_foot, 1, 0);
    a_wx = lv_obj_create(h_ana); lv_obj_remove_style_all(a_wx); lv_obj_set_size(a_wx, 170, 98);
    a_wic = icon(a_wx, &ic_cloud, 0xFFFFFF); lv_image_set_scale(a_wic, 200); lv_obj_align(a_wic, LV_ALIGN_TOP_LEFT, 4, -4);
    a_wt = lv_label_create(a_wx); lv_obj_set_style_text_font(a_wt, &h34, 0); lv_obj_set_style_text_color(a_wt, C(0xFFFFFF), 0); lv_obj_align(a_wt, LV_ALIGN_TOP_LEFT, 64, 0);
    a_whl = lv_label_create(a_wx); lv_obj_set_style_text_font(a_whl, &c20, 0); lv_obj_set_style_text_color(a_whl, C(TXT3), 0); lv_obj_align(a_whl, LV_ALIGN_TOP_MID, 0, 46);
    a_wrain = lv_label_create(a_wx); lv_obj_set_style_text_font(a_wrain, &c20, 0); lv_obj_set_style_text_color(a_wrain, C(0x58A8F8), 0); lv_obj_align(a_wrain, LV_ALIGN_TOP_MID, 0, 72);
    hand_h = line(h_ana, ph, 12, 0xFFFFFF); hand_m = line(h_ana, pm, 8, 0xFFFFFF); hand_s = line(h_ana, ps, 2, EMBER);
    disc(h_ana, 16, EMBER, 0, 0); disc(h_ana, 6, BG, 0, 0);
}
static void vis(lv_obj_t *o, bool on) { if (on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) { if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); } }
static const char *const profiles[] = {"Browser", "Photo editor", "Video editor", "Code editor"};
static void home_info(int i, char *n, size_t z, const char *f) {
    if (i == A_TIMER) { if (st.run) snprintf(n, z, "%s left", f); else snprintf(n, z, "%d min", (st.left_ms + 59999) / 60000); }
    else if (i == A_SET) snprintf(n, z, "Brightness %d", cfg.bright);
    else if (i == A_DIAL) snprintf(n, z, "%s", profiles[cfg.profile]);
    else if (i == A_MUSIC) strlcpy(n, spotify.linked && spotify.active ? spotify.title : "Play, pause, volume", z);
    else if (i == A_WX) snprintf(n, z, weather.valid ? "%s, %d°" : "Set a place on the settings page", weather_text(weather.code), weather.temp);
    else if (i == A_PC) { if (!HELPER_ON()) snprintf(n, z, "Needs Knob Helper on your Mac"); else if (helper.has_evt) strlcpy(n, helper.title, z); else snprintf(n, z, "No more meetings today"); }
    else if (i == A_SMART) { int on = 0; for (int k = 0; k < ha.n; k++) on += ha.it[k].on && ha.it[k].kind != HA_SCENE && ha.it[k].kind != HA_SCRIPT;
        if (!ha.configured) snprintf(n, z, "Set up on the settings page"); else if (!ha.connected) strlcpy(n, ha.status, z); else if (on) snprintf(n, z, "%d on", on); else snprintf(n, z, "All off"); }
    else snprintf(n, z, "Teams controls");
}
static void home_refresh(void) {
    static int shown = -1; char t[16], d[32], f[24] = ""; clock_text(t, sizeof t, d, sizeof d);
    vis(h_ring, !st.idle); vis(h_dig, st.idle && !cfg.face); vis(h_ana, st.idle && cfg.face);
    if (st.run) mmss(f, sizeof f, timer_left());
    time_t now = time(NULL); struct tm l; localtime_r(&now, &l);
    static int layout = -1;
    if (layout != cfg.screens) {   // place the chosen screens evenly round the ring
        layout = cfg.screens; for (int i = 0; i < APPS; i++) { int x, y; icon_pos(i, &x, &y); lv_obj_align(h_glyph[i], LV_ALIGN_CENTER, x - 240, y - 240); vis(h_glyph[i], cfg.screens >> i & 1); }
        int n; if (slot(st.sel, &n) < 0) st.sel = A_SET; shown = -1;
    }
    char wx[24] = ""; if (weather.valid) snprintf(wx, sizeof wx, "%d°", weather.temp);
    if (!st.idle) {
        tnum_set(h_time, t);
        if (shown != st.sel) {
            int nv, si = slot(st.sel, &nv); float to = si * 360.0f / nv, from = sel_angle; if (shown < 0) from = to;
            if (to - from > 180) from += 360; if (from - to > 180) from -= 360;
            for (int i = 0; i < APPS; i++) vis(h_glyph[i], i != st.sel && (cfg.screens >> i & 1));
            lv_image_set_src(h_selg, app[st.sel].icon); lv_obj_set_style_bg_color(h_sel, C(accent[st.sel]), 0); lv_obj_set_style_arc_color(h_mark, C(accent[st.sel]), LV_PART_INDICATOR);
            lv_obj_set_style_text_color(h_name, C(accent[st.sel]), 0);
            lv_anim_delete(h_sel, sel_exec); lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, h_sel); lv_anim_set_exec_cb(&a, sel_exec); lv_anim_set_values(&a, lroundf(from * 10), lroundf(to * 10));
            lv_anim_set_duration(&a, shown < 0 || cur != A_HOME ? 0 : 140); lv_anim_set_path_cb(&a, lv_anim_path_ease_out); lv_anim_start(&a); if (shown < 0 || cur != A_HOME) sel_exec(h_sel, lroundf(to * 10));
            sel_angle = to; shown = st.sel;
        }
        char n[40]; home_info(st.sel, n, sizeof n, f); put(h_name, app[st.sel].name); char dd[48]; snprintf(dd, sizeof dd, "%s%s%s", clock_set() ? d : "", *wx && clock_set() ? "  ·  " : "", wx); put(h_date, dd); put(h_info, n);
    } else if (!cfg.face) {
        char g[40] = "", hl[32] = ""; if (weather.valid) wx_headline(hl, sizeof hl);
        if (*f) snprintf(g, sizeof g, "Timer %s", f); else if (weather.valid && !strncmp(hl, "Rain", 4)) snprintf(g, sizeof g, "%d°  %s", weather.temp, hl); else if (weather.valid) snprintf(g, sizeof g, "%d°  %s", weather.temp, weather_text(weather.code));
        tnum_set(c_time, t); put(c_date, d); put(c_foot, g); lv_obj_set_style_text_color(c_foot, C(*f ? PEACH : TXT2), 0);
        vis(c_wic, !*f && weather.valid); if (weather.valid && !*f) { lv_image_set_src(c_wic, weather_icon(weather.code, weather.day)); lv_obj_update_layout(c_foot); lv_obj_align_to(c_wic, c_foot, LV_ALIGN_OUT_LEFT_MID, 0, 0); } vis(c_tick, clock_set());
        float a = l.tm_sec * M_PI / 30; pt[0] = (lv_point_precise_t){240 + 204 * sinf(a), 240 - 204 * cosf(a)}; pt[1] = (lv_point_precise_t){240 + 218 * sinf(a), 240 - 218 * cosf(a)}; lv_line_set_points(c_tick, pt, 2);
    } else {
        static int last = -1; int k = clock_set() ? l.tm_hour * 60 + l.tm_min : 10 * 60 + 9;
        static int lw = -1; int wkey = weather.valid ? weather.temp * 1000 + weather.code : -1;
        if (k != last || wkey != lw) {
            last = k; lw = wkey; float m = (k % 60) * M_PI / 30, h = (k % 720) * M_PI / 360; hand(hand_h, ph, h, 112, 18); hand(hand_m, pm, m, 176, 18);
            // put the weather where the hands are furthest away, and the date opposite it
            static const float pos[4][3] = {{0, 0, -96}, {M_PI / 2, 92, 0}, {M_PI, 0, 96}, {3 * M_PI / 2, -92, 0}}; int best = 2; float g = -1;
            for (int i = 0; i < 4; i++) { float x = hand_gap(pos[i][0], h, m); if (x > g + .05f) { g = x; best = i; } }
            int other = (best + 2) % 4; if (hand_gap(pos[other][0], h, m) < .5f) { other = -1; float g2 = -1; for (int i = 0; i < 4; i++) if (i != best) { float x = hand_gap(pos[i][0], h, m); if (x > g2) { g2 = x; other = i; } } }
            lv_obj_align(a_wx, LV_ALIGN_CENTER, pos[best][1], pos[best][2]); lv_obj_align(a_foot, LV_ALIGN_CENTER, pos[other][1], pos[other][2] + (other == 1 || other == 3 ? 0 : 0));
            vis(a_wx, weather.valid);
            if (weather.valid) { char b[24]; snprintf(b, sizeof b, "%d°", weather.temp); lv_label_set_text(a_wt, b); snprintf(b, sizeof b, "%d° / %d°", weather.hi, weather.lo); lv_label_set_text(a_whl, b); lv_image_set_src(a_wic, weather_icon(weather.code, weather.day)); lv_obj_invalidate(h_ana); }
        }
        char rl[32]; rain_label(rl, sizeof rl); if (strcmp(lv_label_get_text(a_wrain), rl)) { lv_label_set_text(a_wrain, rl); lv_obj_invalidate(h_ana); }
        static int ls = -1; if (l.tm_sec != ls) { ls = l.tm_sec; hand(hand_s, ps, ls * M_PI / 30, 196, 34); }
        char g[40]; if (*f) snprintf(g, sizeof g, "TIMER %s", f); else if (clock_set()) strftime(g, sizeof g, "%a %e", &l); else snprintf(g, sizeof g, "Time not set");
        for (char *c = g; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
        put(a_foot, g);
    }
}
static void home_turn(int d) { if (st.idle) { home_mode(false); return; } int l[APPS], n = shown_apps(l), i = slot(st.sel, &n); st.sel = l[((i + d) % n + n) % n]; home_refresh(); }
static void home_press(void) { if (st.idle) home_mode(false); else show(st.sel); }
static bool home_page(int d) { if (!st.idle) return false; cfg.face ^= 1; save_at = NOW() + 2 * SEC; return true; }
static bool home_tap(int x, int y) {
    if (st.idle) { home_mode(false); return true; }
    for (int i = 0; i < APPS; i++) { int ix, iy; if (!(cfg.screens >> i & 1)) continue; icon_pos(i, &ix, &iy); if (in(x, y, ix, iy, 58)) { st.sel = i; home_refresh(); show(i); return true; } }
    return false;
}

// ---- shared parts for the computer-control screens
#define K_CTRL 0x01
#define K_SHIFT 0x02
#define K_ALT 0x04
#define K_GUI 0x08
static uint8_t cmd(void) { return cfg.os ? K_CTRL : K_GUI; }   // Cmd on a Mac, Ctrl on Windows
static void note(const char *t) { snprintf(st.note, sizeof st.note, "%s", t); st.note_until = NOW() + 1200000; }
static const char *noted(const char *fallback) { return NOW() < st.note_until ? st.note : fallback; }
typedef struct { lv_obj_t *track, *comet; int pos; } spin_t;   // a short arc that travels as you turn: shows motion without claiming a value
static void spin_build(spin_t *s, lv_obj_t *p, uint32_t c) {
    s->track = rim(p, TRACK, TRACK, 10, true); lv_obj_set_style_arc_opa(s->track, 0, LV_PART_INDICATOR);
    s->comet = lv_arc_create(p); lv_obj_set_size(s->comet, 468, 468); lv_obj_center(s->comet); lv_obj_remove_style(s->comet, NULL, LV_PART_KNOB); lv_obj_remove_flag(s->comet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_opa(s->comet, 0, LV_PART_MAIN); lv_obj_set_style_arc_width(s->comet, 10, LV_PART_INDICATOR); lv_obj_set_style_arc_color(s->comet, C(c), LV_PART_INDICATOR);
    lv_arc_set_bg_angles(s->comet, 0, 36); lv_arc_set_angles(s->comet, 0, 36); lv_arc_set_rotation(s->comet, 252);
}
static void spin(spin_t *s, int d) { s->pos += d; lv_arc_set_rotation(s->comet, ((252 + s->pos * 9) % 360 + 360) % 360); }
static lv_obj_t *round_button(lv_obj_t *p, int size, uint32_t c, const lv_image_dsc_t *i, int y, lv_obj_t **g) { lv_obj_t *b = disc(p, size, c, 0, y); *g = icon(b, i, BG); return b; }

// ---- Music: Spotify with cover art when signed in; otherwise the computer's media keys
// Turn = volume (faster when you turn faster). Press and turn = skip, after a short wind-up so it never happens by accident.
static lv_obj_t *m_keys, *m_spot, *m_cover, *m_none, *m_title, *m_artist, *m_prog, *m_vol, *m_volbox, *m_volnum, *m_pp, *m_ppg, *m_sub, *m_btn, *m_g;
static lv_obj_t *m_empty, *m_etitle, *m_esub, *m_edisc, *m_eg, *m_wind_arc, *m_skip, *m_skipg;
static spin_t m_spin; static int64_t m_vol_until, m_pp_until, m_skip_until, m_hint_until; static int m_shown_seq = -1, m_wind, m_skip_dir; static bool m_fired;
static bool sp_on(void) { return spotify.linked && net.state == NET_ONLINE; }
static void music_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0);
    m_keys = group(s); spin_build(&m_spin, m_keys, PEACH); m_title = text(m_keys, &h34, 0xFFFFFF, -70); put(m_title, "Music"); m_sub = text(m_keys, &c20, TXT2, -30);
    m_btn = round_button(m_keys, 96, PEACH, &ic_play, 70, &m_g); lv_image_set_src(m_g, &ic_music);
    m_spot = group(s); m_cover = lv_image_create(m_spot); lv_obj_center(m_cover);
    m_none = disc(m_spot, 150, RAISED, 0, -40); icon(m_none, &ic_music, TXT2);
    lv_obj_t *g = lv_obj_create(m_spot); lv_obj_remove_style_all(g); lv_obj_set_size(g, W, 44); lv_obj_align(g, LV_ALIGN_TOP_LEFT, 0, 318);
    lv_obj_set_style_bg_opa(g, 255, 0); lv_obj_set_style_bg_color(g, C(BG), 0); lv_obj_set_style_bg_grad_color(g, C(BG), 0); lv_obj_set_style_bg_main_opa(g, 0, 0); lv_obj_set_style_bg_grad_opa(g, 255, 0); lv_obj_set_style_bg_grad_dir(g, LV_GRAD_DIR_VER, 0);
    lv_obj_t *cap = lv_obj_create(m_spot); lv_obj_remove_style_all(cap); lv_obj_set_size(cap, W, 120); lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 360); lv_obj_set_style_bg_opa(cap, 255, 0); lv_obj_set_style_bg_color(cap, C(BG), 0);
    m_title = text(m_spot, &h28, 0xFFFFFF, 140); lv_label_set_long_mode(m_title, LV_LABEL_LONG_DOT); lv_obj_set_width(m_title, 330); lv_obj_align(m_title, LV_ALIGN_CENTER, 0, 140);
    m_artist = text(m_spot, &c20, TXT2, 174); lv_label_set_long_mode(m_artist, LV_LABEL_LONG_DOT); lv_obj_set_width(m_artist, 280); lv_obj_align(m_artist, LV_ALIGN_CENTER, 0, 174);
    m_prog = rim(m_spot, 0x101010, 0xFFFFFF, 6, true); lv_obj_set_style_arc_opa(m_prog, 140, LV_PART_MAIN);
    m_vol = rim(m_spot, 0x202020, PEACH, 10, false); m_volbox = disc(m_spot, 150, BG, 0, -30); lv_obj_set_style_bg_opa(m_volbox, 200, 0); m_volnum = tnum(m_volbox, &n84, 0xFFFFFF, 0);
    m_pp = disc(m_spot, 96, BG, 0, -30); lv_obj_set_style_bg_opa(m_pp, 210, 0); m_ppg = icon(m_pp, &ic_play, 0xFFFFFF);
    m_wind_arc = rim(m_spot, 0x202020, 0xFFFFFF, 10, true); lv_arc_set_bg_angles(m_wind_arc, 0, 90); lv_arc_set_range(m_wind_arc, 0, 300); lv_obj_set_style_arc_opa(m_wind_arc, 0, LV_PART_MAIN);
    m_skip = disc(m_spot, 112, BG, 0, -30); lv_obj_set_style_bg_opa(m_skip, 210, 0); m_skipg = icon(m_skip, &ic_next, 0xFFFFFF);
    m_empty = group(m_spot); m_edisc = disc(m_empty, 120, RAISED, 0, -64); m_eg = icon(m_edisc, &ic_music, TXT2);
    m_etitle = text(m_empty, &h34, 0xFFFFFF, 28); m_esub = text(m_empty, &c20, TXT2, 70); lv_obj_set_width(m_esub, 320); lv_label_set_long_mode(m_esub, LV_LABEL_LONG_DOT);
}
static void music_refresh(void) {
    bool sp = sp_on(); vis(m_keys, !sp); vis(m_spot, sp); music_visible = cur == A_MUSIC && sp;
    if (!sp) { put(m_sub, noted(spotify.linked ? "Spotify offline: computer keys" : "Turn for volume")); return; }
    int64_t t = NOW(); if (spotify.starting && t - spotify.starting > 8 * SEC) { spotify.starting = 0; snprintf(spotify.problem, sizeof spotify.problem, "%s did not start", spotify.resume[0] ? spotify.resume : "Spotify"); }
    bool has = spotify.active;
    vis(m_empty, !has); vis(m_cover, has && spotify.cover_ok); vis(m_none, has && !spotify.cover_ok); vis(m_title, has); vis(m_artist, has); vis(m_prog, has);
    if (!has) {   // nothing playing: say what a press will do, and offer nothing that cannot work
        char b[80]; bool can = spotify.resume[0] || usb_active();
        if (spotify.starting) { put(m_etitle, "Starting…"); snprintf(b, sizeof b, "%s", spotify.resume); }
        else { put(m_etitle, "Nothing playing");
            if (spotify.problem[0]) snprintf(b, sizeof b, "%s", spotify.problem);
            else if (spotify.resume[0]) snprintf(b, sizeof b, "Press to play on %s", spotify.resume);
            else snprintf(b, sizeof b, usb_active() ? "Press to play on this computer" : "Start Spotify on a device"); }
        put(m_esub, b); lv_obj_set_style_text_color(m_esub, C(t < m_hint_until ? 0xFFFFFF : TXT2), 0);
        lv_image_set_src(m_eg, can && !spotify.starting ? &ic_play : &ic_music); lv_obj_set_style_bg_color(m_edisc, C(can ? PEACH : RAISED), 0); lv_obj_set_style_image_recolor(m_eg, C(can ? BG : TXT2), 0);
    } else {
        put(m_title, spotify.title); put(m_artist, spotify.artist);
        int p = spotify.progress_ms + (spotify.playing ? (int)((t - spotify.at) / 1000) : 0); if (spotify.duration_ms && p > spotify.duration_ms) p = spotify.duration_ms;
        lv_arc_set_value(m_prog, spotify.duration_ms ? (int)((int64_t)p * 1000 / spotify.duration_ms) : 0);
    }
    if (spotify.cover_ok && lv_image_get_src(m_cover) != spotify.cover) { lv_image_set_src(m_cover, spotify.cover); lv_obj_center(m_cover); }
    uint32_t acc = spotify.accent ? spotify.accent : PEACH;
    bool v = has && t < m_vol_until; vis(m_vol, v); vis(m_volbox, v); lv_obj_set_style_arc_color(m_vol, C(acc), LV_PART_INDICATOR);
    if (v) { char b[8]; snprintf(b, sizeof b, "%d", spotify.volume); tnum_set(m_volnum, b); arc_to(m_vol, spotify.volume * 10, true); }
    bool w = has && m_wind != 0, sk = has && (w || t < m_skip_until);   // wind-up: an arc fills towards the skip; the symbol stays a moment after
    vis(m_wind_arc, w); vis(m_skip, sk && !v);
    if (w) { lv_arc_set_mode(m_wind_arc, m_wind > 0 ? LV_ARC_MODE_NORMAL : LV_ARC_MODE_REVERSE); lv_arc_set_rotation(m_wind_arc, m_wind > 0 ? 270 : 180); lv_obj_set_style_arc_color(m_wind_arc, C(acc), LV_PART_INDICATOR); arc_to(m_wind_arc, abs(m_wind) * 100, true); }
    else lv_arc_set_value(m_wind_arc, 0);
    if (sk) { int d = w ? m_wind : m_skip_dir; lv_image_set_src(m_skipg, d > 0 ? &ic_next : &ic_prev); lv_obj_set_style_bg_opa(m_skip, w ? 120 + abs(m_wind) * 30 : 210, 0); }
    vis(m_pp, has && t < m_pp_until && !v && !sk); lv_image_set_src(m_ppg, spotify.playing ? &ic_pause : &ic_play);
    lv_obj_set_style_arc_color(m_prog, C(spotify.accent ? spotify.accent : 0xFFFFFF), LV_PART_INDICATOR);
}
static void music_hint(void) { m_hint_until = NOW() + 1500000; music_refresh(); }
static void music_turn(int d) {
    if (!sp_on()) { for (int i = 0; i < abs(d); i++) usb_media(d > 0 ? 0xE9 : 0xEA); spin(&m_spin, d); note(d > 0 ? "Volume up" : "Volume down"); music_refresh(); return; }
    if (!spotify.active) { music_hint(); return; }   // no player: no made-up volume
    static int64_t last; int64_t t = NOW(); int gap = (t - last) / 1000; last = t;
    int step = abs(d) >= 3 || gap < 45 ? 6 : gap < 110 ? 4 : 2;   // per click: slow turns are precise, fast turns cover the range
    spotify.volume = clampi(spotify.volume + (d > 0 ? 1 : -1) * LV_MIN(abs(d) * step, 20), 0, 100); spotify_cmd(SP_VOLUME, spotify.volume); m_vol_until = t + 1200000; m_skip_until = 0; music_refresh();
}
static void music_press(void) {
    if (!sp_on()) { usb_media(0xCD); note("Play or pause sent"); music_refresh(); return; }
    if (!spotify.active) {
        if (spotify.starting) return;
        if (spotify.resume[0]) { spotify.problem[0] = 0; spotify_cmd(SP_RESUME, 0); spotify.starting = NOW(); LOG("resume on %s", spotify.resume); }
        else if (usb_active()) { usb_media(0xCD); spotify.starting = NOW(); }
        else music_hint();
        music_refresh(); return;
    }
    spotify.playing = !spotify.playing; spotify_cmd(spotify.playing ? SP_PLAY : SP_PAUSE, 0); spotify.at = NOW(); m_pp_until = NOW() + 1500000; m_vol_until = m_skip_until = 0; music_refresh();
}
static int m_dir = 1;
static void music_skip(int d) {   // optimistic: if the song's cover is already here it slides in at once, Spotify confirms later
    int p = spotify.progress_ms + (spotify.playing ? (int)((NOW() - spotify.at) / 1000) : 0);
    m_skip_dir = d; m_skip_until = NOW() + 600000; m_vol_until = 0;
    if (d < 0 && p > 3000) { spotify_cmd(SP_RESTART, 0); spotify.progress_ms = 0; spotify.at = NOW(); note("From the start"); LOG("restart song"); music_refresh(); return; }
    spotify_cmd(d > 0 ? SP_NEXT : SP_PREV, 0); m_dir = d;
    char t[96], a[96]; if (spotify_neighbour(d, t, a, sizeof t)) { strlcpy(spotify.title, t, sizeof spotify.title); strlcpy(spotify.artist, a, sizeof spotify.artist); spotify.progress_ms = 0; spotify.at = NOW(); LOG("skip: cover ready"); }
    else LOG("skip: waiting for cover");
    music_refresh();
}
static bool music_swipe(int d) { if (!spotify.active) { music_hint(); return false; } music_skip(d); return true; }
static void music_wind(int d, bool first) {   // press and turn
    if (!sp_on()) { if (first) { usb_media(d > 0 ? 0xB5 : 0xB6); note(d > 0 ? "Next track" : "Previous track"); music_refresh(); } return; }
    if (!spotify.active) { music_hint(); return; }
    if (m_fired) return;
    if (m_wind && (d > 0) != (m_wind > 0)) m_wind = 0;   // changed direction: start over
    m_wind += d; if (abs(m_wind) >= 3) { m_fired = true; int k = m_wind; m_wind = 0; music_skip(k > 0 ? 1 : -1); return; }
    music_refresh();
}
static void music_wind_end(void) { m_wind = 0; m_fired = false; music_refresh(); }
static bool music_page(int d) {
    if (!sp_on()) { usb_media(d > 0 ? 0xB5 : 0xB6); note(d > 0 ? "Next track" : "Previous track"); return true; }
    return false;
}
static bool music_tap(int x, int y) {
    if (sp_on() && !spotify.active) { if (!in(x, y, 240, 240, 150)) return false; music_press(); return true; }
    if (sp_on() ? !in(x, y, 240, 210, 90) : !in(x, y, 240, 310, 58)) return false; music_press(); return true;
}

// ---- Weather: now, the next hours, the next days. Turning moves between them; press refreshes.
#define RAIN 0x58A8F8
static const char *const wdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static lv_obj_t *w_pg[3], *w_none, *w_dot[3];
static lv_obj_t *w_head, *w_icon, *w_temp, *w_text, *w_sv[3], *w_sl[3], *w_arrow; static lv_point_precise_t w_ap[5];   // now
static lv_obj_t *w_sum, *w_hic[7], *w_ht[7], *w_hh[7];                                                                  // next hours
static lv_obj_t *w_dhead, *w_dd[4], *w_di[4], *w_dr[4], *w_dlo[4], *w_dhi[4], *w_dtr[4], *w_dbar[4];                   // next days
static int hx(int i) { return 60 + i * 30; }   // x of hour i on the timeline
static lv_obj_t *at(lv_obj_t *p, const lv_font_t *f, uint32_t c, int x, int y, int w, lv_text_align_t al) {   // a label with its centre line at y, in a box from x
    lv_obj_t *l = lv_label_create(p); lv_obj_set_style_text_font(l, f, 0); lv_obj_set_style_text_color(l, C(c), 0); lv_obj_set_width(l, w); lv_obj_set_style_text_align(l, al, 0);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, x, y - lv_font_get_line_height(f) / 2); lv_label_set_text(l, ""); return l;
}
static void hours_draw(lv_event_t *e) {   // temperature curve with a soft fill, and rain bars underneath
    if (!weather.valid || weather.hours < 2) return; lv_layer_t *l = lv_event_get_layer(e); int n = weather.hours, lo = 99, hi = -99;
    for (int i = 0; i < n; i++) { lo = LV_MIN(lo, weather.h_temp[i]); hi = LV_MAX(hi, weather.h_temp[i]); }
    int span = LV_MAX(hi - lo, 4); float mid = (hi + lo) / 2.0f; int y[13];
    for (int i = 0; i < n; i++) y[i] = 248 - (int)lroundf((weather.h_temp[i] - mid) * 56.0f / span);   // curve band 220..276
    lv_draw_rect_dsc_t r; lv_draw_rect_dsc_init(&r); r.bg_color = C(SKY); r.bg_opa = 40;
    for (int x = hx(0); x < hx(n - 1); x += 3) {   // fill, three pixels at a time, under the line
        int i = (x - hx(0)) / 30; float f = (x - hx(i)) / 30.0f; int yy = y[i] + (int)((y[i + 1] - y[i]) * f);
        lv_area_t a = {x, yy, x + 2, 292}; lv_draw_rect(l, &r, &a);
    }
    lv_draw_line_dsc_t d; lv_draw_line_dsc_init(&d); d.color = C(0xFFFFFF); d.width = 3; d.round_start = d.round_end = 1;
    for (int i = 0; i + 1 < n; i++) { d.p1.x = hx(i); d.p1.y = y[i]; d.p2.x = hx(i + 1); d.p2.y = y[i + 1]; lv_draw_line(l, &d); }
    lv_draw_rect_dsc_t dot; lv_draw_rect_dsc_init(&dot); dot.bg_color = C(0xFFFFFF); dot.radius = LV_RADIUS_CIRCLE; lv_area_t da = {hx(0) - 6, y[0] - 6, hx(0) + 6, y[0] + 6}; lv_draw_rect(l, &dot, &da);
    lv_draw_line_dsc_t b; lv_draw_line_dsc_init(&b); b.color = C(HAIR); b.width = 1; b.p1.x = hx(0) - 10; b.p2.x = hx(n - 1) + 10; b.p1.y = b.p2.y = 342; lv_draw_line(l, &b);
    for (int i = 0; i < n; i++) {
        int p = weather.h_rain[i]; if (p < 10) continue; int h = LV_MAX(3, p * 38 / 100);
        lv_draw_rect_dsc_t rb; lv_draw_rect_dsc_init(&rb); rb.bg_color = C(RAIN); rb.bg_opa = p >= 70 ? 255 : p >= 40 ? 200 : 110; rb.radius = 3;
        lv_area_t a = {hx(i) - 7, 341 - h, hx(i) + 7, 341}; lv_draw_rect(l, &rb, &a);
    }
}
static void wx_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); scale(s, &minutes); for (int i = 0; i < 3; i++) w_pg[i] = group(s);
    lv_obj_t *p = w_pg[0];
    w_head = text(p, &l26, SKY, -156); w_icon = icon(p, &ic_sun, 0xFFFFFF); lv_image_set_scale(w_icon, 400); lv_obj_align(w_icon, LV_ALIGN_CENTER, 0, -98);
    w_temp = tnum(p, &n120, 0xFFFFFF, 0); w_text = text(p, &h28, TXT2, 70);
    for (int i = 0; i < 3; i++) { w_sv[i] = at(p, &l26, 0xFFFFFF, 240 + (i - 1) * 124 - 60, 240 + 118, 120, LV_TEXT_ALIGN_CENTER); w_sl[i] = at(p, &c20, TXT3, 240 + (i - 1) * 124 - 60, 240 + 146, 120, LV_TEXT_ALIGN_CENTER); }
    put(w_sl[0], "Feels"); put(w_sl[1], "Wind km/h");
    w_arrow = lv_line_create(p); lv_obj_set_style_line_width(w_arrow, 3, 0); lv_obj_set_style_line_color(w_arrow, C(SKY), 0); lv_obj_set_style_line_rounded(w_arrow, true, 0);
    p = w_pg[1]; put(text(p, &c20, TXT3, -178), "Next 12 hours"); w_sum = text(p, &l26, 0xFFFFFF, -148);
    lv_obj_t *cv = lv_obj_create(p); lv_obj_remove_style_all(cv); lv_obj_set_size(cv, W, H); lv_obj_add_event_cb(cv, hours_draw, LV_EVENT_DRAW_MAIN, NULL);
    for (int k = 0; k < 7; k++) {
        int x = hx(k * 2); w_hic[k] = icon(p, &ic_sun, 0xFFFFFF); lv_image_set_scale(w_hic[k], 170); lv_obj_align(w_hic[k], LV_ALIGN_TOP_LEFT, x - 24, 136 - 24);
        w_ht[k] = at(p, &c20, 0xFFFFFF, x - 30, 176, 60, LV_TEXT_ALIGN_CENTER); w_hh[k] = at(p, &c20, TXT3, x - 30, 364, 60, LV_TEXT_ALIGN_CENTER);
    }
    p = w_pg[2]; put(text(p, &c20, TXT3, -178), "Next days"); w_dhead = text(p, &l26, 0xFFFFFF, -148);
    for (int i = 0; i < 4; i++) {
        int y = 240 - 88 + i * 58;
        w_dd[i] = at(p, &l26, 0xFFFFFF, 48, y, 80, LV_TEXT_ALIGN_LEFT); w_di[i] = icon(p, &ic_sun, 0xFFFFFF); lv_image_set_scale(w_di[i], 150); lv_obj_align(w_di[i], LV_ALIGN_TOP_LEFT, 150 - 24, y - 24);
        w_dr[i] = at(p, &c20, RAIN, 172, y, 54, LV_TEXT_ALIGN_CENTER); w_dlo[i] = at(p, &l26, TXT2, 222, y, 46, LV_TEXT_ALIGN_RIGHT);
        w_dtr[i] = disc(p, 6, TRACK, 0, 0); lv_obj_set_size(w_dtr[i], 96, 6); lv_obj_set_style_radius(w_dtr[i], 3, 0); lv_obj_align(w_dtr[i], LV_ALIGN_TOP_LEFT, 276, y - 3);
        w_dbar[i] = disc(p, 6, RAIN, 0, 0); lv_obj_set_style_radius(w_dbar[i], 3, 0); lv_obj_set_style_bg_grad_color(w_dbar[i], C(0xFFB060), 0); lv_obj_set_style_bg_grad_dir(w_dbar[i], LV_GRAD_DIR_HOR, 0);
        w_dhi[i] = at(p, &l26, 0xFFFFFF, 380, y, 50, LV_TEXT_ALIGN_LEFT);
    }
    w_none = text(s, &l26, TXT2, 0); pills(s, w_dot, 3, 186);
}
static void wx_refresh(void) {
    vis(w_none, !weather.valid); for (int i = 0; i < 3; i++) vis(w_pg[i], weather.valid && i == st.wx_page); dots(w_dot, 3, st.wx_page);
    if (!weather.valid) { put(w_none, cfg.lat || cfg.lon ? (net.state == NET_ONLINE ? "Loading weather…" : "Weather needs Wi-Fi") : "Choose a place on\nthe settings page"); return; }
    static int64_t drawn_at = -1, page_shown = -1; bool same = drawn_at == weather.at && page_shown == st.wx_page; char b[64];
    if (st.wx_page == 0) {   // the headline changes with the clock, so it is checked every time
        wx_headline(b, sizeof b); put(w_head, NOW() < st.note_until ? st.note : b);
    }
    if (same) return; drawn_at = weather.at; page_shown = st.wx_page;
    snprintf(b, sizeof b, "%d°", weather.temp); tnum_set(w_temp, b); lv_image_set_src(w_icon, weather_icon(weather.code, weather.day));
    snprintf(b, sizeof b, "%s  ·  %d° / %d°", weather_text(weather.code), weather.hi, weather.lo); put(w_text, b);
    snprintf(b, sizeof b, "%d°", weather.feels); put(w_sv[0], b); snprintf(b, sizeof b, "%d", weather.wind); put(w_sv[1], b);
    { float a = (weather.wind_dir + 180) * M_PI / 180, sn = sinf(a), cs = cosf(a); int cx, cy = 240 + 118;   // arrow: where the wind blows to, left of the number
      lv_obj_update_layout(w_sv[1]); cx = 240 - lv_font_get_glyph_width(&l26, '0', 0) * (int)strlen(b) / 2 - 16; float hx2 = 9 * sn, hy2 = -9 * cs;
      w_ap[0] = (lv_point_precise_t){cx + hx2 - 6 * sinf(a - 0.6f), cy + hy2 + 6 * cosf(a - 0.6f)}; w_ap[1] = (lv_point_precise_t){cx + hx2, cy + hy2};
      w_ap[2] = (lv_point_precise_t){cx - hx2, cy - hy2}; w_ap[3] = w_ap[1]; w_ap[4] = (lv_point_precise_t){cx + hx2 - 6 * sinf(a + 0.6f), cy + hy2 + 6 * cosf(a + 0.6f)};
      lv_line_set_points(w_arrow, w_ap, 5); vis(w_arrow, weather.wind > 0); }
    if (weather.day) { snprintf(b, sizeof b, "%d", weather.uv); put(w_sv[2], b); put(w_sl[2], weather.uv >= 6 ? "UV high" : weather.uv >= 3 ? "UV moderate" : "UV low"); }
    else { int m = now_min(); hhmm(b, sizeof b, weather.days ? (m < weather.d_rise[0] ? weather.d_rise[0] : weather.d_rise[1]) : 0); put(w_sv[2], b); put(w_sl[2], "Sunrise"); }
    // next hours: summary line, then icons and temperatures every two hours
    int r0 = -1, r1 = -1, top = 0, lo = 99, hi = -99;
    for (int i = 0; i < weather.hours; i++) { lo = LV_MIN(lo, weather.h_temp[i]); hi = LV_MAX(hi, weather.h_temp[i]); if (weather.h_rain[i] >= 40) { if (r0 < 0) r0 = i; r1 = i; top = LV_MAX(top, weather.h_rain[i]); } }
    if (r0 == 0) snprintf(b, sizeof b, "Rain until %02d:00, up to %d%%", (weather.h_hour[r1] + 1) % 24, top);
    else if (r0 > 0) snprintf(b, sizeof b, "Rain %02d–%02d, up to %d%%", weather.h_hour[r0], (weather.h_hour[r1] + 1) % 24, top);
    else snprintf(b, sizeof b, "Dry, %d° to %d°", lo, hi);
    put(w_sum, b);
    for (int k = 0; k < 7; k++) { int i = k * 2; bool ok = i < weather.hours; vis(w_hic[k], ok); if (!ok) { put(w_ht[k], ""); put(w_hh[k], ""); continue; }
        lv_image_set_src(w_hic[k], weather_icon(weather.h_code[i], weather.h_day[i])); lv_obj_set_style_image_recolor(w_hic[k], C(weather.h_rain[i] >= 40 ? RAIN : 0xFFFFFF), 0);
        snprintf(b, sizeof b, "%d°", weather.h_temp[i]); put(w_ht[k], b); if (i == 0) put(w_hh[k], "Now"); else { snprintf(b, sizeof b, "%02d", weather.h_hour[i]); put(w_hh[k], b); } }
    // next days: rows on one shared temperature scale
    int dlo = 99, dhi = -99, cold = 0, warm = 0, wet = -1; for (int i = 0; i < weather.days; i++) { if (weather.d_lo[i] < dlo) { dlo = weather.d_lo[i]; cold = i; } if (weather.d_hi[i] > dhi) { dhi = weather.d_hi[i]; warm = i; } if (wet < 0 && weather.d_rain[i] >= 60) wet = i; }
    const char *dn[4]; for (int i = 0; i < 4; i++) dn[i] = i == 0 ? "Today" : i == 1 ? "Tomorrow" : wdays[weather.d_wday[i]];
    if (wet >= 0) snprintf(b, sizeof b, wet == 0 ? "Rain likely today" : "Rain likely %s", wet == 1 ? "tomorrow" : dn[wet]);
    else if (dlo <= 3) snprintf(b, sizeof b, "Coldest %s, %d°", cold == 0 ? "today" : cold == 1 ? "tomorrow" : dn[cold], dlo);
    else snprintf(b, sizeof b, "Warmest %s, %d°", warm == 0 ? "today" : warm == 1 ? "tomorrow" : dn[warm], dhi);
    put(w_dhead, b); int range = LV_MAX(dhi - dlo, 1);
    for (int i = 0; i < 4; i++) { bool ok = i < weather.days; vis(w_di[i], ok); vis(w_dtr[i], ok); vis(w_dbar[i], ok); if (!ok) continue;
        put(w_dd[i], i == 0 ? "Today" : wdays[weather.d_wday[i]]); lv_image_set_src(w_di[i], weather_icon(weather.d_code[i], true));
        if (weather.d_rain[i] >= 20) snprintf(b, sizeof b, "%d%%", weather.d_rain[i]); else b[0] = 0; put(w_dr[i], b);
        snprintf(b, sizeof b, "%d°", weather.d_lo[i]); put(w_dlo[i], b); snprintf(b, sizeof b, "%d°", weather.d_hi[i]); put(w_dhi[i], b);
        int x0 = (weather.d_lo[i] - dlo) * 96 / range, x1 = (weather.d_hi[i] - dlo) * 96 / range; lv_obj_set_size(w_dbar[i], LV_MAX(x1 - x0, 8), 6); lv_obj_align(w_dbar[i], LV_ALIGN_TOP_LEFT, 276 + LV_MIN(x0, 88), 240 - 88 + i * 58 - 3); }
}
static void wx_turn(int d) { page(d > 0 ? 1 : -1); }
static void wx_press(void) { cloud_weather_now(); note("Updating…"); wx_refresh(); }
static bool wx_page(int d) { int p = st.wx_page + d; if (p < 0 || p > 2 || !weather.valid) return false; st.wx_page = p; return true; }
static bool wx_tap(int x, int y) { return false; }

// ---- Smart home: one Home Assistant control per page. Turn moves between them, press switches, press and turn dims.
static lv_obj_t *z_grp, *z_name, *z_state, *z_btn, *z_g, *z_arc, *z_hint, *z_msg, *z_dot[HA_MAX], *z_dots; static int64_t z_ran_until;
static void smart_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); z_arc = rim(s, 0x2A2418, LAMP, 10, false); z_grp = group(s);
    z_name = text(z_grp, &h28, 0xFFFFFF, 0); lv_label_set_long_mode(z_name, LV_LABEL_LONG_DOT); lv_obj_set_size(z_name, 330, 2 * lv_font_get_line_height(&h28)); lv_obj_align(z_name, LV_ALIGN_BOTTOM_MID, 0, -(240 + 72));   // up to two lines, ending above the state
    lv_obj_set_style_text_align(z_name, LV_TEXT_ALIGN_CENTER, 0); z_state = text(z_grp, &c20, TXT2, -54); z_btn = disc(z_grp, 140, RAISED, 0, 36); z_g = icon(z_btn, &ic_bulb, TXT2); lv_image_set_scale(z_g, 360);
    z_hint = text(z_grp, &c20, TXT3, 140); z_msg = text(s, &l26, TXT2, 0); lv_obj_set_style_text_line_space(z_msg, 6, 0);
    z_dots = pills(s, z_dot, HA_MAX, 186);
}
static void smart_refresh(void) {
    int n = ha.n; if (st.ha_page >= n) st.ha_page = n ? n - 1 : 0;
    const char *msg = !ha.configured ? "Set up Home Assistant\non the settings page" : !n ? "Choose controls on\nthe settings page" : !ha.connected && !ha.it[st.ha_page].known ? ha.status : NULL;
    vis(z_msg, msg != NULL); vis(z_grp, !msg); vis(z_dots, !msg && n > 1); if (msg) { put(z_msg, msg); vis(z_arc, false); return; }
    for (int i = 0; i < HA_MAX; i++) vis(z_dot[i], i < n); dots(z_dot, n, st.ha_page);
    ha_item_t *it = &ha.it[st.ha_page]; bool act = it->kind == HA_SCENE || it->kind == HA_SCRIPT, lit = it->on && !act; char b[64];
    put(z_name, it->name);
    if (!it->avail && it->known) snprintf(b, sizeof b, "Unavailable");
    else if (act) snprintf(b, sizeof b, NOW() < z_ran_until ? "Done" : it->kind == HA_SCENE ? "Scene" : "Script");
    else if (lit && it->dimmable) snprintf(b, sizeof b, "On  ·  %d%%", it->bright); else snprintf(b, sizeof b, it->on ? "On" : "Off");
    if (!ha.connected) strlcat(b, "  ·  offline", sizeof b);
    put(z_state, b);
    lv_image_set_src(z_g, it->kind == HA_LIGHT ? &ic_bulb : act ? &ic_spark : &ic_power);
    lv_obj_set_style_bg_color(z_btn, C(lit ? LAMP : act && NOW() < z_ran_until ? LAMP : RAISED), 0); lv_obj_set_style_image_recolor(z_g, C(lit || (act && NOW() < z_ran_until) ? BG : it->avail ? 0xFFFFFF : TXT3), 0);
    bool arc = it->kind == HA_LIGHT && it->dimmable; vis(z_arc, arc); if (arc) { lv_obj_set_style_arc_color(z_arc, C(lit ? LAMP : 0x5A5040), LV_PART_INDICATOR); arc_to(z_arc, lit ? it->bright * 10 : 0, cur == A_SMART); }
    put(z_hint, act ? "Press to run" : arc ? "Press to switch, press and turn to dim" : "Press to switch");
}
static void smart_turn(int d) { page(d > 0 ? 1 : -1); }
static void smart_press(void) {
    if (!ha.n || !ha.configured) return; ha_item_t *it = &ha.it[st.ha_page];
    if (it->kind == HA_SCENE || it->kind == HA_SCRIPT) z_ran_until = NOW() + 1500000;
    else { it->on = !it->on; if (it->on && it->dimmable && !it->bright) it->bright = 100; }   // shown at once; Home Assistant confirms
    ha_toggle(st.ha_page); smart_refresh();
}
static void smart_dim(int d) {
    if (!ha.n) return; ha_item_t *it = &ha.it[st.ha_page]; if (it->kind != HA_LIGHT || !it->dimmable) return;
    it->bright = clampi((it->on ? it->bright : 0) + d * 5, 0, 100); it->on = it->bright > 0; ha_dim(st.ha_page, it->bright); smart_refresh();
}
static bool smart_page(int d) { int p = st.ha_page + d; if (p < 0 || p >= ha.n) return false; st.ha_page = p; return true; }
static bool smart_tap(int x, int y) { if (!ha.n || !in(x, y, 240, 276, 80)) return false; smart_press(); return true; }

// ---- Doorbell: the camera picture, full screen, the moment someone rings
static lv_obj_t *b_img, *b_title, *b_sub, *b_none, *b_ntext; static int bell_back = A_HOME; static int64_t bell_at;
static void bell_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); b_img = lv_image_create(s); lv_obj_center(b_img);
    lv_obj_t *g = lv_obj_create(s); lv_obj_remove_style_all(g); lv_obj_set_size(g, W, 60); lv_obj_align(g, LV_ALIGN_TOP_LEFT, 0, 302);
    lv_obj_set_style_bg_opa(g, 255, 0); lv_obj_set_style_bg_color(g, C(BG), 0); lv_obj_set_style_bg_grad_color(g, C(BG), 0); lv_obj_set_style_bg_main_opa(g, 0, 0); lv_obj_set_style_bg_grad_opa(g, 230, 0); lv_obj_set_style_bg_grad_dir(g, LV_GRAD_DIR_VER, 0);
    lv_obj_t *cap = lv_obj_create(s); lv_obj_remove_style_all(cap); lv_obj_set_size(cap, W, 120); lv_obj_align(cap, LV_ALIGN_TOP_LEFT, 0, 360); lv_obj_set_style_bg_opa(cap, 230, 0); lv_obj_set_style_bg_color(cap, C(BG), 0);
    b_none = disc(s, 150, LAMP, 0, -50); lv_obj_t *i = icon(b_none, &ic_bell, BG); lv_image_set_scale(i, 400); b_ntext = text(s, &l26, TXT2, 60);
    b_title = text(s, &h28, 0xFFFFFF, 140); b_sub = text(s, &c20, TXT2, 174);
}
static void bell_refresh(void) {
    bool has = ha.cam_set && ha.photo; vis(b_img, has); vis(b_none, !has); vis(b_ntext, !has);
    if (has && lv_image_get_src(b_img) != ha.photo) { lv_image_set_src(b_img, ha.photo); lv_obj_center(b_img); }
    put(b_ntext, ha.cam_set ? "Getting the picture…" : "Someone is at the door");
    put(b_title, ha.bell_name[0] ? ha.bell_name : "Doorbell");
    char b[48], t[8] = ""; time_t x = time(NULL) - (NOW() - bell_at) / SEC; struct tm l; localtime_r(&x, &l); if (clock_set()) strftime(t, sizeof t, "%H:%M", &l);
    if (t[0]) snprintf(b, sizeof b, "Rang at %s  ·  press to close", t); else snprintf(b, sizeof b, "Press to close"); put(b_sub, b);
}
static void bell_press(void) { bell_visible = false; show(bell_back); }
static bool bell_tap(int x, int y) { bell_press(); return true; }

// ---- Computer (from Knob Helper on the Mac): the next meeting with Join, an overview of four stats,
// and one live view per stat with its last two minutes drawn behind the number.
static lv_obj_t *p_pg[3], *p_msg, *p_dot[6], *p_dots, *p_title, *p_when, *p_count, *p_join, *p_jlab;
static lv_obj_t *p_ov[4], *p_ovl[4], *p_big, *p_name, *p_unit, *p_chart; static int64_t p_join_until, p_note_until; static char p_note[40];
static const char *const st_name[] = {"CPU", "Memory", "Battery", "Network"};
static int pc_stats(int *k) { int n = 0; for (int i = 0; i < 4; i++) if (i != 2 || helper.bat >= 0) k[n++] = i; return n; }   // no battery page on a desktop Mac
static int pc_pages(void) { int k[4]; return 2 + pc_stats(k); }
static int pc_stat_of_page(void) { int k[4]; pc_stats(k); return st.pc_page >= 2 ? k[st.pc_page - 2] : -1; }
static void netval(int kbps, char *v, size_t n, const char **unit) { if (kbps >= 1000) { snprintf(v, n, "%d", (kbps + 500) / 1000); *unit = "Mbit/s"; } else { snprintf(v, n, "%d", kbps); *unit = "kbit/s"; } }
// The stat's last two minutes as a smooth curve in its own band above the page dots: values softened over five samples,
// drawn as a Catmull-Rom spline, with a fill that fades towards the baseline and a glowing dot for "now".
#define CH_X0 64
#define CH_X1 416
#define CH_TOP 300
#define CH_BOT 396
static float chart_y(const float *y, int n, float f) {   // spline through the points at fractional index f
    int i = (int)f; if (i >= n - 1) return y[n - 1]; float t = f - i;
    float p0 = y[i > 0 ? i - 1 : 0], p1 = y[i], p2 = y[i + 1], p3 = y[i + 2 < n ? i + 2 : n - 1];
    float v = 0.5f * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
    return v < CH_TOP ? CH_TOP : v > CH_BOT ? CH_BOT : v;
}
static void chart_draw(lv_event_t *e) {
    int k = pc_stat_of_page(); if (k < 0 || helper.hn < 2) return; lv_layer_t *l = lv_event_get_layer(e);
    int n = helper.hn; const int32_t *h = helper.hist[k] + HIST - n; float top = 100, y[HIST];
    if (k == 3) { top = 1000; for (int i = 0; i < n; i++) if (h[i] > top) top = h[i]; top *= 1.25f; }
    for (int i = 0; i < n; i++) {   // soften: 1-4-6-4-1 over neighbours, ends clamped
        static const int w[5] = {1, 4, 6, 4, 1}; float sum = 0;
        for (int j = -2; j <= 2; j++) { int q = i + j < 0 ? 0 : i + j >= n ? n - 1 : i + j; sum += w[j + 2] * (float)LV_CLAMP(0, h[q], (int32_t)top); }
        y[i] = CH_BOT - (sum / 16) * (CH_BOT - CH_TOP) / top;
    }
    float step = (CH_X1 - CH_X0) / (float)(HIST - 1); int xs = (int)(CH_X1 - (n - 1) * step);
    lv_draw_line_dsc_t base; lv_draw_line_dsc_init(&base); base.color = C(HAIR); base.width = 1; base.p1.x = CH_X0; base.p2.x = CH_X1; base.p1.y = base.p2.y = CH_BOT + 1; lv_draw_line(l, &base);
    lv_draw_rect_dsc_t r; lv_draw_rect_dsc_init(&r); r.bg_opa = 255; r.bg_grad.dir = LV_GRAD_DIR_VER; r.bg_grad.stops_count = 2;
    r.bg_grad.stops[0] = (lv_grad_stop_t){.color = C(IRIS), .opa = 90, .frac = 0}; r.bg_grad.stops[1] = (lv_grad_stop_t){.color = C(IRIS), .opa = 0, .frac = 255};
    for (int x = xs; x < CH_X1; x += 2) { int yy = (int)chart_y(y, n, (x - xs) / step); if (yy < CH_BOT) { lv_area_t a = {x, yy, x + 1, CH_BOT}; lv_draw_rect(l, &r, &a); } }
    lv_draw_line_dsc_t d; lv_draw_line_dsc_init(&d); d.color = C(IRIS); d.width = 3; d.round_start = d.round_end = 1;
    float px = xs, py = chart_y(y, n, 0);
    for (int x = xs + 3; x <= CH_X1; x += 3) { float qy = chart_y(y, n, (x - xs) / step); d.p1.x = px; d.p1.y = py; d.p2.x = x; d.p2.y = qy; lv_draw_line(l, &d); px = x; py = qy; }
    lv_draw_rect_dsc_t g; lv_draw_rect_dsc_init(&g); g.radius = LV_RADIUS_CIRCLE; g.bg_color = C(IRIS); int cy = (int)y[n - 1];
    g.bg_opa = 50; lv_area_t ga = {CH_X1 - 11, cy - 11, CH_X1 + 11, cy + 11}; lv_draw_rect(l, &g, &ga);
    g.bg_opa = 255; lv_area_t da = {CH_X1 - 5, cy - 5, CH_X1 + 5, cy + 5}; lv_draw_rect(l, &g, &da);
}
static void pc_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); for (int i = 0; i < 3; i++) p_pg[i] = group(s);
    lv_obj_t *p = p_pg[0]; put(text(p, &c20, TXT3, -150), "Next meeting");
    p_title = text(p, &h28, 0xFFFFFF, -100); lv_obj_set_width(p_title, 330); lv_label_set_long_mode(p_title, LV_LABEL_LONG_DOT); lv_obj_set_height(p_title, 2 * lv_font_get_line_height(&h28)); lv_obj_align(p_title, LV_ALIGN_CENTER, 0, -92);
    p_when = text(p, &c20, TXT2, -34); p_count = text(p, &l26, IRIS, 4);
    lv_obj_t *g; p_join = round_button(p, 96, GREEN, &ic_camera, 86, &g); p_jlab = text(p, &c20, TXT2, 150);
    p = p_pg[1];   // overview: four numbers in a quartered circle
    lv_obj_t *hl = lv_obj_create(p); lv_obj_remove_style_all(hl); lv_obj_set_size(hl, 300, 1); lv_obj_set_style_bg_opa(hl, 255, 0); lv_obj_set_style_bg_color(hl, C(HAIR), 0); lv_obj_align(hl, LV_ALIGN_CENTER, 0, 4);
    lv_obj_t *vl = lv_obj_create(p); lv_obj_remove_style_all(vl); lv_obj_set_size(vl, 1, 280); lv_obj_set_style_bg_opa(vl, 255, 0); lv_obj_set_style_bg_color(vl, C(HAIR), 0); lv_obj_align(vl, LV_ALIGN_CENTER, 0, 4);
    for (int i = 0; i < 4; i++) { int x = i % 2 ? 92 : -92, y = i > 1 ? 74 : -78;
        p_ov[i] = tnum(p, &n84, 0xFFFFFF, y - 8); lv_obj_set_width(p_ov[i], 180); lv_obj_align(p_ov[i], LV_ALIGN_CENTER, x, y - 8);
        p_ovl[i] = text(p, &c20, TXT2, y + 40); lv_obj_align(p_ovl[i], LV_ALIGN_CENTER, x, y + 40); }
    p = p_pg[2];   // one stat, live
    p_chart = lv_obj_create(p); lv_obj_remove_style_all(p_chart); lv_obj_set_size(p_chart, W, H); lv_obj_add_event_cb(p_chart, chart_draw, LV_EVENT_DRAW_MAIN, NULL);
    p_name = text(p, &l26, TXT2, -132); p_big = tnum(p, &n136, 0xFFFFFF, -34); p_unit = text(p, &c20, TXT3, 40);
    p_msg = text(s, &l26, TXT2, 0); lv_obj_set_style_text_line_space(p_msg, 6, 0); p_dots = pills(s, p_dot, 6, 186);
}
static void pc_refresh(void) {
    bool on = HELPER_ON(); int np = pc_pages(); if (st.pc_page >= np) st.pc_page = np - 1;
    int view = st.pc_page < 2 ? st.pc_page : 2, k = pc_stat_of_page();
    vis(p_msg, !on); for (int i = 0; i < 3; i++) vis(p_pg[i], on && view == i); vis(p_dots, on); for (int i = 0; i < 6; i++) vis(p_dot[i], i < np); dots(p_dot, np, st.pc_page);
    if (!on) { put(p_msg, "Install Knob Helper\non your Mac"); return; }
    char b[64]; const char *unit;
    if (view == 0) {
        bool has = helper.has_evt; vis(p_join, has && helper.join); vis(p_when, has); vis(p_count, has);
        if (!has) { put(p_title, "No more meetings today"); put(p_jlab, ""); return; }
        put(p_title, helper.title);
        time_t a = helper.ev_start, z = helper.ev_end; struct tm la, lz; localtime_r(&a, &la); localtime_r(&z, &lz); char x[8], y[8]; strftime(x, sizeof x, "%H:%M", &la); strftime(y, sizeof y, "%H:%M", &lz);
        snprintf(b, sizeof b, "%s–%s", x, y); put(p_when, b);
        int64_t now = time(NULL); long m = (long)((helper.ev_start - now + 59) / 60), left = (long)((helper.ev_end - now + 59) / 60);
        if (now >= helper.ev_start) snprintf(b, sizeof b, "Now  ·  %ld min left", left); else if (m >= 120) snprintf(b, sizeof b, "In %ld h %ld min", m / 60, m % 60); else snprintf(b, sizeof b, "In %ld min", m);
        put(p_count, b); lv_obj_set_style_text_color(p_count, C(now >= helper.ev_start - 120 ? GREEN : IRIS), 0);
        put(p_jlab, !helper.join ? "No meeting link" : NOW() < p_join_until ? "Opening on your Mac" : "Press to join");
    } else if (view == 1) {
        int v[4] = {helper.cpu, helper.mem, helper.bat, helper.down};
        for (int i = 0; i < 4; i++) {
            if (i == 3) { netval(v[3], b, sizeof b, &unit); tnum_set(p_ov[i], b); char u[32]; snprintf(u, sizeof u, "%s down", unit); put(p_ovl[i], u); }
            else { if (v[i] >= 0) snprintf(b, sizeof b, "%d", v[i]); else snprintf(b, sizeof b, "-"); tnum_set(p_ov[i], b); snprintf(b, sizeof b, "%s %%", st_name[i]); put(p_ovl[i], i == 2 && v[i] < 0 ? "No battery" : b); }
            tnum_color(p_ov[i], (i < 2 && v[i] >= 85) || (i == 2 && v[i] >= 0 && v[i] <= 15) ? EMBER : i == st.pc_stat ? IRIS : 0xFFFFFF);
        }
    } else {
        static uint32_t drawn; static int drawn_k = -1; if (drawn != helper.stat_seq || drawn_k != k) { drawn = helper.stat_seq; drawn_k = k; lv_obj_invalidate(p_chart); }   // new data, or another stat
        st.pc_stat = k; put(p_name, NOW() < p_note_until ? p_note : st_name[k]);
        if (k == 3) { netval(helper.down, b, sizeof b, &unit); tnum_set(p_big, b); char u[48], up[16]; const char *uu; netval(helper.up, up, sizeof up, &uu); snprintf(u, sizeof u, "%s down  ·  %s %s up", unit, up, uu); put(p_unit, u); }
        else { snprintf(b, sizeof b, "%d", (int)helper.hist[k][HIST - 1]); tnum_set(p_big, b); put(p_unit, k == 2 ? "percent charged" : "percent"); }
    }
}
static void pc_turn(int d) { page(d > 0 ? 1 : -1); }
static void pc_press(void) {
    if (!HELPER_ON()) return;
    if (st.pc_page == 0) { if (!helper.has_evt || !helper.join) return; if (!console_quiet) { printf("HELPER join\n"); fflush(stdout); } p_join_until = NOW() + 3 * SEC; LOG("join sent to the Mac"); }
    else { if (!console_quiet) { printf("HELPER monitor\n"); fflush(stdout); } snprintf(p_note, sizeof p_note, "Opening Activity Monitor"); p_note_until = NOW() + 2 * SEC; }
    pc_refresh();
}
static bool pc_page(int d) { int p = st.pc_page + d; if (p < 0 || p >= pc_pages() || !HELPER_ON()) return false; st.pc_page = p; return true; }
static bool pc_tap(int x, int y) {
    if (st.pc_page == 0) { if (!in(x, y, 240, 326, 64)) return false; pc_press(); return true; }
    if (st.pc_page == 1) {   // a number on the overview opens its live view
        int i = (x > 240) + 2 * (y > 244), k[4], n = pc_stats(k); for (int j = 0; j < n; j++) if (k[j] == i) { st.pc_page = 2 + j; pc_refresh(); return true; }
    }
    return false;
}

// ---- App dial: one profile per kind of app, swipe between its tools
typedef enum { T_SCROLL, T_ZOOM, T_TABS, T_UNDO, T_BRUSH, T_FRAMES } tool_t;
static const tool_t tools[4][3] = {{T_SCROLL, T_ZOOM, T_TABS}, {T_BRUSH, T_ZOOM, T_UNDO}, {T_FRAMES, T_ZOOM, T_UNDO}, {T_SCROLL, T_UNDO, T_ZOOM}};
static const char *const tool_name[] = {"Scroll", "Zoom", "Tabs", "Undo", "Brush size", "Frames"};
static const char *const tool_press[] = {"Press: back to top", "Press: actual size", "Press: new tab", "Press: save", "Press: swap colours", "Press: play"};
static lv_obj_t *d_prof, *d_tool, *d_hint, *d_dot[3]; static spin_t d_spin;
static void dial_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); spin_build(&d_spin, s, BLUE);
    lv_obj_t *p = disc(s, 56, RAISED, 0, -112); lv_obj_set_size(p, 236, 56); lv_obj_align(p, LV_ALIGN_CENTER, 0, -112); d_prof = lv_label_create(p); lv_obj_set_style_text_font(d_prof, &l26, 0); lv_obj_set_style_text_color(d_prof, C(0xFFFFFF), 0); lv_obj_center(d_prof);
    d_tool = text(s, &h38, BLUE, -8); d_hint = text(s, &c20, TXT2, 44); pills(s, d_dot, 3, 150);
}
static void dial_refresh(void) {
    tool_t t = tools[cfg.profile][st.tool]; put(d_prof, profiles[cfg.profile]); put(d_tool, tool_name[t]); put(d_hint, noted(tool_press[t])); dots(d_dot, 3, st.tool);
}
static void dial_turn(int d) {
    tool_t t = tools[cfg.profile][st.tool]; uint8_t c = cmd(); int n = abs(d), up = d > 0;
    for (int i = 0; i < n; i++) switch (t) {
        case T_SCROLL: usb_scroll(up ? -1 : 1); break;
        case T_ZOOM: usb_key(c, up ? 0x2E : 0x2D); break;                                  // = and -
        case T_TABS: usb_key(K_CTRL | (up ? 0 : K_SHIFT), 0x2B); break;                    // Ctrl+Tab
        case T_UNDO: if (up) usb_key(cfg.os ? K_CTRL : K_GUI | K_SHIFT, cfg.os ? 0x1C : 0x1D); else usb_key(c, 0x1D); break;   // redo / undo
        case T_BRUSH: usb_key(0, up ? 0x30 : 0x2F); break;                                 // ] and [
        case T_FRAMES: usb_key(0, up ? 0x4F : 0x50); break;                                // right and left arrows
    }
    spin(&d_spin, d);
}
static void dial_press(void) {
    tool_t t = tools[cfg.profile][st.tool]; uint8_t c = cmd();
    switch (t) {
        case T_SCROLL: usb_key(cfg.os ? K_CTRL : K_GUI, cfg.os ? 0x4A : 0x52); break;   // Ctrl+Home, Cmd+Up
        case T_ZOOM: usb_key(c, 0x27); break; case T_TABS: usb_key(c, 0x17); break; case T_UNDO: usb_key(c, 0x16); break;
        case T_BRUSH: usb_key(0, 0x1B); break; case T_FRAMES: usb_key(0, 0x2C); break;
    }
    note("Sent"); dial_refresh();
}
static bool dial_page(int d) { int t = st.tool + d; if (t < 0 || t > 2) return false; st.tool = t; return true; }
static bool dial_tap(int x, int y) { if (abs(y - 128) < 40 && abs(x - 240) < 130) { cfg.profile = (cfg.profile + 1) % 4; st.tool = 0; save_at = NOW() + 2 * SEC; dial_refresh(); return true; } return false; }

// ---- Call: Teams shortcuts. The knob cannot see the real mic state, so it never claims one.
static const char *const call_name[] = {"Toggle mic", "Toggle camera", "Raise hand", "Leave call"};
static const lv_image_dsc_t *const call_icon[] = {&ic_call, &ic_camera, &ic_hand, &ic_leave};
static lv_obj_t *k_title, *k_sub, *k_btn, *k_g, *k_dot[4]; static spin_t k_spin;
static void call_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); spin_build(&k_spin, s, GREEN);
    put(text(s, &c20, TXT3, -132), "Teams"); k_title = text(s, &h34, 0xFFFFFF, -88); k_sub = text(s, &c20, TXT2, -50);
    k_btn = round_button(s, 120, RAISED, &ic_call, 50, &k_g); lv_obj_set_style_image_recolor(k_g, C(0xFFFFFF), 0); pills(s, k_dot, 4, 150);
}
static void call_refresh(void) {
    bool leave = st.call_page == 3, armed = leave && NOW() < st.leave_armed;
    put(k_title, call_name[st.call_page]); put(k_sub, noted(armed ? "Press again to leave" : leave ? "Press twice" : "Press to send"));
    lv_obj_set_style_bg_color(k_btn, C(leave ? (armed ? RED : 0x401010) : RAISED), 0); lv_image_set_src(k_g, call_icon[st.call_page]); dots(k_dot, 4, st.call_page);
}
static void call_turn(int d) { page(d > 0 ? 1 : -1); }
static void call_press(void) {
    static const uint8_t key[] = {0x10, 0x12, 0x0E, 0x0B};   // M, O, K, H
    if (st.call_page == 3 && NOW() > st.leave_armed) { st.leave_armed = NOW() + 3 * SEC; call_refresh(); return; }
    usb_key(cmd() | K_SHIFT, key[st.call_page]); st.leave_armed = 0; note("Sent to Teams"); call_refresh();
}
static bool call_page(int d) { int p = st.call_page + d; if (p < 0 || p > 3) return false; st.call_page = p; st.leave_armed = 0; return true; }
static bool call_tap(int x, int y) { if (!in(x, y, 240, 290, 64)) return false; call_press(); return true; }

// ---- Timer
static lv_obj_t *t_arc, *t_time, *t_btn, *t_icon, *t_lab, *t_pre[4], *t_pdot, *t_pres;
static const int presets[] = {5, 15, 25, 50};
static void timer_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); t_arc = rim(s, 0x281410, EMBER, 10, true); scale(s, &minutes);
    t_pres = group(s); for (int i = 0; i < 4; i++) { char b[8]; snprintf(b, sizeof b, "%d", presets[i]); t_pre[i] = text(t_pres, &l26, TXT3, 0); put(t_pre[i], b); lv_obj_align(t_pre[i], LV_ALIGN_CENTER, (i * 2 - 3) * 34, -112); }
    t_pdot = disc(t_pres, 6, EMBER, 0, -88);
    t_time = tnum(s, &n120, 0xFFFFFF, -12); t_lab = text(s, &c20, TXT2, 58); t_btn = disc(s, 88, EMBER, 0, 124); t_icon = icon(t_btn, &ic_play, BG);
    lv_obj_set_style_border_color(t_btn, C(EMBER), 0); lv_obj_set_style_border_width(t_btn, 0, 0);
}
static void timer_refresh(void) {
    char b[16]; int l = timer_left(); mmss(b, sizeof b, l); tnum_set(t_time, b); arc_to(t_arc, l / 3600, cur == A_TIMER && !st.run);
    char e[24]; if (!st.run && st.left_ms < st.total_ms) snprintf(e, sizeof e, "Paused"); else if (!clock_set()) snprintf(e, sizeof e, st.run ? "Running" : "Ready");
    else { time_t x = time(NULL) + l / 1000; struct tm z; localtime_r(&x, &z); strftime(e, sizeof e, st.run ? "Ends %H:%M" : "Until %H:%M", &z); }
    put(t_lab, e);
    static int ic = -1; if (ic != st.run) { ic = st.run; lv_image_set_src(t_icon, ic ? &ic_pause : &ic_play); lv_obj_set_style_bg_color(t_btn, C(ic ? BG : EMBER), 0); lv_obj_set_style_border_width(t_btn, ic ? 2 : 0, 0); lv_obj_set_style_image_recolor(t_icon, C(ic ? EMBER : BG), 0); }
    vis(t_pres, !st.run);
    static int shown = -2; int on = -1; for (int i = 0; i < 4; i++) if (st.total_ms == presets[i] * 60000) on = i;
    if (on != shown) { shown = on; for (int i = 0; i < 4; i++) lv_obj_set_style_text_color(t_pre[i], C(i == on ? 0xFFFFFF : TXT3), 0); vis(t_pdot, on >= 0); if (on >= 0) lv_obj_align(t_pdot, LV_ALIGN_CENTER, (on * 2 - 3) * 34, -88); }
}
static int timer_left(void) {
    if (!st.run) return st.left_ms;
    int l = (st.end - NOW()) / 1000; return l < 0 ? 0 : l;
}
static void timer_turn(int d) {
    if (st.run) { st.end += d * 60 * SEC; if (st.end < NOW() + 10 * SEC) st.end = NOW() + 10 * SEC; if (timer_left() > 3600000) st.end = NOW() + 3600 * SEC; int l = timer_left(); if (l > st.total_ms) st.total_ms = l; }
    else { int m = d > 0 ? st.left_ms / 60000 + d : (st.left_ms + 59999) / 60000 + d; st.left_ms = st.total_ms = clampi(m, 1, 60) * 60000; }
    timer_refresh();
}
static void timer_press(void) { if (st.run) { st.left_ms = timer_left(); st.run = false; } else { if (st.left_ms < 1000) st.left_ms = st.total_ms = 25 * 60000; st.end = NOW() + st.left_ms * 1000LL; st.run = true; } timer_refresh(); }
static bool timer_page(int d) {
    if (st.run) return false;
    int i, m = st.total_ms / 60000; if (d > 0) { for (i = 0; i < 4 && presets[i] <= m; i++); i %= 4; } else { for (i = 3; i >= 0 && presets[i] >= m; i--); if (i < 0) i = 3; }
    st.left_ms = st.total_ms = presets[i] * 60000; return true;
}
static bool timer_tap(int x, int y) {
    if (!st.run && y > 92 && y < 164 && abs(x - 240) < 140) { st.left_ms = st.total_ms = presets[clampi((x - 104) / 68, 0, 3)] * 60000; timer_refresh(); return true; }
    if (!in(x, y, 240, 364, 60)) return false;
    timer_press(); return true;
}

// ---- Timer alert: the one screen that floods with colour
static lv_obj_t *al_sub, *al_btn; static int back_to = A_HOME; static int64_t alert_at;
static void scale_exec(void *o, int32_t v) { lv_obj_set_style_transform_scale(o, v, 0); }
static void alert_build(lv_obj_t *s) {
    static const scale_t k = {60, 5, 210, 216, 206, 0xB04828, 0xB04828, 2, 3};
    lv_obj_set_style_bg_color(s, C(EMBER), 0); scale(s, &k); put(text(s, &h38, BG, -60), "Time is up"); al_sub = text(s, &l26, 0x4C1C10, -16);
    lv_obj_t *g; al_btn = round_button(s, 96, BG, &ic_check, 92, &g); lv_obj_set_style_image_recolor(g, C(0xFFFFFF), 0);
    lv_obj_set_style_transform_pivot_x(al_btn, 48, 0); lv_obj_set_style_transform_pivot_y(al_btn, 48, 0);
    lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, al_btn); lv_anim_set_exec_cb(&a, scale_exec); lv_anim_set_values(&a, 256, 269); lv_anim_set_duration(&a, 900);
    lv_anim_set_playback_duration(&a, 900); lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE); lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out); lv_anim_start(&a);
}
static void alert_refresh(void) { char b[32]; snprintf(b, sizeof b, "%d min done", (st.total_ms + 30000) / 60000); put(al_sub, b); }
static void alert_press(void) { if (NOW() - alert_at < 800000) return; st.left_ms = st.total_ms; show(back_to); }
static bool alert_tap(int x, int y) { alert_press(); return true; }

// ---- Settings
enum { P_BRIGHT, P_SLEEP, P_FACE, P_OS, P_WIFI, P_WEB, P_PROG, P_ABOUT, PAGES };
static lv_obj_t *s_sl[3], *s_shint, *s_wifi, *s_wsub, *s_wbtn, *s_web, *s_wcode, *s_webbtn, *s_hint, *s_arc, *s_pg[PAGES], *s_val, *s_face, *s_os, *s_prog, *s_about, *s_dot[PAGES]; static int64_t prog_armed;
static lv_obj_t *pill_button(lv_obj_t *p, int y, lv_obj_t **lab) { lv_obj_t *b = disc(p, 64, RAISED, 0, y); lv_obj_set_width(b, 200); lv_obj_align(b, LV_ALIGN_CENTER, 0, y); *lab = lv_label_create(b); lv_obj_set_style_text_font(*lab, &l26, 0); lv_obj_set_style_text_color(*lab, C(0xFFFFFF), 0); lv_obj_center(*lab); return b; }
static void set_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); s_arc = rim(s, TRACK, 0xFFFFFF, 10, false); lv_obj_t *l;
    for (int i = 0; i < PAGES; i++) s_pg[i] = group(s);
    put(text(s_pg[P_BRIGHT], &l26, TXT2, -96), "Brightness"); s_val = tnum(s_pg[P_BRIGHT], &n120, 0xFFFFFF, -8); s_hint = text(s_pg[P_BRIGHT], &c20, TXT3, 70);
    put(text(s_pg[P_SLEEP], &l26, TXT2, -96), "Sleep"); for (int i = 0; i < 3; i++) s_sl[i] = text(s_pg[P_SLEEP], &l26, 0xFFFFFF, -44 + i * 44); s_shint = text(s_pg[P_SLEEP], &c20, TXT3, 100);
    put(text(s_pg[P_FACE], &l26, TXT2, -96), "Clock style"); s_face = text(s_pg[P_FACE], &h38, 0xFFFFFF, -30); pill_button(s_pg[P_FACE], 56, &l); lv_label_set_text(l, "Change");
    put(text(s_pg[P_OS], &l26, TXT2, -96), "Computer"); s_os = text(s_pg[P_OS], &h38, 0xFFFFFF, -30); put(text(s_pg[P_OS], &c20, TXT3, 8), "Sets Cmd or Ctrl shortcuts"); pill_button(s_pg[P_OS], 70, &l); lv_label_set_text(l, "Change");
    put(text(s_pg[P_WIFI], &l26, TXT2, -96), "Wi-Fi"); s_wifi = text(s_pg[P_WIFI], &h34, 0xFFFFFF, -40); s_wsub = text(s_pg[P_WIFI], &c20, TXT3, 0); pill_button(s_pg[P_WIFI], 70, &s_wbtn);
    put(text(s_pg[P_WEB], &l26, TXT2, -96), "Settings page"); s_web = text(s_pg[P_WEB], &h28, 0xFFFFFF, -40); s_wcode = text(s_pg[P_WEB], &c20, TXT3, 0); pill_button(s_pg[P_WEB], 70, &s_webbtn);
    put(text(s_pg[P_PROG], &l26, TXT2, -96), "Update mode"); put(text(s_pg[P_PROG], &c20, TXT3, -40), "Restarts with the programming\nport on, for new firmware"); lv_obj_t *b = pill_button(s_pg[P_PROG], 56, &s_prog); (void)b;
    put(text(s_pg[P_ABOUT], &h34, 0xFFFFFF, -118), "Desk knob"); s_about = text(s_pg[P_ABOUT], &c20, TXT2, 16); lv_obj_set_style_text_line_space(s_about, 10, 0);
    pills(s, s_dot, PAGES, 186);
}
static void set_refresh(void) {
    char b[256]; for (int i = 0; i < PAGES; i++) vis(s_pg[i], i == st.set_page); vis(s_arc, st.set_page == P_BRIGHT); dots(s_dot, PAGES, st.set_page);
    snprintf(b, sizeof b, "%d", cfg.bright); tnum_set(s_val, b); arc_to(s_arc, cfg.bright * 10, cur == A_SET && st.set_page == P_BRIGHT);
    put(s_hint, st.set_edit ? "Turn to adjust, press when done" : "Press to adjust"); lv_obj_set_style_arc_color(s_arc, C(st.set_edit ? EMBER : 0xFFFFFF), LV_PART_INDICATOR); tnum_color(s_val, st.set_edit ? EMBER : 0xFFFFFF);
    if (st.set_page == P_WIFI) {
        put(s_wifi, net.ssid[0] ? net.ssid : "Not set up");
        char w[64]; if (net.state == NET_ONLINE) snprintf(w, sizeof w, "%s  ·  %s", net.ip, net.rssi > -60 ? "strong signal" : net.rssi > -72 ? "good signal" : "weak signal");
        else snprintf(w, sizeof w, "%s", net.state == NET_CONNECTING ? "Connecting…" : net.state == NET_FAILED ? "Could not join" : "Set it up with your phone");
        put(s_wsub, w); put(s_wbtn, net.ssid[0] ? "Change" : "Set up");
    }
    if (st.set_page == P_WEB) {
        char w[48]; if (net.web) snprintf(w, sizeof w, "http://%s", net.ip); put(s_web, net.web ? w : net.state == NET_ONLINE ? "Off" : "Needs Wi-Fi");
        if (net.web) snprintf(w, sizeof w, "Code %s", net.code); put(s_wcode, net.web ? w : "Change settings from a browser"); put(s_webbtn, net.web ? "Turn off" : "Turn on");
    }
    if (st.set_page == P_SLEEP) {
        char v[48]; static const char *const lab[] = {"Dim after", "Off after", "Night"};
        for (int i = 0; i < 3; i++) {
            if (i < 2) { int m = i ? slp.off : slp.dim; if (m) snprintf(v, sizeof v, m >= 60 ? "%d h" : "%d min", m >= 60 ? m / 60 : m); else snprintf(v, sizeof v, "never"); }
            else if (!slp.night) snprintf(v, sizeof v, "off"); else { char x[8], y[8]; hhmm(x, sizeof x, slp.nstart); hhmm(y, sizeof y, slp.nend); snprintf(v, sizeof v, "%s–%s, %s", x, y, slp.nmode ? "screen off" : "dim"); }
            snprintf(b, sizeof b, "%s  %s", lab[i], v); put(s_sl[i], b); lv_obj_set_style_text_color(s_sl[i], C(st.sleep_edit == i + 1 ? EMBER : st.sleep_edit ? TXT3 : 0xFFFFFF), 0);
        }
        put(s_shint, st.sleep_edit ? "Turn to change, press for the next" : "At a computer it stays on and only dims");
    }
    put(s_face, cfg.face ? "Round" : "Digital"); put(s_os, cfg.os ? "Windows" : "Mac"); put(s_prog, NOW() < prog_armed ? "Press again" : "Restart");
    if (st.set_page == P_ABOUT) {   // a compact status: the settings page's Device tab has the full one
        static int64_t next; if (NOW() > next) { next = NOW() + 2 * SEC; char up[24]; long m = NOW() / (60 * SEC); if (m >= 60) snprintf(up, sizeof up, "%ld h %ld min", m / 60, m % 60); else snprintf(up, sizeof up, "%ld min", m);
        snprintf(b, sizeof b, "Version " VERSION "  ·  on for %s\n%s  ·  %s\n%d °C  ·  memory %u KB free\nHome Assistant %s  ·  Spotify %s\nHelper %s  ·  last start: %s",
            up, net.state == NET_ONLINE ? net.ip : "Wi-Fi offline", net.state != NET_ONLINE ? "" : net.rssi > -60 ? "strong signal" : net.rssi > -72 ? "good signal" : "weak signal",
            (int)lroundf(chip_temp()), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), ha.connected ? "on" : ha.configured ? "offline" : "off", spotify.linked ? "on" : "off",
            HELPER_ON() ? "on" : "off", reset_text()); put(s_about, b); }
    }
}
static int cycle(int v, const int *opt, int n, int d) { int i = 0; while (i < n && opt[i] != v) i++; return opt[clampi((i < n ? i : 0) + (d > 0 ? 1 : -1), 0, n - 1)]; }
static void set_turn(int d) {
    if (st.set_page == P_SLEEP && st.sleep_edit) {
        static const int dim[] = {1, 2, 5, 10, 0}, off[] = {5, 10, 30, 60, 0};
        if (st.sleep_edit == 1) slp.dim = cycle(slp.dim, dim, 5, d); else if (st.sleep_edit == 2) slp.off = cycle(slp.off, off, 5, d);
        else { int k = slp.night ? 1 + slp.nmode : 0; k = clampi(k + (d > 0 ? 1 : -1), 0, 2); slp.night = k > 0; if (k) slp.nmode = k - 1; }
        save_at = NOW() + 2 * SEC; set_refresh(); return;
    }
    if (!(st.set_page == P_BRIGHT && st.set_edit)) { page(d > 0 ? 1 : -1); return; }
    if (st.set_page == P_BRIGHT) { cfg.bright = clampi(cfg.bright + d * 2, 4, 100); backlight_to(cfg.bright, 0); }
    else if (st.set_page == P_FACE) cfg.face ^= 1; else if (st.set_page == P_OS) cfg.os ^= 1; else return;
    save_at = NOW() + 2 * SEC; set_refresh();
}
static void set_press(void) {
    if (st.set_page == P_BRIGHT) { st.set_edit = !st.set_edit; set_refresh(); }
    else if (st.set_page == P_SLEEP) { st.sleep_edit = (st.sleep_edit + 1) % 4; set_refresh(); }
    else if (st.set_page == P_FACE) { cfg.face ^= 1; save_at = NOW() + 2 * SEC; set_refresh(); }
    else if (st.set_page == P_OS) { cfg.os ^= 1; save_at = NOW() + 2 * SEC; set_refresh(); }
    else if (st.set_page == P_WIFI) { net_setup(true); show(A_SETUP); }
    else if (st.set_page == P_WEB) { if (net.web) net_web(false); else if (net.state == NET_ONLINE) net_web(true); set_refresh(); }
    else if (st.set_page == P_PROG) { if (NOW() < prog_armed) { cfg_save(); usb_programming_restart(); } prog_armed = NOW() + 3 * SEC; set_refresh(); }
}
static bool set_page(int d) { int p = st.set_page + d; if (p < 0 || p >= PAGES) return false; st.set_page = p; st.set_edit = false; st.sleep_edit = 0; return true; }
static bool set_tap(int x, int y) {
    if (st.set_page == P_SLEEP) { int r = (y - 240 + 66) / 44; if (r < 0 || r > 2 || abs(x - 240) > 180) return false; st.sleep_edit = st.sleep_edit == r + 1 ? 0 : r + 1; set_refresh(); return true; }
    int by = st.set_page == P_FACE || st.set_page == P_PROG ? 296 : 310; if (st.set_page < P_FACE || st.set_page > P_PROG || abs(y - by) > 44 || abs(x - 240) > 110) return false; set_press(); return true; }

// ---- Wi-Fi setup with a phone
static lv_obj_t *u_title, *u_qr, *u_card, *u_sub, *u_done; static int u_step = -1;
static void setup_build(lv_obj_t *s) {
    lv_obj_set_style_bg_color(s, C(BG), 0); u_title = text(s, &l26, 0xFFFFFF, -150);
    u_card = disc(s, 196, 0xFFFFFF, 0, -14); lv_obj_set_style_radius(u_card, 22, 0); u_qr = lv_qrcode_create(u_card); lv_qrcode_set_size(u_qr, 168); lv_qrcode_set_dark_color(u_qr, C(BG)); lv_qrcode_set_light_color(u_qr, C(0xFFFFFF)); lv_obj_center(u_qr);
    u_done = icon(s, &ic_check, GREEN); lv_image_set_scale(u_done, 512); lv_obj_align(u_done, LV_ALIGN_CENTER, 0, -30);
    u_sub = text(s, &c20, TXT2, 128); lv_obj_set_style_text_line_space(u_sub, 6, 0);
}
static void setup_refresh(void) {
    int step = net.state == NET_ONLINE && net.setup_joined ? 2 : net.setup_joined ? 1 : 0; char b[96];
    if (step != u_step) {
        u_step = step; vis(u_card, step < 2); vis(u_done, step == 2);
        if (step == 0) { snprintf(b, sizeof b, "WIFI:T:WPA;S:Desk knob setup;P:%s;;", net.setup_pass); lv_qrcode_update(u_qr, b, strlen(b)); put(u_title, "Scan with your phone"); }
        if (step == 1) { lv_qrcode_update(u_qr, "http://192.168.4.1", 18); put(u_title, "Now open the page"); }
        if (step == 2) put(u_title, "Connected");
    }
    if (step == 0) snprintf(b, sizeof b, "Joins the network Desk knob setup\npassword %s", net.setup_pass);
    else if (step == 1) snprintf(b, sizeof b, net.state == NET_CONNECTING ? "Joining %s…" : net.state == NET_FAILED ? "Could not join %s" : "Or go to 192.168.4.1", net.ssid);
    else snprintf(b, sizeof b, "%s\nhttp://%s", net.ssid, net.ip);
    put(u_sub, b);
}
static void setup_press(void) { net_setup(false); u_step = -1; show(A_SET); }
static bool setup_tap(int x, int y) { return false; }

static const app_t app[SCREENS] = {
    [A_MUSIC] = {"Music", &ic_music, music_build, music_refresh, music_turn, music_press, music_page, music_tap},
    [A_WX] = {"Weather", &ic_sun, wx_build, wx_refresh, wx_turn, wx_press, wx_page, wx_tap},
    [A_DIAL] = {"App dial", &ic_dial, dial_build, dial_refresh, dial_turn, dial_press, dial_page, dial_tap},
    [A_TIMER] = {"Timer", &ic_timer, timer_build, timer_refresh, timer_turn, timer_press, timer_page, timer_tap},
    [A_CALL] = {"Call", &ic_call, call_build, call_refresh, call_turn, call_press, call_page, call_tap},
    [A_SET] = {"Settings", &ic_settings, set_build, set_refresh, set_turn, set_press, set_page, set_tap},
    [A_HOME] = {"Home", NULL, home_build, home_refresh, home_turn, home_press, home_page, home_tap},
    [A_ALERT] = {"Alert", NULL, alert_build, alert_refresh, NULL, alert_press, NULL, alert_tap},
    [A_SETUP] = {"Wi-Fi setup", NULL, setup_build, setup_refresh, NULL, setup_press, NULL, setup_tap},
    [A_PC] = {"Computer", &ic_laptop, pc_build, pc_refresh, pc_turn, pc_press, pc_page, pc_tap},
    [A_SMART] = {"Smart home", &ic_house, smart_build, smart_refresh, smart_turn, smart_press, smart_page, smart_tap},
    [A_BELL] = {"Doorbell", NULL, bell_build, bell_refresh, NULL, bell_press, NULL, bell_tap},
};
static void go_home(void) { if (cur == A_BELL) bell_visible = false; if (cur == A_SETUP) { net_setup(false); u_step = -1; } if (cur == A_ALERT) alert_press(); else if (cur == A_HOME) home_mode(!st.idle); else { st.idle = false; show(A_HOME); } }

// ---- instant feedback: the control under the knob sinks the moment it is pressed, before the action on release
static lv_obj_t *pressed;
static lv_obj_t *primary(void) {
    switch (cur) {
    case A_TIMER: return t_btn; case A_CALL: return k_btn; case A_SMART: return ha.n ? z_btn : NULL; case A_PC: return st.pc_page == 0 && helper.has_evt && helper.join ? p_join : NULL;
    case A_MUSIC: return !sp_on() ? m_btn : spotify.active ? NULL : m_edisc;
    case A_HOME: return st.idle ? NULL : h_sel; default: return NULL;
    }
}
static void press_fx(bool down) {
    lv_obj_t *o = down ? primary() : pressed; if (!o) return;
    if (down) { lv_obj_set_style_transform_pivot_x(o, lv_pct(50), 0); lv_obj_set_style_transform_pivot_y(o, lv_pct(50), 0); }
    lv_obj_set_style_transform_scale(o, down ? 232 : 256, 0); pressed = down ? o : NULL;
}

// ---- Touch: tap, swipe, hold, or drag along the rim
static int64_t last_turn;
static void touch_down(int x0, int y0) {
    if (button_down || NOW() - last_turn < 300000) return;
    int r0 = sqrtf((x0 - 240) * (x0 - 240) + (y0 - 240) * (y0 - 240)); if (r0 > 222) return;   // a hand around the knob
    bool edge = r0 > 160; float a0 = atan2f(y0 - 240, x0 - 240), acc = 0; bool rimming = false; int64_t t0 = NOW();
    while (finger.on) {
        int x = finger.x, y = finger.y, dx = x - x0, dy = y - y0; float a = atan2f(y - 240, x - 240), da = a - a0;
        if (da > M_PI) da -= 2 * M_PI;
        if (da < -M_PI) da += 2 * M_PI;
        if (edge && app[cur].turn) {
            a0 = a; acc += da; float step = 12 * M_PI / 180; int r = sqrtf((x - 240) * (x - 240) + (y - 240) * (y - 240));
            if (r < 120) edge = false;
            else while (fabsf(acc) >= step) { int d = acc > 0 ? 1 : -1; acc -= d * step; if (!rimming) LOG("rim drag"); rimming = true; display_input_at = NOW(); app[cur].turn(d); }
        }
        if (!rimming && abs(dx) > 14 && abs(dx) > abs(dy) * 3 / 2 && (!edge || abs(dx) > 40)) { drag(x0, dx); while (finger.on) vTaskDelay(pdMS_TO_TICKS(5)); input_flush(); return; }
        if (!rimming && abs(dx) < 12 && abs(dy) < 12 && NOW() - t0 > 600000) { go_home(); while (finger.on) vTaskDelay(pdMS_TO_TICKS(5)); input_flush(); return; }
        lv_timer_handler(); vTaskDelay(pdMS_TO_TICKS(4));
    }
    if (!rimming && abs(finger.x - x0) < 14 && abs(finger.y - y0) < 14) { display_input_at = NOW(); bool hit = app[cur].tap(x0, y0); if (!hit) display_input_at = 0; LOG("tap %d %d %s", x0, y0, hit ? "used" : "ignored"); }
}

// ---- sleep: dim to the idle clock, then switch off; the computer's sleep switches it off too
static bool night_now(void) {
    if (!slp.night || !clock_set()) return false; int m = now_min();
    return slp.nstart <= slp.nend ? m >= slp.nstart && m < slp.nend : m >= slp.nstart || m < slp.nend;
}
static void power(int to) {
    if (to == pw) return; int from = pw; pw = to; screen_off = to == OFF; net_power_save(to == OFF);
    if (to == OFF) backlight_to(0, 250);
    else {
        if (from == OFF) { display_pause(false); app[cur].refresh(); lv_refr_now(NULL); }
        bool pc = usb_host_awake();   // at a computer the screen you left stays, only darker; standalone it becomes the idle clock
        backlight_to(to == DIMMED ? LV_MAX(cfg.bright * (pc ? .3f : .15f), 1.5f) : cfg.bright, to == DIMMED && from == AWAKE ? 400 : 120);
        if (to == DIMMED && !pc && cur != A_ALERT && cur != A_SETUP) { if (cur == A_HOME) home_mode(true); else { st.idle = true; show(A_HOME); } }
    }
    LOG("screen %s", to == AWAKE ? "awake" : to == DIMMED ? "dimmed" : "off");
}
static void sleep_tick(int64_t quiet) {
    static bool comp_was; bool comp = usb_suspended();
    if (comp != comp_was) { comp_was = comp; LOG("computer %s", comp ? "asleep" : "awake"); if (!comp) { last_input = NOW(); power(AWAKE); return; } }
    if (cur == A_ALERT || cur == A_SETUP || cur == A_BELL || finger.on || button_down) return;
    int64_t dim = slp.dim ? slp.dim * 60 * SEC : -1, off = slp.off ? slp.off * 60 * SEC : -1; int want = AWAKE;
    if (comp) want = OFF;
    else {
        if (dim > 0 && quiet > dim) want = DIMMED;
        if (night_now() && quiet > (dim > 0 ? dim : 60 * SEC)) want = slp.nmode ? OFF : DIMMED;
        if (off > 0 && quiet > off && !usb_host_awake()) want = OFF;   // at an awake computer, the computer's own sleep switches it off
        if (st.run && want == OFF) want = DIMMED;   // a running timer stays readable
    }
    if (want > pw) power(want);   // only deeper here: waking is for input, alerts and the computer
}

static void tick(void) {
    net_tick(); backlight_step(); cloud_save();
    if (web_close_request) { web_close_request = false; net_web(false); }
    if (web_request) {   // Knob Helper asked to open the settings page: turn it on and hand back its address with the code
        web_request = false;
        if (net.state == NET_ONLINE) { net_web(true); if (net.web && !console_quiet) { printf("HELPER web http://%s/#code=%s\n", net.ip, net.code); fflush(stdout); } }
        else if (!console_quiet) { printf("HELPER web offline\n"); fflush(stdout); }
    }
    if (cfg_web_pending) {   // changes from the settings page
        cfg_web_pending = false; int prof = cfg.profile; cfg = cfg_web; cfg.profile = prof; cfg.screens |= 1 << A_SET; slp = slp_web;
        if (pw == AWAKE) backlight_to(cfg.bright, 200); setenv("TZ", cfg.tz, 1); tzset(); cfg_save(); app[cur].refresh(); if (cur == A_HOME) lv_obj_invalidate(scr[A_HOME]);
    }
    if (cur == A_SETUP && !net.setup) { u_step = -1; show(A_SET); }
    if (open_request >= 0) {   // test command: jump straight to a screen
        int r = open_request; open_request = -1; st.idle = r >= 20; if (r >= 20) { cfg.face = r == 21; r = A_HOME; }
        if (r < A_ALERT || r == A_SETUP || r == A_BELL) { if (r == A_SETUP) net_setup(true); cur = r; app[r].refresh(); lv_screen_load(scr[r]); lv_refr_now(NULL); }
    }
    if (cur == A_MUSIC && (int)spotify.cover_seq != m_shown_seq) {
        bool first = m_shown_seq < 0; m_shown_seq = spotify.cover_seq; music_refresh();
        if (!first && display_prepare()) { frame_anim(MIX_SLIDE, 0, -m_dir * W, 0, 0, 260); display_commit(); } m_dir = 1;
    }
    music_visible = cur == A_MUSIC && spotify.linked;
    int64_t t = NOW(), quiet = t - last_input;
    if (st.run && timer_left() <= 0 && cur != A_ALERT && quiet > 3 * SEC && !finger.on && !button_down) {
        st.run = false; st.left_ms = st.total_ms; back_to = cur; alert_at = NOW(); power(AWAKE); show(A_ALERT); LOG("timer done");
    }
    static uint32_t app_seen; if (helper.app_seq != app_seen) {   // the app in front picks the App dial profile
        app_seen = helper.app_seq; if (cfg.profile != helper.app) { cfg.profile = helper.app; st.tool = 0; if (cur == A_DIAL) app[cur].refresh(); }
    }
    static int64_t warned; if (helper.has_evt && HELPER_ON() && clock_set()) {   // a minute before a meeting: wake and show it
        int64_t until = helper.ev_start - time(NULL);
        if (until > 0 && until <= 60 && warned != helper.ev_start && cur != A_BELL && cur != A_ALERT && cur != A_SETUP) {
            warned = helper.ev_start; st.pc_page = 0; power(AWAKE); last_input = NOW(); if (cur != A_PC) show(A_PC); LOG("meeting soon");
        }
    }
    static uint32_t rings; if (ha.ring_seq != rings) {   // doorbell: wake and show who is there
        rings = ha.ring_seq; if (cur != A_BELL) bell_back = cur; bell_at = NOW(); bell_visible = true; power(AWAKE); last_input = NOW(); show(A_BELL); LOG("doorbell shown");
    }
    if (cur == A_BELL) { if (NOW() - bell_at > 60 * SEC && quiet > 20 * SEC) bell_press(); }
    else if (cur == A_HOME && !st.idle && quiet > 15 * SEC) home_mode(true);
    else if (cur != A_HOME && !(cur == A_TIMER && st.run) && quiet > 60 * SEC && !usb_host_awake()) { st.idle = true; show(A_HOME); }   // standalone only: at a computer the screen you left stays
    sleep_tick(quiet);
    static int64_t next; if (t >= next && pw != OFF) { next = t + 200000; if (cur != A_ALERT) app[cur].refresh(); }
    if (save_at && t > save_at) { save_at = 0; cfg_save(); }
    static int64_t rep; if (t - rep > 10 * SEC) {
        rep = t; LOG("status v" VERSION " reset=%d up=%llds screen=%s pw=%d idle=%d lat_avg=%lu max=%lu n=%lu us feed_avg=%lu max=%lu us late=%lu i2c_err=%lu int=%u min=%u psram=%u", (int)esp_reset_reason(), t / SEC, app[cur].name, pw, st.idle, (unsigned long)(dstat.lat_n ? dstat.lat_sum / dstat.lat_n : 0), (unsigned long)dstat.lat_max, (unsigned long)dstat.lat_n,
            (unsigned long)(dstat.isr_n ? dstat.isr_sum / dstat.isr_n : 0), (unsigned long)dstat.isr_max, (unsigned long)dstat.late, (unsigned long)i2c_errors, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        dstat.lat_n = dstat.lat_sum = dstat.lat_max = dstat.isr_max = dstat.isr_sum = dstat.isr_n = 0;
    }
}

static void ui_task(void *arg) {
    bool prog = button_down_at_start();
    display_lvgl();
    for (int i = 0; i < SCREENS; i++) { scr[i] = lv_obj_create(NULL); lv_obj_remove_flag(scr[i], LV_OBJ_FLAG_SCROLLABLE); app[i].build(scr[i]); }
    for (int i = 0; i < SCREENS; i++) app[i].refresh();
    lv_screen_load(scr[A_HOME]); lv_refr_now(NULL); backlight_to(cfg.bright, 0); LOG("first picture at %lld ms, internal free %u, lowest %u", NOW() / 1000, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    input_start(); bool hid = usb_start(prog || FORCE_PROGRAMMING); console_start(!hid); LOG("usb %s, internal lowest %u", hid ? "computer control" : "programming mode", (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)); esp_ota_mark_app_valid_cancel_rollback(); last_input = NOW();
    bool swallow = false;   // a press that only woke the screen: ignore the rest of it
    for (;;) {
        ev_t e; uint32_t w = lv_timer_handler();
        if (input_next(&e, w > 8 ? 8 : w < 1 ? 1 : w)) {
            if (e.t == EV_TOUCH && !e.v) continue;
            if (pw == OFF) {   // the first input only wakes
                power(AWAKE); swallow = e.t == EV_DOWN || button_down; if (e.t == EV_TOUCH) { while (finger.on) vTaskDelay(pdMS_TO_TICKS(5)); }
                input_flush(); last_input = NOW(); continue;
            }
            if (pw == DIMMED) power(AWAKE);   // dimmed is readable: wake and act
            if (swallow) { if (e.t == EV_CLICK || e.t == EV_UP || e.t == EV_HOLD) swallow = false; if (e.t != EV_DOWN) continue; swallow = false; }
            display_input_at = e.at;
            if (e.t != EV_DOWN) press_fx(false);
            switch (e.t) {
            case EV_TURN: { int d = e.v; while (input_more_turns(&d)); last_turn = NOW(); if (app[cur].turn && d) app[cur].turn(d); break; }
            case EV_PTURN: if (cur == A_MUSIC) music_wind(e.v, e.x); else if (cur == A_SMART) smart_dim(e.v); else if (e.x) page(e.v > 0 ? 1 : -1); break;
            case EV_UP: if (cur == A_MUSIC) music_wind_end(); else display_input_at = 0; break;
            case EV_CLICK: app[cur].press(); break;
            case EV_HOLD: go_home(); break;
            case EV_DOWN: press_fx(true); break;
            case EV_TOUCH: display_input_at = 0; touch_down(e.x, e.y); break;
            }
            if (display_input_at) { lv_refr_now(NULL); display_input_at = 0; }
        }
        tick();
    }
}
static void start(void *arg) {
    input_i2c(); input_expander(0xFF); vTaskDelay(pdMS_TO_TICKS(20)); input_expander(0xFF & ~0x11); vTaskDelay(pdMS_TO_TICKS(20)); input_expander(0xFF); vTaskDelay(pdMS_TO_TICKS(120));
    display_start(); input_expander(0xFF & ~0x08); LOG("boot: display ready, internal free %u, lowest %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    if (xTaskCreatePinnedToCore(ui_task, "ui", 24576, NULL, 5, NULL, 1) != pdPASS) LOG("boot: no memory for the screen task"); vTaskDelete(NULL);
}
void app_main(void) {
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1); tzset();
    if (nvs_flash_init() != ESP_OK) { nvs_flash_erase(); nvs_flash_init(); }
    cfg_load(); slp_load(); if (cfg.tz[0]) { setenv("TZ", cfg.tz, 1); tzset(); }
    cfg_migrate(); net_start(); cloud_start(); ha_start(); xTaskCreatePinnedToCore(start, "start", 8192, NULL, 6, NULL, 0);   // panel interrupts on core 0, drawing on core 1
}

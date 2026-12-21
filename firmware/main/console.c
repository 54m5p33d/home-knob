#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "knob.h"
volatile bool shot_request; volatile bool console_quiet; volatile int open_request = -1; static volatile bool prog_request;
static void fake_touch(int x0, int y0, int x1, int y1, int ms) {
    finger_simulated = true; finger.x = x0; finger.y = y0; finger.on = true; input_push((ev_t){EV_TOUCH, 1, x0, y0});
    int n = ms / 10; for (int i = 1; i <= n; i++) { vTaskDelay(pdMS_TO_TICKS(10)); finger.x = x0 + (x1 - x0) * i / n; finger.y = y0 + (y1 - y0) * i / n; finger.on = true; }
    finger.on = false; input_push((ev_t){EV_TOUCH, 0, x1, y1}); finger_simulated = false;
}
static void helper_line(const char *s);
static void selftest(void);
static void run(char *s) {
    int a = 0, b = 0, c = 0, d = 0, e = 0; char tz[48];
    if (sscanf(s, "time %d %47s", &a, tz) == 2) { setenv("TZ", tz, 1); tzset(); struct timeval v = {.tv_sec = a}; settimeofday(&v, NULL); LOG("time set"); }
    else if (sscanf(s, "turn %d", &a) == 1) input_push((ev_t){EV_TURN, a});
    else if (sscanf(s, "pturn %d", &a) == 1) {   // press, turn a clicks, release
        input_push((ev_t){EV_DOWN}); for (int i = 0; i < abs(a) && i < 20; i++) { vTaskDelay(pdMS_TO_TICKS(60)); input_push((ev_t){EV_PTURN, a > 0 ? 1 : -1, i == 0}); }
        vTaskDelay(pdMS_TO_TICKS(60)); input_push((ev_t){EV_UP});
    }
    else if (sscanf(s, "solo %d", &a) == 1) solo_until = esp_timer_get_time() + a * 1000000LL;
    else if (!strcmp(s, "click")) input_push((ev_t){EV_CLICK});
    else if (!strcmp(s, "hold")) input_push((ev_t){EV_HOLD});
    else if (!strcmp(s, "web open")) web_request = true;   // from Knob Helper
    else if (!strcmp(s, "ha")) ha_debug();
    else if (!strcmp(s, "cover")) cover_debug();
    else if (!strcmp(s, "selftest")) selftest();
    else if (!strcmp(s, "web close")) web_close_request = true;
    else if (!strcmp(s, "ring")) ha_ring_test();   // tests: a doorbell press
    else if (!strncmp(s, "helper ", 7) || !strncmp(s, "clock ", 6) || !strncmp(s, "stat ", 5) || !strncmp(s, "evt ", 4) || !strncmp(s, "app ", 4)) helper_line(s);
    else if (sscanf(s, "sleep %d %d %d %d", &a, &b, &c, &d) == 4) {   // tests: dim, off (minutes), night on/off, night mode 0 dim / 1 off
        cfg_web = cfg; slp_web = slp; slp_web.dim = a; slp_web.off = b; slp_web.night = c; slp_web.nmode = d; cfg_web_pending = true; }
    else if (sscanf(s, "standalone %d", &a) == 1) usb_test_standalone = a;   // tests: behave as if on a charger
    else if (sscanf(s, "drag %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) fake_touch(a, b, c, d, e);
    else if (sscanf(s, "tap %d %d", &a, &b) == 2) fake_touch(a, b, a, b, 60);
    else if (!strcmp(s, "shot")) shot_request = true;
    else if (sscanf(s, "open %d", &a) == 1) open_request = a;
    else if (!strcmp(s, "prog")) prog_request = true;
    else if (sscanf(s, "key %d %d", &a, &b) == 2) usb_key(a, b);
    else if (sscanf(s, "media %d", &a) == 1) usb_media(a);
}
static int out(const uint8_t *b, size_t n);
static void shot(void) {
    static uint16_t *pic; if (!pic) pic = heap_caps_malloc(W * H * 2, MALLOC_CAP_SPIRAM);
    if (!pic) return;
    for (int y = 0; y < H; y++) display_read_line(y, pic + y * W);   // freeze first, then send
    console_quiet = true; esp_log_level_set("*", ESP_LOG_NONE); printf("SHOT\n"); fflush(stdout); vTaskDelay(pdMS_TO_TICKS(20));
    for (int y = 0; y < H; y++) { if (out((uint8_t *)(pic + y * W), W * 2) < W * 2) break; }
    console_quiet = false; esp_log_level_set("*", ESP_LOG_WARN);
}
static char line[96]; static int len;
helper_t helper; volatile bool web_request, web_close_request;
static void selftest(void) {   // one line for tools/smoke.py: what must be true after every flash
    static const char *const tasks[] = {"ui", "input", "cloud", "cover", "ha", "hid"}; char missing[64] = "";
    for (int i = 0; i < 6; i++) if (!xTaskGetHandle(tasks[i])) { if (*missing) strlcat(missing, ",", sizeof missing); strlcat(missing, tasks[i], sizeof missing); }
    printf("SELFTEST version=%s reset=%s missing_tasks=%s wifi=%d weather=%d spotify_linked=%d playing=%d cover=%d ha_set=%d ha=%d ha_live=%d web=%d int_free=%u int_min=%u sockets=%d/%d late=%lu i2c_err=%lu helper=%d\n",
        knob_version, reset_text(), *missing ? missing : "none", net.state == NET_ONLINE, weather.valid, spotify.linked, spotify.active, spotify.cover_ok, ha.configured, ha.connected, !ha.n || ha.it[0].known, net.web,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), sockets_used(), CONFIG_LWIP_MAX_SOCKETS,
        (unsigned long)dstat.late, (unsigned long)i2c_errors, HELPER_ON());
    fflush(stdout);
}
static void helper_line(const char *s) {   // from Knob Helper on the Mac
    int a, b, c, j, n = 0; long long st, en; helper.seen = esp_timer_get_time();
    if (sscanf(s, "clock %lld", &st) == 1 && st > 1700000000) { struct timeval v = {.tv_sec = st}; settimeofday(&v, NULL); }
    else if (sscanf(s, "stat %d %d %d", &a, &b, &c) == 3) {   // cpu %, memory %, battery % (-1: none), then download and upload in kbit/s
        int d = 0, u = 0; sscanf(s, "stat %*d %*d %*d %d %d", &d, &u); helper.cpu = a; helper.mem = b; helper.bat = c; helper.down = d; helper.up = u;
        int v[4] = {a, b, c, d}; for (int k = 0; k < 4; k++) { memmove(helper.hist[k], helper.hist[k] + 1, (HIST - 1) * sizeof(int32_t)); helper.hist[k][HIST - 1] = v[k]; }
        if (helper.hn < HIST) helper.hn++; helper.stat_seq++;
    }
    else if (!strcmp(s, "evt none")) { helper.has_evt = false; helper.evt_seq++; }
    else if (sscanf(s, "evt %lld %lld %d %n", &st, &en, &j, &n) == 3 && n) { helper.ev_start = st; helper.ev_end = en; helper.join = j; strlcpy(helper.title, s + n, sizeof helper.title); helper.has_evt = true; helper.evt_seq++; }
    else if (sscanf(s, "app %d", &a) == 1 && a >= 0 && a < 4) { helper.app = a; helper.app_seq++; }
}
void console_feed(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) { char ch = b[i]; if (ch == '\n') { line[len] = 0; len = 0; run(line); } else if (len < 95 && ch != '\r') line[len++] = ch; }
}
static bool jtag;
static int out(const uint8_t *b, size_t n) { if (!jtag) return usb_console_write(b, n); size_t d = 0; while (d < n) { int k = usb_serial_jtag_write_bytes(b + d, n - d, pdMS_TO_TICKS(200)); if (k <= 0) return d; d += k; } return d; }
static void task(void *arg) {
    uint8_t ch;
    for (;;) {
        if (shot_request) { shot_request = false; shot(); }
        if (prog_request) usb_programming_restart();
        if (jtag) { if (usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(20)) == 1) console_feed(&ch, 1); }
        else vTaskDelay(pdMS_TO_TICKS(20));
    }
}
void console_start(bool usb_serial_jtag) {
    jtag = usb_serial_jtag;
    if (jtag) { usb_serial_jtag_driver_config_t c = {.rx_buffer_size = 512, .tx_buffer_size = 4096}; usb_serial_jtag_driver_install(&c); usb_serial_jtag_vfs_use_driver(); }
    xTaskCreatePinnedToCore(task, "console", 4096, NULL, 2, NULL, 0);
}

#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "esp_timer.h"
#define W 480
#define H 480
extern volatile bool console_quiet;   // true while a screenshot streams, so log lines cannot break it
#define LOG(...) do { if (!console_quiet) { printf("KNOB "); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Settings: changed on the knob (UI task) or on the web page (copied in by the UI task).
typedef struct { int bright, face, os, profile, screens; float lat, lon; char tz[56], tzname[40], place[40]; } cfg_t;
extern cfg_t cfg, cfg_web;
// Sleep: minutes to dim and to switch off (0 = never), night hours in minutes of the day, night mode 0 dim / 1 off. Kept apart from cfg so old settings stay valid.
typedef struct { int dim, off, night, nstart, nend, nmode; } sleep_cfg_t;
extern sleep_cfg_t slp, slp_web;
extern volatile bool cfg_web_pending;
extern const char *const app_names[];
#define APP_COUNT 7
extern const char *const knob_version;

// net.c: Wi-Fi, setup network, internet time, settings page, weather, updates over Wi-Fi
typedef enum { NET_OFF, NET_CONNECTING, NET_ONLINE, NET_FAILED } net_state_t;
typedef struct { net_state_t state; bool setup, setup_joined, web; int lockouts; char ssid[33], ip[16], setup_pass[9], code[7]; int rssi; } net_info_t;
typedef struct {
    bool valid, day; int temp, feels, hi, lo, code, wind, wind_dir, gust, uv; int64_t at;
    int hours, h_hour[13], h_temp[13], h_rain[13], h_code[13], h_mm10[13]; bool h_day[13];                  // this hour and the next 12
    int days, d_wday[4], d_hi[4], d_lo[4], d_code[4], d_rain[4], d_mm10[4], d_uv[4], d_rise[4], d_set[4];   // today and 3 more; sun times in minutes
    int quarters, q_min[8], q_mm100[8];                                                                      // the next 2 hours in 15-minute steps
} weather_t;
extern net_info_t net;
extern weather_t weather;
void net_start(void);
void net_setup(bool on);          // temporary network + QR code, for entering Wi-Fi details on a phone
void net_web(bool on);            // settings page on the home network, protected by a code
void net_tick(void);              // from the UI task: timeouts
void net_power_save(bool on);
float chip_temp(void);           // °C
int sockets_used(void);
const char *reset_text(void);     // Wi-Fi power saving only while the screen is off
const char *weather_text(int code);
const lv_image_dsc_t *weather_icon(int code, bool day);

// cloud.c: one HTTPS (or HTTP) request on a kept-alive connection; the body goes into r->buf
typedef struct { void *h; char host[48]; } http_conn_t;
typedef struct { char *buf; int len, cap, status, retry_after; } http_resp_t;
void http_close(http_conn_t *c);
bool http_request(http_conn_t *c, const char *method, const char *url, const char *token, const char *body, const char *ctype, http_resp_t *r);

// ha.c: Home Assistant. Live state over its websocket API, commands, and doorbell pictures.
#define HA_MAX 8
typedef enum { HA_LIGHT, HA_SWITCH, HA_SCENE, HA_SCRIPT } ha_kind_t;
typedef struct { char id[64], name[40]; ha_kind_t kind; bool on, dimmable, avail, known; int bright; } ha_item_t;
typedef struct {
    bool configured, connected; int n; ha_item_t it[HA_MAX]; char status[64], bell_name[40];
    bool bell_set, cam_set; uint32_t ring_seq, photo_seq; const lv_image_dsc_t *photo;
} ha_t;
extern ha_t ha;
extern volatile bool bell_visible;
void ha_start(void);
void ha_toggle(int i);
void ha_dim(int i, int pct);
void ha_ring_test(void);
void ha_debug(void);   // tests: behave as if the doorbell was pressed
// for the settings page
void ha_describe(void *cjson_object);
bool ha_setup(const char *url, const char *token, char *err, size_t n);
void ha_pick(const char *const *ids, int n, const char *bell, const char *cam);
int ha_entities(char *out, int cap, char *err, size_t n);   // lines "entity_id|name"

// cloud.c: weather and Spotify, fetched by one background task
typedef enum { SP_PLAY, SP_PAUSE, SP_NEXT, SP_PREV, SP_VOLUME, SP_RESTART, SP_RESUME } sp_cmd_t;
typedef struct {
    bool linked, active, playing, cover_ok, has_volume; int progress_ms, duration_ms, volume; int64_t at, starting;
    char title[96], artist[96], device[48], problem[64], resume[48];   // resume: the device a press would start
    const lv_image_dsc_t *cover; uint32_t cover_seq, accent;
} spotify_t;
extern spotify_t spotify;
extern volatile bool music_visible, screen_off;
bool spotify_neighbour(int dir, char *title, char *artist, size_t n);   // show the next/previous song at once if its cover is ready
void cloud_start(void);
void cloud_weather_now(void);
void cloud_save(void);
void cover_debug(void);   // UI task: store a renewed Spotify sign-in
void spotify_cmd(sp_cmd_t c, int value);
// sign-in, used by the settings page
bool spotify_begin(const char *client_id, char *auth_url, size_t n);
bool spotify_finish(const char *returned_url, char *err, size_t n);
void spotify_forget(void);
int spotify_days_left(void);
const char *spotify_client(void);

// display.c: two full pictures; the panel's line feeder mixes them during transitions.
typedef enum { MIX_NONE, MIX_SLIDE, MIX_IRIS_IN, MIX_IRIS_OUT } mix_t;
void display_start(void);            // expander and I2C must be up
void display_lvgl(void);
void display_backlight(float pct);   // 0..100, perceptual
void display_pause(bool off);        // screen off: the feeder sends black and stops reading memory
void display_rubber(int p);          // the visible picture pushed sideways by p, black behind it
bool display_prepare(void);          // draw pending changes into the hidden picture; false if nothing changed
void display_mix(mix_t m, int p, int cx, int cy);   // waits for the next frame
void display_commit(void);           // hidden picture becomes the visible one
void display_cancel(void);           // keep the visible picture, resynchronise the hidden one
void display_read_line(int y, uint16_t *out);
typedef struct { uint32_t frames, lat_n, lat_sum, lat_max, isr_max, isr_sum, isr_n, late; } display_stats_t;
extern volatile display_stats_t dstat;
extern int64_t display_input_at;     // set before refreshing, to measure input-to-picture time

// input.c
typedef enum { EV_TURN, EV_PTURN, EV_CLICK, EV_HOLD, EV_TOUCH, EV_DOWN, EV_UP } ev_type_t;   // EV_PTURN: x=1 on the first click of a press; EV_UP: released after turning
typedef struct { ev_type_t t; int16_t v, x, y; int64_t at; } ev_t;
typedef struct { volatile bool on; volatile int x, y; } touch_t;
extern touch_t finger;
extern volatile bool finger_simulated;
extern volatile int64_t solo_until;   // tests: ignore the real knob and screen until then
extern volatile bool button_down;
extern volatile int64_t button_at, last_input;
extern volatile uint32_t i2c_errors;
void input_i2c(void);
void input_expander(uint8_t v);
void input_start(void);
bool button_down_at_start(void);   // held while plugging in: stay in programming mode
bool input_next(ev_t *e, int wait_ms);
void input_push(ev_t e);
void input_flush(void);
bool input_more_turns(int *d);   // add turns already waiting, so a fast spin draws once

// The Mac helper (Knob Helper), over the USB serial port: next meeting, stats, the app in front
#define HIST 60   // two minutes of stats, one sample every 2 s
typedef struct { volatile int64_t seen; int cpu, mem, bat, down, up; int32_t hist[4][HIST]; int hn; uint32_t stat_seq; bool has_evt, join; int64_t ev_start, ev_end; char title[84]; int app; uint32_t app_seq, evt_seq; } helper_t;
extern helper_t helper;
#define HELPER_ON() (helper.seen && esp_timer_get_time() - helper.seen < 15000000)

// console.c: time setting, simulated input and screenshots over USB
void console_start(bool usb_serial_jtag);
extern volatile int open_request;
extern volatile bool web_request, web_close_request;   // Knob Helper / tests: open or close the settings page   // tests: open a screen directly (Home=5, clock=6, round clock=7)
void console_feed(const uint8_t *b, size_t n);

// usb.c: computer control
bool usb_start(bool force_programming);   // false: programming mode, chip's own USB port kept
bool usb_active(void);
bool usb_suspended(void);
bool usb_host_awake(void);
extern volatile bool usb_test_standalone;                 // plugged into a computer that is awake (not just a charger)                  // the computer is asleep
void usb_key(uint8_t mod, uint8_t key);    // HID keyboard usage, modifier bits
void usb_media(uint16_t usage);            // consumer control usage
void usb_scroll(int n);
void usb_pan(int n);
int usb_console_write(const uint8_t *b, size_t n);
void usb_programming_restart(void);
extern volatile bool shot_request;

#include <string.h>
#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "knob.h"
#include "st7701_init.h"

typedef struct { const uint16_t *a, *b; mix_t m; int p, cx, cy; } scene_t;
static DRAM_ATTR portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR scene_t now, next;
static DRAM_ATTR volatile bool pending, paused;
static SemaphoreHandle_t latched;
static esp_lcd_panel_handle_t panel;
static lv_display_t *disp;
static uint16_t *hidden;
static bool defer;
volatile display_stats_t dstat;
int64_t display_input_at;

static inline IRAM_ATTR int isqrt32(uint32_t v) {
    uint32_t r = 0, b = 1u << 18;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return r;
}
static inline IRAM_ATTR void px(uint16_t *d, const uint16_t *s, int x0, int x1) { if (x1 > x0) memcpy(d + x0, s + x0, (x1 - x0) * 2); }

static IRAM_ATTR void compose(const scene_t *s, int y, uint16_t *d) {
    const uint16_t *a = s->a + y * W, *b = s->b ? s->b + y * W : a;
    if (s->m == MIX_SLIDE) {
        int p = s->p & ~1;
        if (!s->b) {   // only one picture: black where it has moved away
            if (p < 0) { int k = -p; if (k > W) k = W; memcpy(d, a + k, (W - k) * 2); memset(d + W - k, 0, k * 2); }
            else { if (p > W) p = W; memset(d, 0, p * 2); memcpy(d + p, a, (W - p) * 2); }
        } else if (p < 0) { int k = -p; if (k > W) k = W; memcpy(d, a + k, (W - k) * 2); memcpy(d + W - k, b, k * 2); }
        else { if (p > W) p = W; memcpy(d, b + W - p, p * 2); memcpy(d + p, a, (W - p) * 2); }
    } else if (s->m == MIX_IRIS_IN || s->m == MIX_IRIS_OUT) {
        const uint16_t *in = s->m == MIX_IRIS_IN ? b : a, *out = s->m == MIX_IRIS_IN ? a : b;
        int dy = y - s->cy, q = s->p * s->p - dy * dy;
        if (q <= 0) { memcpy(d, out, W * 2); return; }
        int h = isqrt32(q), x0 = (s->cx - h) & ~1, x1 = (s->cx + h) & ~1;
        if (x0 < 0) x0 = 0;
        if (x1 > W) x1 = W;
        if (x1 <= x0) { memcpy(d, out, W * 2); return; }
        px(d, out, 0, x0); px(d, in, x0, x1); px(d, out, x1, W);
    } else memcpy(d, a, W * 2);
}

static IRAM_ATTR bool feed(esp_lcd_panel_handle_t p, void *buf, int pos, int len, void *u) {
    BaseType_t hp = pdFALSE; uint32_t c0 = esp_cpu_get_cycle_count();
    if (pos == 0) {
        portENTER_CRITICAL_ISR(&lock);
        bool n = pending; if (n) { now = next; pending = false; }
        portEXIT_CRITICAL_ISR(&lock);
        dstat.frames++;
        if (n) xSemaphoreGiveFromISR(latched, &hp);
    }
    int y = pos / W, rows = len / (W * 2);
    if (paused) memset(buf, 0, len);
    else if (now.m == MIX_NONE) memcpy(buf, now.a + pos, len);
    else for (int i = 0; i < rows; i++) compose(&now, y + i, (uint16_t *)buf + i * W);
    uint32_t c = esp_cpu_get_cycle_count() - c0;
    dstat.isr_n++; dstat.isr_sum += c / 240; if (c / 240 > dstat.isr_max) dstat.isr_max = c / 240;
    return hp;
}

static void show(scene_t s) {
    // Wait until the previous scene was picked up, so none is silently dropped.
    xSemaphoreTake(latched, 0);
    portENTER_CRITICAL(&lock); next = s; pending = true; portEXIT_CRITICAL(&lock);
    if (!xSemaphoreTake(latched, pdMS_TO_TICKS(100))) dstat.late++;
}

static void spi9(bool data, uint8_t v) {
    uint16_t w = (data ? 0x100 : 0) | v;
    for (int i = 8; i >= 0; i--) { gpio_set_level(1, (w >> i) & 1); esp_rom_delay_us(1); gpio_set_level(2, 1); esp_rom_delay_us(1); gpio_set_level(2, 0); }
}
static void st_cmd(uint8_t c, const uint8_t *d, int n) {
    gpio_set_level(16, 0); spi9(false, c); for (int i = 0; i < n; i++) spi9(true, d[i]);
    gpio_set_level(16, 1); esp_rom_delay_us(2);
}

void display_start(void) {
    gpio_config_t g = {.pin_bit_mask = (1ULL << 1) | (1ULL << 2) | (1ULL << 16), .mode = GPIO_MODE_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&g)); gpio_set_level(16, 1); gpio_set_level(2, 0);
    for (int i = 0; i < sizeof st7701_init / sizeof *st7701_init; i++) {
        st_cmd(st7701_init[i].cmd, st7701_init[i].d, st7701_init[i].len);
        if (st7701_init[i].delay_ms) vTaskDelay(pdMS_TO_TICKS(st7701_init[i].delay_ms));
    }
    uint8_t mad = 0; st_cmd(0x36, &mad, 1);
    uint16_t *f0 = heap_caps_aligned_calloc(64, 1, W * H * 2, MALLOC_CAP_SPIRAM), *f1 = heap_caps_aligned_calloc(64, 1, W * H * 2, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(f0 && f1 ? ESP_OK : ESP_ERR_NO_MEM);
    now.a = f0; hidden = f1; latched = xSemaphoreCreateBinary();
    esp_lcd_rgb_panel_config_t c = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {.pclk_hz = 16000000, .h_res = W, .v_res = H, .hsync_pulse_width = 4, .hsync_back_porch = 20, .hsync_front_porch = 10,
            .vsync_pulse_width = 4, .vsync_back_porch = 20, .vsync_front_porch = 10},
        .data_width = 16, .bits_per_pixel = 16, .num_fbs = 0, .bounce_buffer_size_px = W * 20, .dma_burst_size = 64,
        .hsync_gpio_num = 15, .vsync_gpio_num = 7, .de_gpio_num = 40, .pclk_gpio_num = 41, .disp_gpio_num = -1,
        .data_gpio_nums = {5, 45, 48, 47, 21, 14, 13, 12, 11, 10, 9, 46, 3, 8, 18, 17}, .flags.no_fb = true};
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&c, &panel));
    esp_lcd_rgb_panel_event_callbacks_t cb = {.on_bounce_empty = feed};
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &cb, NULL));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel)); ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_12_BIT, .timer_num = LEDC_TIMER_0, .freq_hz = 19500, .clk_cfg = LEDC_AUTO_CLK};
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t l = {.gpio_num = 6, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 0};
    ESP_ERROR_CHECK(ledc_channel_config(&l));
}

void display_pause(bool off) { paused = off; }
void display_backlight(float pct) {
    float f = pct / 100.0f; int d = pct <= 0 ? 0 : 40 + (int)(4055 * f * f);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, d); ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static lv_area_t drawn;   // what LVGL changed while preparing a transition
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *p) {
    if (defer) { if (drawn.x2 < drawn.x1) drawn = *a; else { drawn.x1 = LV_MIN(drawn.x1, a->x1); drawn.y1 = LV_MIN(drawn.y1, a->y1); drawn.x2 = LV_MAX(drawn.x2, a->x2); drawn.y2 = LV_MAX(drawn.y2, a->y2); } }
    if (lv_display_flush_is_last(d)) {
        hidden = (uint16_t *)p;
        if (!defer) {
            const uint16_t *old = now.a; show((scene_t){.a = hidden}); hidden = (uint16_t *)old;
            if (display_input_at) { uint32_t l = esp_timer_get_time() - display_input_at; display_input_at = 0; dstat.lat_n++; dstat.lat_sum += l; if (l > dstat.lat_max) dstat.lat_max = l; }
        }
    }
    lv_display_flush_ready(d);
}
static uint32_t ms(void) { return esp_timer_get_time() / 1000; }
void display_lvgl(void) {
    lv_init(); lv_tick_set_cb(ms); disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565); lv_display_set_flush_cb(disp, flush);
    // LVGL draws into the first buffer first, so that must be the hidden one.
    lv_display_set_buffers(disp, hidden, (void *)now.a, W * H * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
}

static const uint16_t *mix_a; static uint16_t *mix_b;
bool display_prepare(void) {
    mix_a = now.a; uint16_t *before = hidden; hidden = NULL; drawn = (lv_area_t){0, 0, -1, -1}; defer = true; lv_refr_now(disp); defer = false;
    mix_b = hidden; if (!hidden) hidden = before;
    return mix_b != NULL;
}
void display_mix(mix_t m, int p, int cx, int cy) { show((scene_t){.a = mix_a, .b = mix_b, .m = m, .p = p, .cx = cx, .cy = cy}); }
void display_commit(void) {
    show((scene_t){.a = mix_b}); hidden = (uint16_t *)mix_a;
    if (display_input_at) display_input_at = 0;
}
void display_cancel(void) {   // LVGL believes mix_b is on screen: make that true by copying back only what it changed
    show((scene_t){.a = mix_a});
    if (drawn.x2 >= drawn.x1) for (int y = LV_MAX(0, drawn.y1); y <= LV_MIN(H - 1, drawn.y2); y++) memcpy(mix_b + y * W + drawn.x1, mix_a + y * W + drawn.x1, (drawn.x2 - drawn.x1 + 1) * 2);
    show((scene_t){.a = mix_b}); hidden = (uint16_t *)mix_a;
}
void display_rubber(int p) { scene_t s; portENTER_CRITICAL(&lock); s = now; portEXIT_CRITICAL(&lock); show((scene_t){.a = s.a, .m = p ? MIX_SLIDE : MIX_NONE, .p = p}); }
void display_read_line(int y, uint16_t *out) { scene_t s; portENTER_CRITICAL(&lock); s = now; portEXIT_CRITICAL(&lock); compose(&s, y, out); }

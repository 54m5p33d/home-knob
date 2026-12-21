#include <stdlib.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "driver/i2c_master.h"
#include "driver/pulse_cnt.h"
#include "knob.h"

#define BTN (1 << 5)
static i2c_master_dev_handle_t expander, touch;
static pcnt_unit_handle_t pcnt;
static QueueHandle_t q;
touch_t finger; volatile bool finger_simulated; volatile int64_t solo_until;
volatile bool button_down; volatile int64_t button_at, last_input; volatile uint32_t i2c_errors;

void input_expander(uint8_t v) { ESP_ERROR_CHECK(i2c_master_transmit(expander, &v, 1, 20)); }
void input_i2c(void) {
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t b = {.i2c_port = -1, .sda_io_num = 38, .scl_io_num = 39, .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    ESP_ERROR_CHECK(i2c_new_master_bus(&b, &bus));
    i2c_device_config_t d = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x21, .scl_speed_hz = 100000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &d, &expander)); d.device_address = 0x15; d.scl_speed_hz = 400000;   // touch: fast reads
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &d, &touch));
    q = xQueueCreate(32, sizeof(ev_t));
}
void input_push(ev_t e) { e.at = last_input = esp_timer_get_time(); xQueueSend(q, &e, 0); }
bool input_next(ev_t *e, int wait) { return xQueueReceive(q, e, pdMS_TO_TICKS(wait)) == pdTRUE; }
void input_flush(void) { xQueueReset(q); }
bool input_more_turns(int *d) { ev_t e; if (xQueuePeek(q, &e, 0) == pdTRUE && e.t == EV_TURN) { xQueueReceive(q, &e, 0); *d += e.v; return true; } return false; }

static void task(void *arg) {
    int det = 0, same = 0, tick = 0, press_det = 0; bool last = false, turned = false, held = false; int64_t seen = 0;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(5)); int64_t t = esp_timer_get_time();
        int c; pcnt_unit_get_count(pcnt, &c); c = -c;
        if (t < solo_until) { det = c / 2; continue; }
        // Two counts per click, with one count of slack so a resting knob cannot flicker between values.
        int d = 0; while (c - det * 2 >= 2) { det++; d++; } while (c - det * 2 <= -2) { det--; d--; }
        if (d) {
            if (button_down) { if (!held) { input_push((ev_t){EV_PTURN, d, !turned}); turned = true; } }   // press and turn: every click, first one marked
            else input_push((ev_t){EV_TURN, d});
        }
        uint8_t v;
        if (i2c_master_receive(expander, &v, 1, 10) == ESP_OK) {
            bool dn = !(v & BTN); same = dn == last ? same + 1 : 0; last = dn;
            if (same == 1 && dn != button_down) {
                button_down = dn; last_input = t;
                if (dn) { button_at = t; turned = held = false; press_det = det; input_push((ev_t){EV_DOWN}); }
                else if (!turned && !held) input_push((ev_t){EV_CLICK});
                else input_push((ev_t){EV_UP});
            }
        } else i2c_errors++;
        if (button_down && !held && !turned && t - button_at > 600000) { held = true; input_push((ev_t){EV_HOLD}); }
        (void)tick; (void)press_det; if (finger_simulated) continue;
        uint8_t reg = 2, b[5];
        if (i2c_master_transmit_receive(touch, &reg, 1, b, 5, 10) == ESP_OK) {
            int n = b[0] & 15;
            if (n > 0 && n < 3) {
                int x = (b[1] & 15) << 8 | b[2], y = (b[3] & 15) << 8 | b[4]; seen = t;
                if (x < W && y < H) { finger.x = x; finger.y = y; last_input = t; if (!finger.on) { finger.on = true; input_push((ev_t){EV_TOUCH, 1, x, y}); } }
            } else if (finger.on) { finger.on = false; input_push((ev_t){EV_TOUCH, 0, finger.x, finger.y}); }
        } else { i2c_errors++; if (finger.on && t - seen > 30000) { finger.on = false; input_push((ev_t){EV_TOUCH, 0, finger.x, finger.y}); } }
    }
}
bool button_down_at_start(void) { uint8_t v = 0xFF; for (int i = 0; i < 3; i++) if (i2c_master_receive(expander, &v, 1, 20) == ESP_OK) break; return !(v & BTN); }
void input_start(void) {
    pcnt_unit_config_t u = {.high_limit = 30000, .low_limit = -30000, .flags.accum_count = true}; ESP_ERROR_CHECK(pcnt_new_unit(&u, &pcnt));
    pcnt_glitch_filter_config_t f = {.max_glitch_ns = 10000}; ESP_ERROR_CHECK(pcnt_unit_set_glitch_filter(pcnt, &f));
    pcnt_unit_add_watch_point(pcnt, 30000); pcnt_unit_add_watch_point(pcnt, -30000);   // needed for accumulation
    pcnt_channel_handle_t a, b; pcnt_chan_config_t ca = {.edge_gpio_num = 42, .level_gpio_num = 4}, cb = {.edge_gpio_num = 4, .level_gpio_num = 42};
    ESP_ERROR_CHECK(pcnt_new_channel(pcnt, &ca, &a)); ESP_ERROR_CHECK(pcnt_new_channel(pcnt, &cb, &b));
    pcnt_channel_set_edge_action(a, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(a, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(b, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(b, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    ESP_ERROR_CHECK(pcnt_unit_enable(pcnt)); ESP_ERROR_CHECK(pcnt_unit_clear_count(pcnt)); ESP_ERROR_CHECK(pcnt_unit_start(pcnt));
    xTaskCreatePinnedToCore(task, "input", 4096, NULL, 8, NULL, 1);
}

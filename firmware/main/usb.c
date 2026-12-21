// Computer control over USB: keyboard shortcuts, media keys and scrolling (HID),
// plus a serial channel for the test tools. Programming mode keeps the chip's own USB port instead.
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#include "class/hid/hid_device.h"
#include "knob.h"

enum { ITF_CDC = 0, ITF_CDC_DATA, ITF_HID, ITF_COUNT };
enum { RID_KEY = 1, RID_MEDIA, RID_MOUSE };
static const uint8_t report_desc[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(RID_KEY)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(RID_MEDIA)),
    TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(RID_MOUSE)),
};
#define CFG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN)
static const uint8_t config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CFG_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(ITF_CDC, 4, 0x81, 8, 0x02, 0x82, 64),
    TUD_HID_DESCRIPTOR(ITF_HID, 5, HID_ITF_PROTOCOL_NONE, sizeof(report_desc), 0x83, 16, 5),
};
static const char *strings[] = {(const char[]){0x09, 0x04}, "DIY", "Desk knob", "0001", "Desk knob console", "Desk knob controls"};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t i) { return report_desc; }
uint16_t tud_hid_get_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t *b, uint16_t n) { return 0; }
void tud_hid_set_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t const *b, uint16_t n) {}

typedef struct { uint8_t kind, mod; uint16_t code; int8_t n; } act_t;   // kind: 1 key, 2 media, 3 scroll, 4 pan
static QueueHandle_t q;
static RTC_NOINIT_ATTR uint32_t boot_mode;
static bool hid_on;
bool usb_active(void) { return hid_on; }
volatile bool usb_test_standalone;
bool usb_host_awake(void) { return !usb_test_standalone && hid_on && tud_mounted() && !tud_suspended(); }
bool usb_suspended(void) { return hid_on && tud_mounted() && tud_suspended(); }

static bool wait_ready(void) { for (int i = 0; i < 40; i++) { if (tud_mounted() && tud_hid_ready()) return true; vTaskDelay(1); } return false; }
static void task(void *arg) {
    act_t a;
    for (;;) {
        if (!xQueueReceive(q, &a, portMAX_DELAY)) continue;
        if (tud_suspended()) tud_remote_wakeup();
        if (!wait_ready()) continue;
        if (a.kind == 1) { uint8_t k[6] = {a.code}; tud_hid_keyboard_report(RID_KEY, a.mod, a.code ? k : NULL); if (wait_ready()) tud_hid_keyboard_report(RID_KEY, 0, NULL); }
        else if (a.kind == 2) { uint16_t u = a.code; tud_hid_report(RID_MEDIA, &u, 2); if (wait_ready()) { u = 0; tud_hid_report(RID_MEDIA, &u, 2); } }
        else if (a.kind == 3) tud_hid_mouse_report(RID_MOUSE, 0, 0, 0, a.n, 0);
        else if (a.kind == 4) tud_hid_mouse_report(RID_MOUSE, 0, 0, 0, 0, a.n);
    }
}
static void send(act_t a) { if (hid_on) xQueueSend(q, &a, 0); }
void usb_key(uint8_t mod, uint8_t key) { send((act_t){1, mod, key}); }
void usb_media(uint16_t usage) { send((act_t){2, 0, usage}); }
void usb_scroll(int n) { send((act_t){3, 0, 0, (int8_t)n}); }
void usb_pan(int n) { send((act_t){4, 0, 0, (int8_t)n}); }

static void rx(int itf, cdcacm_event_t *e) {
    static uint8_t b[256]; size_t n = 0;
    if (tinyusb_cdcacm_read(itf, b, sizeof b, &n) == ESP_OK) console_feed(b, n);
}
int usb_console_write(const uint8_t *b, size_t n) {
    size_t done = 0; int idle = 0;
    while (done < n && idle < 200) {
        size_t k = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, b + done, n - done);
        if (k) { done += k; idle = 0; } else { tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(20)); idle++; }
    }
    tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, pdMS_TO_TICKS(50));
    return done;
}
void usb_programming_restart(void) { boot_mode = 0x50524F47; LOG("restarting in programming mode"); vTaskDelay(pdMS_TO_TICKS(100)); if (hid_on) tinyusb_driver_uninstall(); esp_restart(); }

bool usb_start(bool force_programming) {
    bool prog = force_programming || boot_mode == 0x50524F47; boot_mode = 0;
    if (prog) { LOG("programming mode: the chip's own USB port stays on"); return false; }
    tinyusb_config_t c = {.string_descriptor = strings, .string_descriptor_count = sizeof strings / sizeof *strings, .external_phy = false, .configuration_descriptor = config_desc};
    if (tinyusb_driver_install(&c) != ESP_OK) return false;
    tinyusb_config_cdcacm_t a = {.usb_dev = TINYUSB_USBDEV_0, .cdc_port = TINYUSB_CDC_ACM_0, .callback_rx = rx};
    tusb_cdc_acm_init(&a); esp_tusb_init_console(TINYUSB_CDC_ACM_0);
    q = xQueueCreate(32, sizeof(act_t)); xTaskCreatePinnedToCore(task, "hid", 3072, NULL, 7, NULL, 0); hid_on = true;
    return true;
}

/* SPDX-License-Identifier: Apache-2.0 */
/* Render each screen of the UI to a PNG, driving it with simulated touches.
 * Usage: ui_preview <out-dir> [accent]
 * The accent is a preset name (Copper, Amber, Teal, ...), Copper if left out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fake.h"
#include "lvgl.h"
#include "ui.h"

#define W 800
#define H 480
#define SCHED_FIELD_X 105
#define SCHED_FIELD_Y 193

static uint16_t s_fb[W * H];
static uint32_t s_ms;
static struct { int x, y; bool down; } s_touch;
static const char *s_out = ".";

/* ---- platform hooks ---- */

static ui_wifi_info_t s_w = { .state = UI_WIFI_CONNECTED, .ssid = "HomeNet", .saved = "HomeNet",
                              .up = true, .ip = "192.168.1.40", .rssi = -58,
                              .disconnects = 2 };
static const ui_wifi_ap_t s_aps[] = {
    { "HomeNet", -58, true },         { "HomeNet-Garage", -64, true }, { "BT-7XK2QF", -70, true },
    { "Cafe Guest", -73, false },     { "SKY9F41C", -79, true },       { "DIRECT-4B-HP ENVY 6000", -83, true },
    { "VM0381726", -86, true },
};
void ui_platform_wifi_info(ui_wifi_info_t *o) { *o = s_w; }
bool ui_platform_wifi_scan(void) { s_w.scan = UI_WIFI_SCAN_RUNNING; return true; }
bool ui_platform_wifi_join(const char *ssid, const char *pw)
{
    printf("join '%s' with '%s'\n", ssid, pw);
    snprintf(s_w.ssid, sizeof s_w.ssid, "%s", ssid);
    s_w.state = UI_WIFI_JOINING;
    s_w.up = false;
    return true;
}
static void wifi_home(bool on)
{
    s_w.state = on ? UI_WIFI_CONNECTED : UI_WIFI_NONE;
    s_w.up = on;
    snprintf(s_w.ssid, sizeof s_w.ssid, on ? "HomeNet" : "");
    snprintf(s_w.saved, sizeof s_w.saved, on ? "HomeNet" : "");
}
static void wifi_fail(ui_wifi_fail_t f, const char *ssid)
{
    s_w.state = UI_WIFI_FAILED;
    s_w.fail = f;
    snprintf(s_w.ssid, sizeof s_w.ssid, "%s", ssid);
}
bool ui_platform_wifi_forget(void) { wifi_home(false); return true; }
void ui_platform_wifi_cancel(void) { wifi_home(false); }
void ui_platform_wifi_clear_fail(void) { }
void ui_platform_wifi_clear_scan(void) { s_w.scan = UI_WIFI_SCAN_IDLE; s_w.ap_count = 0; }
static void scan_done(int n)
{
    s_w.scan = UI_WIFI_SCAN_DONE;
    s_w.ap_count = n;
    memcpy(s_w.ap, s_aps, (size_t)n * sizeof s_aps[0]);
}

void ui_platform_sys_info(ui_sys_info_t *o)
{
    memset(o, 0, sizeof *o);
    o->wifi_configured = s_w.state != UI_WIFI_NONE;
    o->wifi_up = s_w.state == UI_WIFI_CONNECTED;
    snprintf(o->ssid, sizeof o->ssid, "%s", s_w.ssid);
    snprintf(o->ip, sizeof o->ip, "192.168.1.40");
    o->rssi = -58;
    o->time_set = true;
    o->uptime_s = 3 * 3600 + 25 * 60 + s_ms / 1000;
    o->heap_int_free = 96 * 1024;
    o->heap_int_min = 71 * 1024;
    o->heap_psram_free = 5900 * 1024;
    o->frames = 41230;
    o->version = "m3-preview";
}
void ui_platform_backlight(bool on) { (void)on; }
void ui_platform_save_blank_timeout(uint32_t s) { (void)s; }
void ui_platform_save_accent(int i) { (void)i; }
static const char *s_tz = "GMT0BST,M3.5.0/1,M10.5.0";
const char *ui_platform_tz(void) { return s_tz; }
void ui_platform_set_tz(const char *posix) { s_tz = posix; }
void ui_platform_factory_reset(void) { printf("factory reset\n"); }

static bool s_matter_paired;
void ui_platform_matter_info(ui_matter_info_t *o)
{
    memset(o, 0, sizeof *o);
    o->running = true;
    snprintf(o->qr, sizeof o->qr, "MT:Y.K9042C00KA0648G00");
    snprintf(o->manual, sizeof o->manual, "34970112332");
    o->endpoints = 12;
    o->hw_endpoints = 1;
    if (s_matter_paired) {
        o->fabric_count = 2;
        o->fabrics[0] = (ui_matter_fabric_t){ 1, 0x115F, "" };
        o->fabrics[1] = (ui_matter_fabric_t){ 2, 0x1349, "" };
    } else {
        o->window_open = true;
        o->window_left_s = 14 * 60 + 32;
    }
}
static char s_pin[5];
bool ui_platform_pin_enabled(void) { return s_pin[0] != 0; }
bool ui_platform_pin_check(const char *pin) { return strcmp(pin, s_pin) == 0; }
bool ui_platform_pin_save(const char *pin) { snprintf(s_pin, sizeof s_pin, "%s", pin ? pin : ""); return true; }

static ui_ota_info_t s_ota = { .state = UI_OTA_UP_TO_DATE, .running = "v0.6.0", .latest = "v0.6.0", .percent = -1 };
void ui_platform_ota_info(ui_ota_info_t *o) { *o = s_ota; }
bool ui_platform_ota_check(void) { return true; }
bool ui_platform_ota_install(void) { return true; }

bool ui_platform_matter_open_window(void) { return true; }
bool ui_platform_matter_remove_fabric(uint8_t index) { (void)index; return true; }

/* ---- LVGL glue ---- */

static uint32_t tick_cb(void) { return s_ms; }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a; (void)px;
    lv_display_flush_ready(d);
}

static void touch_cb(lv_indev_t *in, lv_indev_data_t *data)
{
    (void)in;
    data->point.x = s_touch.x;
    data->point.y = s_touch.y;
    data->state = s_touch.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 5) {
        s_ms += 5;
        lv_timer_handler();
    }
}

static void tap(int x, int y)
{
    s_touch.x = x; s_touch.y = y; s_touch.down = true;
    run(80);
    s_touch.down = false;
    run(120);
}

static void drag(int x, int y0, int y1)
{
    s_touch.x = x; s_touch.y = y0; s_touch.down = true;
    run(60);
    for (int i = 1; i <= 20; i++) {
        s_touch.y = y0 + (y1 - y0) * i / 20;
        run(20);
    }
    s_touch.down = false;
    run(1000);
}

static void long_press(int x, int y)
{
    s_touch.x = x; s_touch.y = y; s_touch.down = true;
    run(700);
    s_touch.down = false;
    run(120);
}

static void shot(const char *name)
{
    run(300);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    uint8_t *rgb = malloc(W * H * 3);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = s_fb[i];
        rgb[i * 3] = (uint8_t)(((c >> 11) & 0x1F) * 255 / 31);
        rgb[i * 3 + 1] = (uint8_t)(((c >> 5) & 0x3F) * 255 / 63);
        rgb[i * 3 + 2] = (uint8_t)((c & 0x1F) * 255 / 31);
    }
    char path[512];
    snprintf(path, sizeof path, "%s/%s.png", s_out, name);
    if (png_write(path, rgb, W, H) == 0) {
        printf("wrote %s\n", path);
    }
    free(rgb);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        s_out = argv[1];
    }
    int accent = 0;
    if (argc > 2) {
        while (ui_accent_name(accent) && strcasecmp(ui_accent_name(accent), argv[2])) {
            accent++;
        }
        if (!ui_accent_name(accent)) {
            fprintf(stderr, "unknown accent '%s'; one of:", argv[2]);
            for (int i = 0; ui_accent_name(i); i++) {
                fprintf(stderr, " %s", ui_accent_name(i));
            }
            fprintf(stderr, "\n");
            return 1;
        }
    }
    setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1);
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, s_fb, NULL, sizeof s_fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush_cb);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, touch_cb);

    fake_clear();
    ui_set_accent(accent);
    ui_init();
    shot("01-dashboard-empty");

    fake_load_house();
    run(400);
    shot("02-dashboard");

    long_press(110, 120);          /* Living room tile */
    tap(600, 234);                 /* + */
    tap(600, 234);
    shot("03-quick-adjust");
    run(6000);                     /* popup times out, change sent */


    ui_show_zone(1);
    shot("04-zone-heating");
    tap(196, 404);                 /* + under the dial */
    shot("05-zone-setting");
    run(1000);

    ui_show_zone(1);
    tap(600, 326);                 /* the frost protection row */
    tap(600, 234);                 /* + */
    tap(600, 234);
    shot("04b-zone-frost-adjust");
    run(6000);                     /* popup times out, change sent */

    ui_show_zone(7);
    shot("06-zone-frost");
    tap(355, 422);                 /* + under the dial adjusts the frost temperature */
    tap(355, 422);
    shot("06b-zone-frost-setting");
    run(1000);
    ui_show_zone(2);
    shot("07-zone-offline");
    ui_show_zone(10);
    shot("08-zone-floor-hold");
    ui_show_zone(12);
    shot("09-zone-fault");
    ui_show_zone(6);
    shot("10-zone-hold");

    /* Room temperature history: the zone screen's last-24-hours line opens it. */
    ui_show_zone(1);
    run(1200);
    tap(600, 358);                 /* the LAST 24 H tile */
    shot("10b-history-day");
    tap(642, 26);                  /* 7 days */
    shot("10c-history-week");
    tap(742, 26);                  /* 30 days */
    shot("10d-history-month");
    ui_show_history(12);           /* sensor failed three hours ago */
    shot("10e-history-sensor-fault");
    ui_show_history(2);            /* not answering for two days */
    tap(642, 26);
    shot("10f-history-offline-week");
    ui_show_history(7);            /* frost protection */
    shot("10g-history-frost");

    ui_show_dash();
    run(200);
    fake_notice("Kitchen: setpoint 21\xC2\xB0 not taken (no reply)");
    run(400);
    shot("11-dashboard-toast");
    run(5000);

    ui_show_hotwater(3);
    shot("12-hot-water");
    fake_set_boost(3, 30);         /* a 30 min boost, then away to another stat and back */
    ui_show_zone(1);
    run(200);
    ui_show_hotwater(3);
    run(400);
    shot("13-hot-water-boost");
    fake_set_boost(3, 0);

    ui_show_schedule(1, false);
    shot("14-schedule");
    tap(SCHED_FIELD_X, SCHED_FIELD_Y);   /* level 1 time */
    shot("15-schedule-edit");
    ui_show_schedule(3, true);
    shot("16-hot-water-timer");

    ui_show_rename(5);
    shot("17-rename");

    ui_show_settings();
    shot("18-settings");
    tap(140, 110);                 /* Timezone */
    shot("19-settings-timezone");
    ui_show_settings();
    tap(662, 380);                 /* Frost, all zones */
    shot("18b-settings-frost");
    tap(600, 216);                 /* + */
    tap(600, 216);
    tap(400, 330);                 /* Send to every zone */
    run(200);
    shot("18c-settings-frost-sent");
    run(4600);                     /* the toast goes */
    ui_show_settings();
    tap(312 + ((accent + 1) % UI_ACCENT_COUNT) * 74, 444);   /* the next accent swatch */
    shot("19b-settings-accent");
    ui_show_zone(1);
    shot("19c-zone-new-accent");
    ui_set_accent(accent);
    ui_show_settings();

    ui_show_zones();
    fake_set_scan(true, 1, 5, 4);
    run(1200);
    shot("20-zones-scanning");
    fake_set_scan(false, 0, 0, 12);
    run(1200);
    shot("21-zones");

    ui_show_diag();
    run(1200);
    shot("22-bus-diagnostics");
    drag(400, 260, 90);            /* the rows scroll under the headings */
    shot("22b-bus-diagnostics-scrolled");

    ui_show_system();
    run(1200);
    shot("23-system");
    s_ota.state = UI_OTA_AVAILABLE;
    snprintf(s_ota.latest, sizeof s_ota.latest, "v0.6.1");
    run(1200);
    shot("23b-system-update");
    tap(300, 440);                 /* Install v0.6.1 */
    shot("23c-system-install");
    tap(20, 20);                   /* outside the box closes it */
    s_ota.state = UI_OTA_DOWNLOADING;
    s_ota.percent = 42;
    run(1200);
    shot("23d-system-updating");
    s_ota.state = UI_OTA_UP_TO_DATE;
    ui_show_matter();
    shot("25-matter-pairing");
    s_matter_paired = true;
    ui_show_matter();
    shot("26-matter-paired");

    /* Wi-Fi: first set-up, then a change of network. */
    ui_platform_wifi_forget();
    ui_show_settings();
    run(1200);
    shot("30-settings-wifi-not-set-up");
    tap(700, 26);                  /* Set up Wi-Fi */
    run(500);
    shot("31-wifi-scanning");
    scan_done(0);
    run(1200);
    shot("32-wifi-none-found");
    scan_done(7);
    run(1200);
    shot("33-wifi-networks");
    tap(500, 110);                 /* HomeNet */
    const int word[][2] = { { 320, 334 }, { 674, 190 }, { 752, 190 }, { 752, 190 }, { 203, 190 }, { 281, 190 } };
    for (int i = 0; i < 6; i++) { tap(word[i][0], word[i][1]); }
    shot("34-wifi-password");
    tap(66, 406);                  /* 123 */
    tap(205, 262); tap(125, 190); tap(674, 190); tap(596, 262);
    tap(720, 88);                  /* Show */
    tap(66, 334);                  /* the other symbols */
    shot("35-wifi-password-shown");
    tap(720, 406);                 /* Join */
    run(300);
    shot("36-wifi-connecting");
    wifi_fail(UI_WIFI_FAIL_PASSWORD, "HomeNet");
    run(1200);
    shot("37-wifi-wrong-password");
    tap(100, 420);                 /* Try again: what was typed is still there */
    tap(720, 88);                  /* Show */
    shot("37b-wifi-try-again");
    tap(600, 406);                 /* Cancel */
    wifi_fail(UI_WIFI_FAIL_NOT_FOUND, "Attic");
    run(1200);
    shot("38-wifi-not-found");
    wifi_fail(UI_WIFI_FAIL_TIMEOUT, "HomeNet");
    run(1200);
    shot("39-wifi-timed-out");
    wifi_home(true);
    run(1200);
    shot("40-wifi-connected");
    tap(500, 182);                 /* HomeNet-Garage */
    shot("40b-wifi-change-network");
    tap(600, 406);                 /* Cancel */
    wifi_fail(UI_WIFI_FAIL_PASSWORD, "HomeNet-Garage"); /* and back on HomeNet */
    run(1200);
    shot("40c-wifi-change-failed");
    wifi_home(true);
    run(1200);
    tap(160, 435);                 /* Forget network */
    shot("41-wifi-forget");
    tap(20, 470);
    s_w.state = UI_WIFI_CONNECTING; /* the router went away */
    s_w.up = false;
    run(1200);
    shot("41b-wifi-reconnecting");
    wifi_home(true);
    ui_show_wifi();
    shot("42-wifi-opened-connected");
    tap(680, 435);                 /* Other network */
    tap(66, 334);                  /* shift: one capital */
    tap(47, 262);                  /* A, then ttic */
    tap(360, 190); tap(360, 190); tap(596, 190); tap(320, 334);
    shot("43-wifi-other-name");
    tap(720, 406);                 /* Next */
    tap(66, 334); tap(66, 334);    /* shift twice: caps lock */
    tap(47, 190); tap(125, 190);
    shot("43b-wifi-other-password");
    ui_show_settings();
    shot("44-settings-wifi-connected");
    /* The settings PIN. */
    ui_platform_pin_save("1234");
    ui_show_dash();
    ui_show_settings();            /* locked: the keypad */
    tap(286, 199);                 /* 1 */
    tap(400, 199);                 /* 2 */
    shot("27-pin-entry");
    tap(514, 199);                 /* 3 */
    tap(286, 265);                 /* 4 */
    shot("28-settings-pin-on");
    return 0;
}

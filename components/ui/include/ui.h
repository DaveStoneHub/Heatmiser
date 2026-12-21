/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The touchscreen: dashboard of zone tiles, zone detail, room temperature
 * history, schedule, hot water, rename, settings, zones and scan, bus diagnostics and
 * system. Pure LVGL 9 on top of zone_store.h, so the same code runs on the
 * board and in the desktop preview (tools/ui_preview).
 *
 * Call everything here with the LVGL lock held (lvgl_port_lock on the board).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Build the screens and load the dashboard. */
void ui_init(void);

/* Blank the screen after this many seconds without a touch (0 = never).
 * The touch that wakes it is not passed on. */
void ui_set_blank_timeout(uint32_t seconds);
uint32_t ui_blank_timeout(void);

/* The accent colour: one of UI_ACCENT_COUNT presets, 0 (Copper) the default.
 * Set it before ui_init; set later, every screen is rebuilt in the new
 * colour. Out of range picks Copper. */
#define UI_ACCENT_COUNT 7
void ui_set_accent(int i);
int ui_accent(void);
const char *ui_accent_name(int i);

/* Show a short message at the bottom of the screen. */
void ui_toast(const char *msg);

/* Which screen is showing, for the console and tests. */
typedef enum {
    UI_SCREEN_DASH = 0,
    UI_SCREEN_ZONE,
    UI_SCREEN_SCHEDULE,
    UI_SCREEN_HOTWATER,
    UI_SCREEN_RENAME,
    UI_SCREEN_SETTINGS,
    UI_SCREEN_ZONES,
    UI_SCREEN_DIAG,
    UI_SCREEN_SYSTEM,
    UI_SCREEN_MATTER,
    UI_SCREEN_HISTORY,
    UI_SCREEN_WIFI,
    UI_SCREEN_WIFI_KEYS,
    UI_SCREEN_COUNT
} ui_screen_t;
ui_screen_t ui_screen(void);
void ui_show_dash(void);
void ui_show_zone(uint8_t addr);
void ui_show_schedule(uint8_t addr, bool hot_water);
void ui_show_hotwater(uint8_t addr);
void ui_show_rename(uint8_t addr);
void ui_show_settings(void);
void ui_show_zones(void);
void ui_show_diag(void);
void ui_show_system(void);
void ui_show_matter(void);
void ui_show_wifi(void);
/* A zone's room temperature history: 24 hours, 7 days or 30 days. */
void ui_show_history(uint8_t addr);

/* ---- provided by the platform (main/ui_platform.c, or the preview) ---------- */

typedef struct {
    bool     wifi_configured;
    bool     wifi_up;
    char     ssid[33];
    char     ip[16];
    int      rssi;
    bool     time_set;           /* SNTP has synced */
    uint32_t uptime_s;
    uint32_t heap_int_free, heap_int_min, heap_psram_free;
    uint32_t frames;             /* display refreshes */
    const char *version;
} ui_sys_info_t;

void ui_platform_sys_info(ui_sys_info_t *out);
void ui_platform_backlight(bool on);
/* Screen timeout chosen on the settings screen: save it. */
void ui_platform_save_blank_timeout(uint32_t seconds);
/* Accent colour chosen on the settings screen: save it. */
void ui_platform_save_accent(int i);

/* Timezones offered on the settings screen. */
typedef struct {
    const char *name;            /* "Europe/London" */
    const char *posix;           /* "GMT0BST,M3.5.0/1,M10.5.0" */
} ui_tz_t;
extern const ui_tz_t ui_timezones[];
extern const size_t ui_timezone_count;
/* The POSIX TZ string in use, and set (and save) a new one. */
const char *ui_platform_tz(void);
void ui_platform_set_tz(const char *posix);

/* The settings PIN: four digits, saved as a salted hash. */
bool ui_platform_pin_enabled(void);
bool ui_platform_pin_check(const char *pin);
/* Save a new PIN, or turn it off with NULL. */
bool ui_platform_pin_save(const char *pin);

/* Firmware updates, for the System screen (states as in ota.h). */
typedef enum {
    UI_OTA_IDLE = 0,
    UI_OTA_CHECKING,
    UI_OTA_UP_TO_DATE,
    UI_OTA_AVAILABLE,
    UI_OTA_DOWNLOADING,
    UI_OTA_RESTARTING,
    UI_OTA_FAILED,
} ui_ota_state_t;
typedef struct {
    ui_ota_state_t state;
    char running[32];
    char latest[32];
    int  percent;                /* while downloading; -1 if not known */
    char error[80];
    bool on_trial;               /* new firmware, not kept yet */
} ui_ota_info_t;
void ui_platform_ota_info(ui_ota_info_t *out);
/* Look for a newer release; install the one found. False if busy. */
bool ui_platform_ota_check(void);
bool ui_platform_ota_install(void);

/* Factory reset confirmed on the screen: forget everything and restart. */
void ui_platform_factory_reset(void);

/* Wi-Fi, for the Wi-Fi screen. */
#define UI_WIFI_APS 20
typedef enum {
    UI_WIFI_NONE = 0,            /* no network saved */
    UI_WIFI_JOINING,             /* trying ssid, picked on the screen */
    UI_WIFI_CONNECTING,          /* getting back on the saved network */
    UI_WIFI_CONNECTED,
    UI_WIFI_FAILED,              /* the last join, to ssid, failed */
} ui_wifi_state_t;
typedef enum {
    UI_WIFI_FAIL_TIMEOUT = 0,
    UI_WIFI_FAIL_PASSWORD,
    UI_WIFI_FAIL_NOT_FOUND,
    UI_WIFI_FAIL_SECURITY,
    UI_WIFI_FAIL_NO_IP,
    UI_WIFI_FAIL_BUSY,           /* a Matter controller is setting up the bridge */
} ui_wifi_fail_t;
typedef enum {
    UI_WIFI_SCAN_IDLE = 0,
    UI_WIFI_SCAN_RUNNING,
    UI_WIFI_SCAN_DONE,
    UI_WIFI_SCAN_FAILED,
} ui_wifi_scan_t;
typedef struct {
    char ssid[33];
    int  rssi;
    bool secured;
} ui_wifi_ap_t;
typedef struct {
    ui_wifi_state_t state;
    ui_wifi_fail_t  fail;        /* when state is UI_WIFI_FAILED */
    char     ssid[33];           /* the network state is about */
    char     saved[33];          /* the network in use or gone back to, "" if none */
    bool     up;                 /* connected to saved */
    char     ip[16];
    int      rssi;
    unsigned disconnects;
    ui_wifi_scan_t scan;
    int      ap_count;           /* strongest first, one entry per name */
    ui_wifi_ap_t ap[UI_WIFI_APS];
} ui_wifi_info_t;
void ui_platform_wifi_info(ui_wifi_info_t *out);
/* These start the work and return; wifi_info shows how it goes. False if
 * Wi-Fi is busy with something else. A join that fails goes back to the saved
 * network. */
bool ui_platform_wifi_scan(void);
bool ui_platform_wifi_join(const char *ssid, const char *password);
bool ui_platform_wifi_forget(void);
void ui_platform_wifi_cancel(void);
/* Drop the last failure, or the scan's list. */
void ui_platform_wifi_clear_fail(void);
void ui_platform_wifi_clear_scan(void);

/* Matter, for the Matter screen. */
#define UI_MATTER_FABRICS 5
typedef struct {
    uint8_t  index;              /* the fabric's index on the bridge */
    uint16_t vendor;             /* the controller's vendor ID */
    char     label[33];          /* fabric label, often empty */
} ui_matter_fabric_t;

typedef struct {
    bool     running;            /* the Matter stack started */
    bool     window_open;        /* a controller can pair now */
    uint32_t window_left_s;
    char     qr[48];             /* "MT:..." */
    char     manual[24];         /* 11 digits */
    uint16_t endpoints;          /* bridged thermostats */
    uint16_t hw_endpoints;       /* bridged hot water switches */
    uint8_t  fabric_count;
    ui_matter_fabric_t fabrics[UI_MATTER_FABRICS];
} ui_matter_info_t;

void ui_platform_matter_info(ui_matter_info_t *out);
/* Let another controller pair, for 15 minutes. False if it could not. */
bool ui_platform_matter_open_window(void);
/* Forget one controller (by fabric index). */
bool ui_platform_matter_remove_fabric(uint8_t index);

#ifdef __cplusplus
}
#endif

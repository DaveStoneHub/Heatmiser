/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The zone store: the bridge's list of zones (stats) with their names, and a
 * live view of each one, between the bus task, the screen and Matter.
 *
 * - The saved list (address, model, name, endpoint ID) lives in NVS and is
 *   restored at boot; every saved zone is added to the poller.
 * - The poller's events keep each zone's view current. Readers take a copy
 *   with zone_store_get(); zone_store_take_dirty() says which zones changed.
 * - Change requests (setpoint, frost temperature, mode, key lock, hold, hot
 *   water, programme)
 *   are queued
 *   on the bus. Until the stat confirms one, the view carries it as pending,
 *   so the screen can show what was asked for. A write that fails is dropped,
 *   the view falls back to what the stat reports, and a notice is posted.
 *
 * All functions are thread safe and never block on the bus. The UI preview
 * on the desktop links a fake with the same interface.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zone_hist.h"
#include "zone_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ZONE_OK = 0,
    ZONE_ERR_ADDR,      /* not a configured zone, or out of 1-32 */
    ZONE_ERR_RANGE,     /* value out of the stat's range */
    ZONE_ERR_OFFLINE,   /* the stat is offline; the change was not queued */
    ZONE_ERR_BUSY,      /* the bus queue is full */
    ZONE_ERR_MODEL,     /* the stat has no such function */
    ZONE_ERR_STORAGE,   /* saving the zone list failed */
} zone_err_t;

/* Restore the saved list, add every zone to the poller and start polling.
 * Needs nvs_flash_init() and hm_poller_init() first. */
int zone_store_init(void);

/* Bit (addr-1) for every configured zone. */
uint32_t zone_store_list(void);
size_t   zone_store_count(void);

/* Copy of one zone's view. False if addr is not configured. */
bool zone_store_get(uint8_t addr, zone_view_t *out);

/* Bits of the zones whose view changed since the last call, and clear them.
 * Bit 31 (ZONE_DIRTY_LIST) is set when zones were added or removed. */
#define ZONE_DIRTY_LIST (1u << 31)
uint32_t zone_store_take_dirty(void);   /* the screen's copy */

/* Each reader has its own copy of the dirty bits. */
typedef enum { ZONE_READER_UI = 0, ZONE_READER_MATTER, ZONE_READERS } zone_reader_t;
uint32_t zone_store_take_dirty_for(zone_reader_t reader);

/* Save the Matter endpoint ID of a zone's thermostat (0 = none yet). */
zone_err_t zone_store_set_endpoint(uint8_t addr, uint16_t endpoint);
/* The same for a PRTHW's hot water endpoint. */
zone_err_t zone_store_set_hw_endpoint(uint8_t addr, uint16_t endpoint);

/* Zone list. add does nothing if the zone exists. */
zone_err_t zone_store_add(uint8_t addr);
zone_err_t zone_store_remove(uint8_t addr);
zone_err_t zone_store_rename(uint8_t addr, const char *name);

/* Changes, queued on the bus. */
zone_err_t zone_store_set_temp(uint8_t addr, int celsius);
/* Frost protection temperature, HM_FROST_TEMP_MIN-MAX (7-17). */
zone_err_t zone_store_set_frost(uint8_t addr, int celsius);
zone_err_t zone_store_set_mode(uint8_t addr, hm_mode_t mode);
zone_err_t zone_store_set_lock(uint8_t addr, bool locked);
zone_err_t zone_store_set_hold(uint8_t addr, unsigned minutes);
zone_err_t zone_store_set_hw(uint8_t addr, int cmd);  /* HM_HW_FOLLOW_TIMER etc. */

/* Hot water on for this many minutes, then back to the timer (0 ends a
 * boost now). The bridge times the boost and saves its end; after a restart
 * the boost carries on once the clock is set (SNTP), and ends on time. If the
 * clock is not set within 5 minutes, the water goes back to its timer. */
zone_err_t zone_store_hw_boost(uint8_t addr, unsigned minutes);

/* Hot water from a plain on/off switch (Matter): see zone_hw_switch_plan().
 * On boosts for boost_min minutes; Off holds the water off until the timer
 * period ends, or puts it back on the timer. */
zone_err_t zone_store_hw_switch(uint8_t addr, bool on, unsigned boost_min);

/* One programme day (see zone_view.h): four comfort levels, or four hot
 * water on/off pairs. Periods must be in time order, unused ones (hour 24)
 * last. */
zone_err_t zone_store_set_comfort(uint8_t addr, int day, const hm_period_t p[4]);
zone_err_t zone_store_set_hw_timer(uint8_t addr, int day, const hm_period_t on[4],
                                   const hm_period_t off[4]);

/* Every online stat: set its clock to the bridge's local time, or start a
 * holiday of this many hours (0 ends it). Return how many stats the change
 * was queued for, or -1 for clocks when the bridge's own clock is not set. */
int zone_store_sync_clocks(void);
int zone_store_holiday_all(unsigned hours);

/* Every online stat, PRT/HW-N included: set the frost temperature (7-17).
 * Each stat shows it pending until its next read confirms it, and one that
 * does not take it gets a notice, as with zone_store_set_frost(). Returns
 * how many stats the change was queued for, or -1 if out of range. *out
 * (may be NULL) says what happened to the rest. */
typedef struct {
    int sent;       /* queued */
    int offline;    /* in the list but offline, or not read yet: skipped */
    int busy;       /* online, but the bus queue was full */
} zone_all_result_t;
int zone_store_frost_all(int celsius, zone_all_result_t *out);

/* The automatic clock sync runs by itself once the bridge has the time: see
 * zone_clock_due() in zone_view.h. Its totals since boot: */
typedef struct {
    uint32_t ok, failed;         /* clock writes confirmed / failed, by hand or automatic */
    uint32_t auto_runs;          /* automatic syncs started */
    uint32_t last_utc;           /* last confirmed clock write, 0 = none */
} zone_clock_info_t;
void zone_store_clock_info(zone_clock_info_t *out);

/* Scan addresses 1-32. Stats that answer join the list; zones that do not
 * answer stay (remove them by hand). */
void zone_store_scan(void);
typedef struct {
    bool    running;
    uint8_t pass;        /* 1 or 2 */
    uint8_t next;        /* address being probed */
    uint8_t found;       /* stats answering so far */
    uint8_t added;       /* of which new to the list */
} zone_scan_t;
void zone_store_scan_state(zone_scan_t *out);

/* ---- the bus, for the diagnostics and settings screens -------------------- */

typedef struct {
    uint32_t polls, poll_ok, timeouts, crc, bad;
    uint32_t writes_ok, writes_failed;
    bool     seen;               /* answered since boot */
    uint32_t seen_age_s;
} zone_diag_t;
bool zone_store_diag(uint8_t addr, zone_diag_t *out);

typedef enum { ZONE_RX_OK = 0, ZONE_RX_TIMEOUT, ZONE_RX_CRC, ZONE_RX_BAD } zone_rx_t;
typedef struct {
    uint32_t  age_ms;
    bool      tx;
    zone_rx_t rx;                /* rx only */
    uint16_t  len;               /* whole frame */
    uint8_t   n;                 /* bytes in b */
    uint8_t   b[24];
    uint16_t  timeout_ms;
} zone_frame_t;
/* The last bus frames, oldest first. */
size_t zone_store_frames(zone_frame_t *out, size_t max);

void zone_store_clear_counters(void);
/* Read this stat at the next free slot. */
zone_err_t zone_store_read_now(uint8_t addr);

typedef struct {
    uint32_t poll_ms;
    uint8_t  master;
    uint32_t baud;
} zone_bus_info_t;
void zone_store_bus_info(zone_bus_info_t *out);
/* Poll interval, 2-120 s, saved. */
zone_err_t zone_store_set_poll_interval(uint32_t ms);
/* The bridge's own address on the bus, 0x81-0xA0 (V3 masters), saved. */
#define ZONE_MASTER_MIN 0x81
#define ZONE_MASTER_MAX 0xA0
zone_err_t zone_store_set_master(uint8_t addr);

/* ---- room temperature history (zone_hist.h) ---------------------------------
 * Built from the polls the bus makes anyway: no extra traffic. Every zone
 * keeps 24 hours of 5-minute averages and 30 days of hourly min/avg/max in
 * PSRAM. Once SNTP has set the clock the history is kept against the wall
 * clock and saved to the storage partition (LittleFS), each zone's file once
 * an hour, and read back after a restart. Before the clock is set it is kept
 * against the time since boot and not saved. */

typedef struct {
    bool     wall;               /* times are UTC; false: seconds since boot (plus a constant) */
    uint32_t now;                /* the time the series ends at, in that base */
} zone_hist_info_t;

/* The last n 5-minute samples (n at most ZH_DAY_N) or hours (at most
 * ZH_HOUR_N), oldest first; the last is the one in progress. False if addr
 * is not configured. */
bool zone_store_hist_day(uint8_t addr, zh_sample_t *out, size_t n, zone_hist_info_t *info);
bool zone_store_hist_hours(uint8_t addr, zh_hour_t *out, size_t n, zone_hist_info_t *info);

/* Changes whenever any zone closes a 5-minute slot (or history is cleared),
 * so a graph knows to redraw. Starts at 1, so 0 can stand for "not drawn". */
uint32_t zone_store_hist_version(void);

/* Forget one zone's history (0 = every zone), in memory and on flash. */
void zone_store_hist_clear(uint8_t addr);

typedef struct {
    bool     mounted;            /* the storage partition is in use */
    bool     wall;               /* the clock is set, so history is being saved */
    uint32_t saves, save_errors; /* files written since boot */
    uint32_t loaded;             /* zones whose saved history was read at the clock sync */
    uint32_t fs_total, fs_used;  /* bytes */
} zone_hist_status_t;
void zone_store_hist_status(zone_hist_status_t *out);

/* Write every zone's file now (the console, before a planned restart).
 * Returns how many were written, -1 if not possible yet. */
int zone_store_hist_save_all(void);

/* Messages for the user: a failed write, a scan result. Returns false when
 * there are none. */
bool zone_store_pop_notice(char *buf, size_t cap);

const char *zone_err_str(zone_err_t e);

#ifdef __cplusplus
}
#endif

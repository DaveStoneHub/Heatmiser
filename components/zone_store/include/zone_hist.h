/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Room temperature history for one zone: the averaging, the two rings and the
 * saved file format. Pure C with no ESP-IDF dependencies, so the host tests
 * and the desktop UI preview use the same code as the board.
 *
 * Two tiers, both kept against fixed slot boundaries of a time base the
 * caller gives in seconds (UTC once the clock is set; see zh_rebase()):
 *
 * - Day: one sample every ZH_DAY_SLOT_S (5 min) for the last 24 hours. Each
 *   sample is the average of every poll in its slot, with the setpoint, how
 *   much of the slot the stat was calling for heat, and the mode.
 * - Month: one bucket every hour for the last 30 days, built from that hour's
 *   twelve day samples when the hour ends: min, average and max of the
 *   5-minute averages, heating as a percentage, and the setpoint.
 *
 * A slot with no reading (the stat was offline, or has no room sensor) holds
 * ZH_ABSENT, and the graph leaves a gap there.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZH_DAY_SLOT_S   300u                        /* 5 minutes */
#define ZH_DAY_N        288u                        /* 24 hours of them */
#define ZH_HOUR_S       3600u
#define ZH_SLOTS_PER_H  (ZH_HOUR_S / ZH_DAY_SLOT_S) /* 12 */
#define ZH_HOUR_N       720u                        /* 30 days */
#define ZH_ABSENT       INT16_MIN                   /* no reading */

/* zh_sample_t.flags: heating as sixteenths of the slot (0-16) in the low five
 * bits, then the mode and whether any poll answered. */
#define ZH_F_HEAT_MASK  0x1Fu
#define ZH_F_HEAT_FULL  16u
#define ZH_F_FROST      0x20u   /* in frost protection; set is the frost temperature */
#define ZH_F_OFF        0x40u   /* switched off; set is 0 */
#define ZH_F_NODATA     0x80u   /* no poll answered in the slot */

typedef struct {
    int16_t t10;                /* room temperature x10, ZH_ABSENT for none */
    uint8_t set;                /* target in whole degrees, 0 = none (off) */
    uint8_t flags;              /* ZH_F_* */
} zh_sample_t;                  /* 4 bytes */

typedef struct {
    int16_t min, avg, max;      /* x10, all ZH_ABSENT for none */
    uint8_t heat;               /* calling for heat, percent of the hour (0-100) */
    uint8_t set;                /* the last target in the hour, 0 = none */
} zh_hour_t;                    /* 8 bytes */

/* One zone's history. About 7 KB; the board keeps these in PSRAM. */
typedef struct {
    bool     started;
    uint32_t day_end;           /* the slot being averaged now; the ring holds day_end-288 .. day_end-1 */
    uint32_t hour_end;          /* the hour now; the ring holds hour_end-720 .. hour_end-1 */
    /* The slot being averaged. */
    int32_t  acc_sum;
    uint16_t acc_n;             /* polls with a reading */
    uint16_t acc_polls;         /* every poll, with or without a reading */
    uint16_t acc_heat;          /* polls calling for heat */
    uint8_t  acc_set;
    uint8_t  acc_mode;          /* ZH_F_FROST / ZH_F_OFF of the last poll */
    zh_sample_t day[ZH_DAY_N];  /* by slot % ZH_DAY_N */
    zh_hour_t   hour[ZH_HOUR_N];/* by hour % ZH_HOUR_N */
} zh_stat_t;

/* Empty: every slot absent, not started. */
void zh_init(zh_stat_t *z);

/* Move the clock on to `now` (seconds): close the slot being averaged once
 * its 5 minutes are over, leave gaps for slots with no polls, and close each
 * hour that has ended. A clock that goes back more than a minute drops what
 * would now lie in the future. */
void zh_advance(zh_stat_t *z, uint32_t now);

/* One poll at `now`. t10 is ZH_ABSENT when the stat has no room reading.
 * mode is 0, ZH_F_FROST or ZH_F_OFF; set the target the stat is heating to
 * (the setpoint, or the frost temperature in frost), 0 when off. */
void zh_feed(zh_stat_t *z, uint32_t now, int16_t t10, uint8_t set, uint8_t mode, bool heating);

/* The last n (at most ZH_DAY_N) 5-minute samples up to `now`, oldest first.
 * The last one is the slot in progress (its average so far). Call
 * zh_advance(z, now) first. */
void zh_day_series(const zh_stat_t *z, zh_sample_t *out, size_t n);

/* The same for hours (n at most ZH_HOUR_N); the last is the hour so far. */
void zh_hour_series(const zh_stat_t *z, zh_hour_t *out, size_t n);

/* Bucket for one hour from the day samples (and the slot in progress when
 * the hour is the current one). All absent if none of it is in the day ring. */
void zh_hour_from_day(const zh_stat_t *z, uint32_t hour, zh_hour_t *out);

/* Move the history to a new time base: what was at time t is now at
 * t + offset. Used once, when the clock is first set, to turn uptime-based
 * slots into wall-clock ones. Day samples move to the slot holding their
 * middle; hours are rebuilt from the day samples. now is in the new base. */
void zh_rebase(zh_stat_t *z, int64_t offset, uint32_t now);

/* Fill slots and hours that z has no reading for from `old` (a saved file),
 * where old covers them. Both in the same time base; z must be started.
 * Records of old that lie outside z's windows (too old, or in the future
 * after a clock jump) are dropped. */
void zh_merge(zh_stat_t *z, const zh_stat_t *old);

/* True if any day sample or hour holds a reading. */
bool zh_has_data(const zh_stat_t *z);

/* ---- saved file (one per zone, /hist/zNN.bin) --------------------------------
 * Version 1, little endian:
 *   "HMHI" [version=1][addr][slot minutes = 5][days kept = 30]
 *   [day_end u32][hour_end u32]
 *   288 day samples [t10 i16][set][flags]
 *   720 hours [min i16][avg i16][max i16][heat][set]
 *   [CRC-16/CCITT-FALSE of everything before it, low byte first]
 * The slot in progress is not saved. Times are UTC: only a clock that SNTP
 * has set is saved. */
#define ZH_FILE_VERSION 1
#define ZH_FILE_SIZE    (16u + ZH_DAY_N * 4u + ZH_HOUR_N * 8u + 2u)

size_t zh_encode(const zh_stat_t *z, uint8_t addr, uint8_t *out, size_t cap);
/* 0 on success; -1 if the file is not one this firmware understands, is
 * damaged or is for another address. */
int zh_decode(const uint8_t *in, size_t len, uint8_t addr, zh_stat_t *z);

/* Summary of a series for the screen. */
typedef struct {
    int16_t  min, max;          /* lowest and highest reading, ZH_ABSENT if none */
    uint32_t heat_min;          /* minutes calling for heat */
    uint32_t data_min;          /* minutes with a reading */
} zh_summary_t;
void zh_day_summary(const zh_sample_t *s, size_t n, zh_summary_t *out);
void zh_hour_summary(const zh_hour_t *h, size_t n, zh_summary_t *out);

#ifdef __cplusplus
}
#endif

/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Decode a Heatmiser V3 RS485 DCB (protocol V3.9, sections 3.3 and 3.4).
 *
 * The decoder works on the data bytes of a full-DCB read reply, so offsets
 * here are the "index in DCB" column, not the unique address. Two-byte values
 * arrive high byte first on read.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HM_MODEL_DT     0x00
#define HM_MODEL_DT_E   0x01
#define HM_MODEL_PRT    0x02
#define HM_MODEL_PRT_E  0x03
#define HM_MODEL_PRTHW  0x04

#define HM_TEMP_ABSENT  0xFFFFu   /* sensor not fitted */

/* Indices shared by every model. */
#define HM_IDX_DCB_LEN_HI     0
#define HM_IDX_DCB_LEN_LO     1
#define HM_IDX_VENDOR         2
#define HM_IDX_VERSION        3
#define HM_IDX_MODEL          4
#define HM_IDX_TEMP_FORMAT    5
#define HM_IDX_SWITCH_DIFF    6
#define HM_IDX_FROST_ENABLE   7   /* 0 = enabled on a real PRT-N; see hm_dcb_t */
#define HM_IDX_CALIBRATION    8   /* 2 bytes */
#define HM_IDX_OUTPUT_DELAY   10
#define HM_IDX_ADDRESS        11
#define HM_IDX_UPDOWN_LIMIT   12
#define HM_IDX_SENSOR_SEL     13
#define HM_IDX_OPTIMUM_START  14
#define HM_IDX_RATE_OF_CHANGE 15
#define HM_IDX_PROG_MODE      16
#define HM_IDX_FROST_TEMP     17
#define HM_IDX_SET_TEMP       18
#define HM_IDX_FLOOR_MAX      19
#define HM_IDX_FLOOR_MAX_EN   20
#define HM_IDX_ON_OFF         21
#define HM_IDX_KEY_LOCK       22
#define HM_IDX_RUN_MODE       23
#define HM_IDX_HOLIDAY_HOURS  24  /* 2 bytes; unique address 24 */
#define HM_IDX_HOLD_MINUTES   26  /* 2 bytes; unique address 32 */
#define HM_IDX_REMOTE_AIR     28  /* 2 bytes; unique address 34 */
#define HM_IDX_FLOOR_TEMP     30  /* 2 bytes; unique address 36 */
#define HM_IDX_AIR_TEMP       32  /* 2 bytes; unique address 38 */
#define HM_IDX_ERROR_CODE     34
#define HM_IDX_HEATING_ON     35
#define HM_IDX_HW_STATE       36  /* PRTHW only; unique address 42 */

#define HM_DCB_MIN_LEN        36  /* DT ends after heating state */
#define HM_PRT_DCB_LEN_52     64
#define HM_PRT_DCB_LEN_7DAY   148
#define HM_PRTHW_DCB_LEN_52   97
#define HM_PRTHW_DCB_LEN_7DAY 293
#define HM_DCB_MAX_LEN        HM_PRTHW_DCB_LEN_7DAY

/* Unique addresses (the "unique address" column; used in request frames). */
#define HM_UA_TEMP_FORMAT     5
#define HM_UA_FROST_ENABLE    7
#define HM_UA_SENSOR_SEL      13
#define HM_UA_PROG_MODE       16
#define HM_UA_FROST_TEMP      17
#define HM_UA_SET_TEMP        18
#define HM_UA_FLOOR_MAX       19
#define HM_UA_ON_OFF          21
#define HM_UA_KEY_LOCK        22
#define HM_UA_RUN_MODE        23
#define HM_UA_HOLIDAY_HOURS   24  /* 2 bytes */
#define HM_UA_HOLD_MINUTES    32  /* 2 bytes */
#define HM_UA_REMOTE_AIR      34
#define HM_UA_FLOOR_TEMP      36
#define HM_UA_AIR_TEMP        38
#define HM_UA_ERROR_CODE      40
#define HM_UA_HEATING_ON      41
#define HM_UA_HW_STATE        42  /* PRTHW only */
#define HM_UA_CLOCK           43  /* 4 bytes: weekday, hour, minute, second */
#define HM_UA_COMFORT_52      47  /* weekday 47, weekend 59; 12 bytes each */
#define HM_UA_HW_TIMER_52     71  /* PRTHW: weekday 71, weekend 87; 16 bytes each */
#define HM_UA_COMFORT_7DAY    103 /* Mon 103 ... Sun 175; 12 bytes each */
#define HM_UA_HW_TIMER_7DAY   187 /* PRTHW: Mon 187 ... Sun 283; 16 bytes each */

/* Index in the DCB of unique address `ua` for this model and programme mode
 * (0 = 5/2, 1 = 7 day), or -1 if the model has no such address. The 7-day
 * blocks follow the 5/2 blocks, which stay in the DCB in 7-day mode. */
int hm_dcb_index(uint8_t model, uint8_t prog_mode, uint16_t ua);

/* DCB length this model has in this programme mode, or 0 if unknown. */
uint16_t hm_dcb_expected_len(uint8_t model, uint8_t prog_mode);

typedef struct {
    uint8_t hour;     /* 24 = period cancelled */
    uint8_t minute;
    uint8_t temp;     /* comfort levels only */
} hm_period_t;

typedef struct {
    uint16_t dcb_len;          /* as reported in bytes 0-1 */
    uint8_t  vendor;
    uint8_t  version;          /* bits 0-6 on PRT; whole byte on PRTHW */
    bool     floor_limit_active;
    uint8_t  model;
    uint8_t  temp_format;      /* 0 = C, 1 = F */
    uint8_t  switch_diff;
    /* Frost protection. The V3.9 protocol doc says byte 7 is 1 = enabled,
     * but a PRT-N on the bench (17 Nov 2026) mirrors its Feature 03 setting,
     * where the stat's manual gives 00 = enabled: setting 00 read 00 and
     * setting 01 read 01. Trust the stat, not the doc. */
    uint8_t  frost_raw;        /* byte 7 as read */
    bool     frost_enabled;    /* frost_raw == 0 */
    uint16_t calibration_raw;  /* units not yet confirmed on a real stat */
    uint8_t  output_delay;
    uint8_t  address;
    uint8_t  updown_limit;
    uint8_t  sensor_sel;
    uint8_t  optimum_start;
    uint8_t  rate_of_change;
    uint8_t  prog_mode;        /* 0 = 5/2, 1 = 7 day */
    uint8_t  frost_temp;
    uint8_t  set_temp;
    uint8_t  floor_max;
    uint8_t  floor_max_enable;
    uint8_t  on_off;
    uint8_t  key_lock;
    uint8_t  run_mode;         /* 0 = heating, 1 = frost */
    uint16_t holiday_hours;
    uint16_t hold_minutes;
    uint16_t remote_air_t10;   /* tenths of a degree, HM_TEMP_ABSENT if absent */
    uint16_t floor_t10;
    uint16_t air_t10;
    uint8_t  error_code;
    uint8_t  heating_on;

    bool     has_hw;           /* PRTHW */
    uint8_t  hw_on;

    bool     has_clock;        /* not on DT */
    uint8_t  clk_wday, clk_hour, clk_min, clk_sec;

    /* Comfort levels of the active programme: 2 day groups (weekday, weekend)
     * in 5/2 mode from unique address 47, 7 (Mon-Sun) in 7-day mode from 103.
     * 4 periods each. comfort_days = 0 if the DCB is too short. */
    uint8_t     comfort_days;
    hm_period_t comfort[7][4];

    /* Hot water timers (PRTHW), same day groups: 4 on/off pairs per day, from
     * unique address 71 (5/2) or 187 (7 day). */
    uint8_t     hw_timer_days;
    hm_period_t hw_on_at[7][4];
    hm_period_t hw_off_at[7][4];
} hm_dcb_t;

/* Returns 0 on success, -1 if the buffer is shorter than the common fields
 * or shorter than its own length field. Unknown models decode the common
 * part only. */
int hm_dcb_decode(const uint8_t *dcb, size_t n, hm_dcb_t *out);

const char *hm_model_str(uint8_t model);

/* Heating mode as the bridge sees it: on_off and run_mode combined. */
typedef enum {
    HM_MODE_OFF = 0,   /* on_off = 0 */
    HM_MODE_HEAT,      /* on_off = 1, run_mode = 0 */
    HM_MODE_FROST,     /* on_off = 1, run_mode = 1 */
} hm_mode_t;

hm_mode_t hm_dcb_mode(const hm_dcb_t *d);
const char *hm_mode_str(hm_mode_t m);

/* LocalTemperature by the stat's sensor selection, in tenths of a degree, or
 * HM_TEMP_ABSENT. Floor-only stats report the floor sensor; the others report
 * the air sensor they control on. */
uint16_t hm_dcb_room_t10(const hm_dcb_t *d);

/* Human-readable dump for the bring-up console. */
void hm_dcb_print(FILE *f, const hm_dcb_t *d);

/* Hex dump, 16 bytes per line, with offsets. */
void hm_hexdump(FILE *f, const uint8_t *buf, size_t n);

#ifdef __cplusplus
}
#endif

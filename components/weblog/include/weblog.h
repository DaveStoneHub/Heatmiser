/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Keeps the last few minutes of the console log in PSRAM for the web
 * console (issue #48). Everything still goes to the serial console exactly
 * as before; this keeps a copy.
 *
 * Captured: every ESP_LOG line (through esp_log_set_vprintf), and whatever
 * the bridge prints with weblog_printf(): the HMBRIDGE-* lines and the
 * Matter SDK's log. Not captured: console command output, which goes
 * straight to the serial port, and esp_rom_printf() lines such as
 * HMBRIDGE-ALLOC-FAIL.
 */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Allocate the history in PSRAM and start copying ESP_LOG lines into it.
 * Before this (or if it fails) weblog_printf() just prints. */
esp_err_t weblog_init(void);

/* printf to the console, and keep a copy of the text in the history. */
int weblog_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int weblog_vprintf(const char *fmt, va_list args);

/* Whole lines from offset 'from' (see weblog_ring.h); returns bytes copied. */
size_t weblog_read(uint64_t from, char *out, size_t cap, uint64_t *next, bool *lost);

/* Changes at every restart, so a browser can tell the bridge restarted. */
uint32_t weblog_boot_id(void);

typedef struct {
    size_t   cap;     /* bytes of history */
    size_t   used;
    uint64_t written; /* bytes since boot */
    uint32_t dropped; /* lines not kept because the history was busy */
} weblog_stats_t;
void weblog_stats(weblog_stats_t *out);

#ifdef __cplusplus
}
#endif

/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

void fake_load_house(void);
void fake_clear(void);
void fake_set_scan(bool running, uint8_t pass, uint8_t next, uint8_t found);
void fake_set_boost(uint8_t addr, unsigned left);
void fake_pending_set(uint8_t addr, int c);
void fake_notice(const char *msg);
#include "zone_view.h"
/* Fill every used zone with 31 days of simulated history (fake_hist.c). */
void fake_hist_load(const zone_view_t *views, const bool *used);
int png_write(const char *path, const uint8_t *rgb, int w, int h);

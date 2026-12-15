/* SPDX-License-Identifier: Apache-2.0 */
/* The zone store's side of the room temperature history (zone_hist_store.c). */
#pragma once
#include <stdint.h>

#include "zone_view.h"

/* Mount the storage partition and start the minute timer. */
int zone_hist_store_init(void);

/* A new reading of a zone (a poll or a write's read-back). Quick and never
 * touches flash: safe from the poller's listener. */
void zone_hist_store_feed(uint8_t addr, const zone_view_t *v);

/* The zone was removed: forget its history and delete its file. */
void zone_hist_store_forget(uint8_t addr);

/* SPDX-License-Identifier: Apache-2.0 */
/* Room temperature history for the preview: 31 days of a simple simulated
 * house (each room heats towards its programme and cools towards a cold
 * outside), fed through the real zone_hist.c a poll a minute. The clock
 * stands still at Saturday 12 Dec 2026, 18:40. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fake.h"
#include "zone_store.h"

#define NOW   1797100800u          /* Sat 12 Dec 2026 18:40 UTC (GMT) */
#define DAYS  31

static zh_stat_t *s_h[HM_SCHED_MAX_STATS];
static uint32_t s_ver = 1;

static double outside(uint32_t t)
{
    const double h = (double)(t % 86400) / 3600.0;
    const double day = (double)(t / 86400);
    return 5.0 + 3.0 * sin((h - 9.0) * M_PI / 12.0) + 2.5 * sin(day * 0.9);
}

/* Simulate one room; returns the final temperature. Feeds z when not NULL,
 * with every reading moved by shift. */
static double simulate(const zone_view_t *v, zh_stat_t *z, double shift)
{
    const double gain = 0.030 + 0.004 * (v->cfg.addr % 4);       /* degrees a minute heating */
    const double loss = 0.0010 + 0.0002 * (v->cfg.addr % 3);     /* per degree warmer than outside */
    double t = 15.0;
    bool heat = false;
    for (uint32_t now = NOW - DAYS * 86400u; now <= NOW; now += 60) {
        const uint32_t ago = NOW - now;
        const int minute = (int)((now % 86400) / 60);
        const int wday = (int)(((now / 86400) + 3) % 7) + 1;       /* 1 Jan 1970 was a Thursday; 1-7 = Mon-Sun */
        int set = 0;
        uint8_t mode = 0;
        if (v->mode == HM_MODE_OFF) {
            mode = ZH_F_OFF;
        } else if (v->mode == HM_MODE_FROST) {
            mode = ZH_F_FROST;
            set = v->frost_temp;
        } else if (v->comfort_days) {
            set = zone_comfort_at(v->comfort[zone_prog_day(v->comfort_days, wday)], minute);
        }
        if (heat ? t > set + 0.2 : t < set - 0.3) {
            heat = !heat;
        }
        t += (heat ? gain : 0.0) - (t - outside(now)) * loss;
        /* The living room's stat was off the bus for 90 minutes yesterday;
         * the kitchen has not answered for two days; the conservatory's air
         * sensor failed three hours ago. */
        if (v->cfg.addr == 1 && ago > 25 * 3600u && ago < 26 * 3600u + 1800u) {
            continue;
        }
        if (v->cfg.addr == 2 && ago < 2 * 86400u) {
            continue;
        }
        if (z) {
            const bool no_sensor = v->cfg.addr == 12 && ago < 3 * 3600u;
            zh_feed(z, now, no_sensor ? ZH_ABSENT : (int16_t)lround((t + shift) * 10.0), (uint8_t)set, mode, heat);
        }
    }
    return t;
}

void fake_hist_load(const zone_view_t *views, const bool *used)
{
    for (int i = 0; i < HM_SCHED_MAX_STATS; i++) {
        free(s_h[i]);
        s_h[i] = NULL;
        if (!used[i]) {
            continue;
        }
        s_h[i] = malloc(sizeof *s_h[i]);
        zh_init(s_h[i]);
        const zone_view_t *v = &views[i];
        /* Land on the reading the zone shows now. */
        const double end = simulate(v, NULL, 0.0);
        const double shift = (v->room_t10 > 0 ? v->room_t10 : 180) / 10.0 - end;
        simulate(v, s_h[i], shift);
    }
    s_ver++;
}

static zh_stat_t *hist(uint8_t addr)
{
    if (addr < 1 || addr > HM_SCHED_MAX_STATS || !(zone_store_list() & (1u << (addr - 1)))) {
        return NULL;
    }
    if (!s_h[addr - 1]) {
        s_h[addr - 1] = malloc(sizeof *s_h[addr - 1]);
        zh_init(s_h[addr - 1]);
    }
    zh_advance(s_h[addr - 1], NOW);
    return s_h[addr - 1];
}

bool zone_store_hist_day(uint8_t addr, zh_sample_t *out, size_t n, zone_hist_info_t *info)
{
    zh_stat_t *z = hist(addr);
    if (!z) {
        return false;
    }
    zh_day_series(z, out, n);
    if (info) {
        info->wall = true;
        info->now = NOW;
    }
    return true;
}

bool zone_store_hist_hours(uint8_t addr, zh_hour_t *out, size_t n, zone_hist_info_t *info)
{
    zh_stat_t *z = hist(addr);
    if (!z) {
        return false;
    }
    zh_hour_series(z, out, n);
    if (info) {
        info->wall = true;
        info->now = NOW;
    }
    return true;
}

uint32_t zone_store_hist_version(void) { return s_ver; }

void zone_store_hist_clear(uint8_t addr)
{
    for (int i = 0; i < HM_SCHED_MAX_STATS; i++) {
        if (s_h[i] && (addr == 0 || i == addr - 1)) {
            zh_init(s_h[i]);
        }
    }
    s_ver++;
}

void zone_store_hist_status(zone_hist_status_t *out)
{
    memset(out, 0, sizeof *out);
    out->mounted = out->wall = true;
}

int zone_store_hist_save_all(void) { return 0; }

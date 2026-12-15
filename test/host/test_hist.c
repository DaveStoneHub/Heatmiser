/* SPDX-License-Identifier: Apache-2.0 */
/* Host tests for the room temperature history (zone_hist.c). */
#include <stdlib.h>
#include <string.h>

#include "test_util.h"
#include "zone_hist.h"

/* 12 Dec 2026 12:00:00 UTC: on a 5-minute and an hour boundary. */
#define T0 1797076800u

static zh_stat_t *new_stat(void)
{
    zh_stat_t *z = malloc(sizeof *z);
    zh_init(z);
    return z;
}

/* Poll every 10 s from t for secs seconds at temperature t10. */
static uint32_t polls(zh_stat_t *z, uint32_t t, uint32_t secs, int16_t t10, uint8_t set, bool heating)
{
    for (uint32_t s = 0; s < secs; s += 10) {
        zh_feed(z, t + s, t10, set, 0, heating);
    }
    return t + secs;
}

static void test_averaging(void)
{
    zh_stat_t *z = new_stat();
    CHECK_EQ(T0 % ZH_HOUR_S, 0);
    /* 30 polls in one slot: 15 at 20.0, 15 at 21.0, heating for 10 of them. */
    for (int i = 0; i < 30; i++) {
        zh_feed(z, T0 + (uint32_t)i * 10, i < 15 ? 200 : 210, 21, 0, i < 10);
    }
    zh_sample_t s[2];
    zh_day_series(z, s, 2);
    CHECK_EQ(s[1].t10, 205);                     /* the slot in progress, so far */
    CHECK_EQ(s[1].set, 21);
    CHECK_EQ(s[1].flags & ZH_F_HEAT_MASK, 5);    /* 10/30 of 16, rounded */
    CHECK(s[0].flags & ZH_F_NODATA);             /* before the first poll */

    /* One odd reading does not spike the average. */
    zh_feed(z, T0 + 299, 400, 21, 0, false);
    zh_day_series(z, s, 1);
    CHECK_EQ(s[0].t10, 211);                     /* (3075 + 400) / 31 = 112.1 -> 211 */

    /* The next slot closes it. */
    zh_feed(z, T0 + 300, 190, 21, 0, false);
    zh_day_series(z, s, 2);
    CHECK_EQ(s[0].t10, 211);
    CHECK_EQ(s[1].t10, 190);
    CHECK_EQ(z->day_end, (T0 + 300) / ZH_DAY_SLOT_S);

    /* Rounding: 20.05 rounds away from zero, and below zero too. */
    zh_init(z);
    zh_feed(z, T0, 200, 20, 0, false);
    zh_feed(z, T0 + 10, 201, 20, 0, false);
    zh_day_series(z, s, 1);
    CHECK_EQ(s[0].t10, 201);
    zh_init(z);
    zh_feed(z, T0, -20, 5, 0, false);
    zh_feed(z, T0 + 10, -21, 5, 0, false);
    zh_day_series(z, s, 1);
    CHECK_EQ(s[0].t10, -21);

    /* Modes: off records no target; frost records the frost temperature. */
    zh_init(z);
    zh_feed(z, T0, 180, 21, ZH_F_OFF, false);
    zh_feed(z, T0 + 300, 180, 7, ZH_F_FROST, false);
    zh_feed(z, T0 + 600, 180, 21, 0, false);
    zh_sample_t m[3];
    zh_day_series(z, m, 3);
    CHECK_EQ(m[0].set, 0);
    CHECK(m[0].flags & ZH_F_OFF);
    CHECK_EQ(m[1].set, 7);
    CHECK(m[1].flags & ZH_F_FROST);
    CHECK(!(m[2].flags & (ZH_F_FROST | ZH_F_OFF)));
    free(z);
}

static void test_gaps(void)
{
    zh_stat_t *z = new_stat();
    uint32_t t = polls(z, T0, 600, 200, 20, false);   /* two slots */
    /* Offline for 20 minutes: no polls at all. */
    t += 1200;
    t = polls(z, t, 300, 210, 20, false);
    zh_advance(z, t);                                 /* close the last one */
    zh_sample_t s[8];
    zh_day_series(z, s, 8);
    /* Slots: [0][1] at 20.0, [2..5] none, [6] 21.0, [7] in progress (empty). */
    CHECK_EQ(s[0].t10, 200);
    CHECK_EQ(s[1].t10, 200);
    for (int i = 2; i <= 5; i++) {
        CHECK_EQ(s[i].t10, ZH_ABSENT);
        CHECK(s[i].flags & ZH_F_NODATA);
    }
    CHECK_EQ(s[6].t10, 210);
    CHECK(s[7].flags & ZH_F_NODATA);

    /* A stat with no room sensor answers, but has no reading: a gap that is
     * not "no data" (the heating still shows). */
    zh_init(z);
    polls(z, T0, 300, ZH_ABSENT, 20, true);
    zh_advance(z, T0 + 300);
    zh_day_series(z, s, 2);
    CHECK_EQ(s[0].t10, ZH_ABSENT);
    CHECK(!(s[0].flags & ZH_F_NODATA));
    CHECK_EQ(s[0].flags & ZH_F_HEAT_MASK, ZH_F_HEAT_FULL);

    /* Longer than the day ring: everything before is gone. */
    zh_init(z);
    polls(z, T0, 300, 200, 20, false);
    zh_advance(z, T0 + 2 * 86400);
    zh_sample_t all[ZH_DAY_N];
    zh_day_series(z, all, ZH_DAY_N);
    for (size_t i = 0; i < ZH_DAY_N; i++) {
        CHECK_EQ(all[i].t10, ZH_ABSENT);
    }
    /* ...but the hour it was in is still in the month ring. */
    zh_hour_t h[ZH_HOUR_N];
    zh_hour_series(z, h, ZH_HOUR_N);
    CHECK_EQ(h[ZH_HOUR_N - 1 - 48].avg, 200);
    CHECK_EQ(h[ZH_HOUR_N - 1 - 47].avg, ZH_ABSENT);

    /* Silent for more than 30 days: the month ring empties too. */
    zh_advance(z, T0 + 40 * 86400);
    zh_hour_series(z, h, ZH_HOUR_N);
    int any = 0;
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        any += h[i].avg != ZH_ABSENT;
    }
    CHECK_EQ(any, 0);
    CHECK(!zh_has_data(z));
    free(z);
}

static void test_hours(void)
{
    zh_stat_t *z = new_stat();
    /* One hour: slots at 19.0, 19.5, ... rising, heating the first half. */
    for (int k = 0; k < 12; k++) {
        polls(z, T0 + (uint32_t)k * 300, 300, (int16_t)(190 + k * 5), 21, k < 6);
    }
    zh_hour_t now;
    zh_hour_from_day(z, T0 / ZH_HOUR_S, &now);      /* the hour so far, with the slot in progress */
    CHECK_EQ(now.min, 190);
    CHECK_EQ(now.max, 245);
    CHECK_EQ(now.avg, 218);                         /* 217.5 rounded */
    CHECK_EQ(now.heat, 50);
    CHECK_EQ(now.set, 21);

    zh_advance(z, T0 + ZH_HOUR_S);                  /* the hour ends */
    CHECK_EQ(z->hour_end, T0 / ZH_HOUR_S + 1);
    const zh_hour_t *b = &z->hour[(T0 / ZH_HOUR_S) % ZH_HOUR_N];
    CHECK_EQ(b->min, 190);
    CHECK_EQ(b->avg, 218);
    CHECK_EQ(b->max, 245);
    CHECK_EQ(b->heat, 50);

    zh_hour_t s[3];
    zh_hour_series(z, s, 3);
    CHECK_EQ(s[0].avg, ZH_ABSENT);
    CHECK_EQ(s[1].avg, 218);
    CHECK_EQ(s[2].avg, ZH_ABSENT);                  /* the new hour, nothing yet */

    zh_summary_t sum;
    zh_hour_summary(s, 3, &sum);
    CHECK_EQ(sum.min, 190);
    CHECK_EQ(sum.max, 245);
    CHECK_EQ(sum.heat_min, 30);
    CHECK_EQ(sum.data_min, 60);

    zh_sample_t d[ZH_DAY_N];
    zh_day_series(z, d, ZH_DAY_N);
    zh_day_summary(d, ZH_DAY_N, &sum);
    CHECK_EQ(sum.min, 190);
    CHECK_EQ(sum.max, 245);
    CHECK_EQ(sum.heat_min, 30);
    CHECK_EQ(sum.data_min, 60);
    free(z);
}

static void test_clock_sync(void)
{
    /* Before SNTP the bridge counts seconds since boot (plus a base). 47
     * minutes of polls at 20.0 then 21.0, then the clock is set. */
    const uint32_t up0 = 100000000u + 17;           /* not on a slot boundary */
    zh_stat_t *z = new_stat();
    uint32_t t = polls(z, up0, 1500, 200, 20, false);
    t = polls(z, t, 1320, 210, 20, true);
    /* The same instant is T0 + 7 min 40 s on the wall clock. */
    const uint32_t utc = T0 + 460;
    const int64_t offset = (int64_t)utc - (int64_t)t;
    zh_rebase(z, offset, utc);
    CHECK_EQ(z->day_end, utc / ZH_DAY_SLOT_S);
    CHECK_EQ(z->hour_end, utc / ZH_HOUR_S);

    /* Samples landed on wall-clock 5-minute slots, newest just before now:
     * nothing in the future, nothing lost but the overlap. */
    zh_sample_t s[ZH_DAY_N];
    zh_day_series(z, s, ZH_DAY_N);
    int n = 0, warm = 0;
    for (size_t i = 0; i < ZH_DAY_N - 1; i++) {
        if (s[i].t10 != ZH_ABSENT) {
            n++;
            warm += s[i].t10 == 210;
        }
    }
    CHECK(n >= 8 && n <= 10);
    CHECK(warm >= 3);
    CHECK_EQ(s[ZH_DAY_N - 2].t10, 210);
    /* The slot that was in progress carries on. */
    CHECK_EQ(s[ZH_DAY_N - 1].t10, 210);
    CHECK_EQ(s[ZH_DAY_N - 1].flags & ZH_F_HEAT_MASK, ZH_F_HEAT_FULL);
    /* The hour before is rebuilt from the moved samples. */
    zh_hour_t h[2];
    zh_hour_series(z, h, 2);
    CHECK(h[0].avg != ZH_ABSENT);
    CHECK_EQ(h[0].min, 200);
    CHECK_EQ(h[0].max, 210);

    /* Polls carry on, on the wall clock. */
    polls(z, utc, 600, 220, 20, false);
    zh_day_series(z, s, 3);
    CHECK_EQ(s[1].t10, 220);

    /* A rebase of an empty history just starts it at now. */
    zh_init(z);
    zh_rebase(z, offset, utc);
    CHECK(z->started);
    CHECK_EQ(z->day_end, utc / ZH_DAY_SLOT_S);
    free(z);
}

static void test_clock_back(void)
{
    zh_stat_t *z = new_stat();
    uint32_t t = polls(z, T0, 3 * 3600, 200, 20, false);
    /* A small correction across a slot boundary keeps the slot in progress. */
    const uint32_t end = z->day_end;
    zh_feed(z, t - 20, 200, 20, 0, false);
    CHECK_EQ(z->day_end, end);
    /* A big jump back (1 hour) drops what now lies in the future. */
    zh_advance(z, t - 3600);
    CHECK_EQ(z->day_end, (t - 3600) / ZH_DAY_SLOT_S);
    CHECK_EQ(z->hour_end, (t - 3600) / ZH_HOUR_S);
    zh_sample_t s[ZH_DAY_N];
    zh_day_series(z, s, ZH_DAY_N);
    CHECK_EQ(s[ZH_DAY_N - 2].t10, 200);             /* the past stays */
    for (uint32_t i = 0; i < 3600 / ZH_DAY_SLOT_S; i++) {
        CHECK(z->day[(z->day_end + i) % ZH_DAY_N].flags & ZH_F_NODATA);
    }
    /* Time moves on again from there without trouble. */
    polls(z, t - 3600, 3600, 190, 20, false);
    zh_day_series(z, s, 2);
    CHECK_EQ(s[0].t10, 190);
    free(z);
}

static void test_file(void)
{
    zh_stat_t *z = new_stat();
    uint32_t t = T0;
    for (int k = 0; k < 30; k++) {
        t = polls(z, t, 300, (int16_t)(180 + k), (uint8_t)(18 + k % 3), k % 2);
    }
    zh_advance(z, t);
    static uint8_t buf[ZH_FILE_SIZE + 4];
    CHECK_EQ(ZH_FILE_SIZE, 6930);
    const size_t len = zh_encode(z, 7, buf, sizeof buf);
    CHECK_EQ(len, ZH_FILE_SIZE);
    CHECK(memcmp(buf, "HMHI", 4) == 0);
    CHECK_EQ(buf[4], ZH_FILE_VERSION);
    CHECK_EQ(buf[5], 7);
    CHECK_EQ(buf[6], 5);
    CHECK_EQ(buf[7], 30);
    CHECK_EQ(buf[8] | (buf[9] << 8) | (buf[10] << 16) | ((uint32_t)buf[11] << 24), z->day_end);

    zh_stat_t *y = new_stat();
    CHECK_EQ(zh_decode(buf, len, 7, y), 0);
    CHECK_EQ(y->day_end, z->day_end);
    CHECK_EQ(y->hour_end, z->hour_end);
    CHECK(memcmp(y->day, z->day, sizeof y->day) == 0);
    CHECK(memcmp(y->hour, z->hour, sizeof y->hour) == 0);

    /* Rejected: another stat's file, a damaged one, a short one, an unknown version. */
    CHECK_EQ(zh_decode(buf, len, 8, y), -1);
    buf[100] ^= 1;
    CHECK_EQ(zh_decode(buf, len, 7, y), -1);
    buf[100] ^= 1;
    CHECK_EQ(zh_decode(buf, len - 1, 7, y), -1);
    buf[4] = 2;
    CHECK_EQ(zh_decode(buf, len, 7, y), -1);
    buf[4] = ZH_FILE_VERSION;
    CHECK_EQ(zh_decode(NULL, len, 7, y), -1);
    CHECK_EQ(zh_encode(z, 7, buf, len - 1), 0);     /* too small */
    zh_init(y);
    CHECK_EQ(zh_encode(y, 7, buf, sizeof buf), 0);  /* nothing yet */
    free(y);
    free(z);
}

static void test_restart(void)
{
    /* Two days of history saved at T0 + 2 days. */
    zh_stat_t *z = new_stat();
    uint32_t t = T0;
    for (int k = 0; k < 2 * 288; k++) {
        t = polls(z, t, 300, (int16_t)(190 + (k % 20)), 20, false);
    }
    zh_advance(z, t);
    static uint8_t buf[ZH_FILE_SIZE];
    CHECK_EQ(zh_encode(z, 3, buf, sizeof buf), ZH_FILE_SIZE);
    zh_stat_t *saved = new_stat();
    CHECK_EQ(zh_decode(buf, sizeof buf, 3, saved), 0);

    /* The bridge is off for 2 hours, then restarts and has 30 minutes of
     * polls before the clock is set. */
    const uint32_t back = t + 2 * 3600;
    zh_stat_t *live = new_stat();
    uint32_t up = 100000000u;
    up = polls(live, up, 1800, 230, 20, false);
    zh_rebase(live, (int64_t)(back + 1800) - (int64_t)up, back + 1800);
    zh_merge(live, saved);

    zh_sample_t s[ZH_DAY_N];
    zh_day_series(live, s, ZH_DAY_N);
    /* Newest: the 30 minutes since the restart. Before them, the 2 hours off.
     * Before that, the saved day. */
    CHECK_EQ(s[ZH_DAY_N - 2].t10, 230);
    const size_t off_end = ZH_DAY_N - 1 - 6;        /* the 6 slots since the restart */
    int gaps = 0;
    for (size_t i = off_end - 24; i < off_end; i++) {
        gaps += s[i].t10 == ZH_ABSENT;
    }
    CHECK(gaps >= 23);
    CHECK(s[off_end - 30].t10 != ZH_ABSENT);        /* from the file */

    zh_hour_t h[ZH_HOUR_N];
    zh_hour_series(live, h, ZH_HOUR_N);
    int hours = 0;
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        hours += h[i].avg != ZH_ABSENT;
    }
    CHECK(hours >= 48 && hours <= 50);              /* both saved days and the new half hour */

    /* A saved file from the "future" (the clock went back a day) is dropped:
     * nothing after now comes in. */
    zh_stat_t *early = new_stat();
    zh_advance(early, T0 + 3600);
    zh_merge(early, saved);
    zh_day_series(early, s, ZH_DAY_N);
    for (size_t i = 0; i < ZH_DAY_N; i++) {
        CHECK_EQ(s[i].t10, ZH_ABSENT);
    }
    /* A file older than 30 days adds nothing either. */
    zh_stat_t *late = new_stat();
    zh_advance(late, t + 40 * 86400);
    zh_merge(late, saved);
    CHECK(!zh_has_data(late));
    free(late);
    free(early);
    free(live);
    free(saved);
    free(z);
}

void test_hist_all(void)
{
    test_averaging();
    test_gaps();
    test_hours();
    test_clock_sync();
    test_clock_back();
    test_file();
    test_restart();
}

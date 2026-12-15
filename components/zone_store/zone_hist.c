/* SPDX-License-Identifier: Apache-2.0 */
/* Room temperature history for one zone: see zone_hist.h. */
#include "zone_hist.h"

#include <string.h>

static const zh_sample_t NO_SAMPLE = { ZH_ABSENT, 0, ZH_F_NODATA };
static const zh_hour_t NO_HOUR = { ZH_ABSENT, ZH_ABSENT, ZH_ABSENT, 0, 0 };

/* A clock that steps back by no more than this stays in the slot it was in. */
#define BACK_SLACK_S 60

static int16_t div_round(int32_t sum, int32_t n)
{
    return (int16_t)(sum >= 0 ? (sum + n / 2) / n : -((-sum + n / 2) / n));
}

static void acc_reset(zh_stat_t *z)
{
    z->acc_sum = 0;
    z->acc_n = z->acc_polls = z->acc_heat = 0;
    z->acc_set = 0;
    z->acc_mode = 0;
}

void zh_init(zh_stat_t *z)
{
    memset(z, 0, sizeof *z);
    for (size_t i = 0; i < ZH_DAY_N; i++) {
        z->day[i] = NO_SAMPLE;
    }
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        z->hour[i] = NO_HOUR;
    }
}

/* The slot being averaged, as a sample. */
static zh_sample_t acc_sample(const zh_stat_t *z)
{
    zh_sample_t s = NO_SAMPLE;
    if (z->acc_polls) {
        s.t10 = z->acc_n ? div_round(z->acc_sum, z->acc_n) : ZH_ABSENT;
        s.set = z->acc_set;
        s.flags = (uint8_t)(z->acc_mode |
                            ((z->acc_heat * ZH_F_HEAT_FULL + z->acc_polls / 2u) / z->acc_polls));
    }
    return s;
}

/* Is slot s one of the closed slots in the day ring? */
static bool day_has(const zh_stat_t *z, int64_t s)
{
    return z->started && s < (int64_t)z->day_end && (int64_t)z->day_end - s <= (int64_t)ZH_DAY_N && s >= 0;
}

static bool hour_has(const zh_stat_t *z, int64_t h)
{
    return z->started && h < (int64_t)z->hour_end && (int64_t)z->hour_end - h <= (int64_t)ZH_HOUR_N && h >= 0;
}

void zh_hour_from_day(const zh_stat_t *z, uint32_t hour, zh_hour_t *out)
{
    *out = NO_HOUR;
    int32_t sum = 0, n = 0, polled = 0, heat = 0;
    int16_t lo = INT16_MAX, hi = INT16_MIN;
    uint8_t set = 0;
    for (uint32_t k = 0; k < ZH_SLOTS_PER_H; k++) {
        const int64_t s = (int64_t)hour * ZH_SLOTS_PER_H + k;
        zh_sample_t v;
        if (z->started && s == (int64_t)z->day_end) {
            v = acc_sample(z);
        } else if (day_has(z, s)) {
            v = z->day[s % ZH_DAY_N];
        } else {
            continue;
        }
        if (v.flags & ZH_F_NODATA) {
            continue;
        }
        polled++;
        heat += v.flags & ZH_F_HEAT_MASK;
        set = v.set;
        if (v.t10 != ZH_ABSENT) {
            sum += v.t10;
            n++;
            lo = v.t10 < lo ? v.t10 : lo;
            hi = v.t10 > hi ? v.t10 : hi;
        }
    }
    if (polled) {
        out->heat = (uint8_t)((heat * 100 + polled * 8) / (polled * 16));
        out->set = set;
    }
    if (n) {
        out->min = lo;
        out->max = hi;
        out->avg = div_round(sum, n);
    }
}

/* The clock went back to slot `slot` (before day_end): what lay after it
 * is in the future now, so it goes. */
static void step_back(zh_stat_t *z, uint32_t slot)
{
    const uint32_t n = z->day_end - slot;
    for (uint32_t i = 0; i < n && i < ZH_DAY_N; i++) {
        z->day[(slot + i) % ZH_DAY_N] = NO_SAMPLE;
    }
    z->day_end = slot;
    acc_reset(z);
    const uint32_t h = slot / ZH_SLOTS_PER_H;
    for (uint32_t i = 0; h + i < z->hour_end && i < ZH_HOUR_N; i++) {
        z->hour[(h + i) % ZH_HOUR_N] = NO_HOUR;
    }
    z->hour_end = h;
}

void zh_advance(zh_stat_t *z, uint32_t now)
{
    const uint32_t slot = now / ZH_DAY_SLOT_S;
    if (!z->started) {
        z->started = true;
        z->day_end = slot;
        z->hour_end = slot / ZH_SLOTS_PER_H;
        acc_reset(z);
        return;
    }
    if (slot == z->day_end) {
        return;
    }
    if (slot < z->day_end) {
        if ((uint64_t)z->day_end * ZH_DAY_SLOT_S - now <= BACK_SLACK_S) {
            return; /* a small correction: stay in the slot in progress */
        }
        step_back(z, slot);
        return;
    }
    /* Close the slot in progress. */
    z->day[z->day_end % ZH_DAY_N] = acc_sample(z);
    z->day_end++;
    acc_reset(z);
    /* Close every hour that has ended, before any gap is written over the
     * ring: slots from day_end on count as empty. */
    const uint32_t h = slot / ZH_SLOTS_PER_H;
    if (h - z->hour_end > ZH_HOUR_N) {
        for (size_t i = 0; i < ZH_HOUR_N; i++) {
            z->hour[i] = NO_HOUR;
        }
        z->hour_end = h - ZH_HOUR_N;
    }
    while (z->hour_end < h) {
        zh_hour_from_day(z, z->hour_end, &z->hour[z->hour_end % ZH_HOUR_N]);
        z->hour_end++;
    }
    /* A gap for every slot with no polls. */
    for (uint32_t i = 0; z->day_end + i < slot && i < ZH_DAY_N; i++) {
        z->day[(z->day_end + i) % ZH_DAY_N] = NO_SAMPLE;
    }
    z->day_end = slot;
}

void zh_feed(zh_stat_t *z, uint32_t now, int16_t t10, uint8_t set, uint8_t mode, bool heating)
{
    zh_advance(z, now);
    if (z->acc_polls == UINT16_MAX) {
        return;
    }
    z->acc_polls++;
    if (heating) {
        z->acc_heat++;
    }
    if (t10 != ZH_ABSENT) {
        z->acc_sum += t10;
        z->acc_n++;
    }
    z->acc_set = (mode & ZH_F_OFF) ? 0 : set;
    z->acc_mode = mode & (ZH_F_FROST | ZH_F_OFF);
}

void zh_day_series(const zh_stat_t *z, zh_sample_t *out, size_t n)
{
    if (n > ZH_DAY_N) {
        n = ZH_DAY_N;
    }
    for (size_t i = 0; i < n; i++) {
        const int64_t s = (int64_t)z->day_end - (int64_t)(n - 1) + (int64_t)i;
        if (z->started && s == (int64_t)z->day_end) {
            out[i] = acc_sample(z);
        } else {
            out[i] = day_has(z, s) ? z->day[s % ZH_DAY_N] : NO_SAMPLE;
        }
    }
}

void zh_hour_series(const zh_stat_t *z, zh_hour_t *out, size_t n)
{
    if (n > ZH_HOUR_N) {
        n = ZH_HOUR_N;
    }
    for (size_t i = 0; i < n; i++) {
        const int64_t h = (int64_t)z->hour_end - (int64_t)(n - 1) + (int64_t)i;
        if (z->started && h == (int64_t)z->hour_end) {
            zh_hour_from_day(z, z->hour_end, &out[i]);
        } else {
            out[i] = hour_has(z, h) ? z->hour[h % ZH_HOUR_N] : NO_HOUR;
        }
    }
}

static void reverse(zh_sample_t *a, size_t n)
{
    for (size_t i = 0; i < n / 2; i++) {
        const zh_sample_t t = a[i];
        a[i] = a[n - 1 - i];
        a[n - 1 - i] = t;
    }
}

void zh_rebase(zh_stat_t *z, int64_t offset, uint32_t now)
{
    if (!z->started) {
        zh_init(z);
        zh_advance(z, now);
        return;
    }
    /* A sample's middle moves from s*300+150 to s*300+150+offset, so every
     * slot moves by the same whole number of slots, k: turn the ring by k
     * (in place, no copy), then empty what came from outside the old window
     * or falls outside the new one. */
    const int64_t k = (offset + (int64_t)ZH_DAY_SLOT_S / 2 >= 0)
                          ? (offset + ZH_DAY_SLOT_S / 2) / (int64_t)ZH_DAY_SLOT_S
                          : -((-(offset + (int64_t)ZH_DAY_SLOT_S / 2) + ZH_DAY_SLOT_S - 1) / (int64_t)ZH_DAY_SLOT_S);
    const size_t r = (size_t)(((k % (int64_t)ZH_DAY_N) + ZH_DAY_N) % ZH_DAY_N);
    reverse(z->day, ZH_DAY_N);
    reverse(z->day, r);
    reverse(z->day + r, ZH_DAY_N - r);
    const int64_t old_end = z->day_end;
    const uint32_t slot = now / ZH_DAY_SLOT_S;
    z->day_end = slot;
    z->hour_end = slot / ZH_SLOTS_PER_H;
    for (uint32_t i = 1; i <= ZH_DAY_N; i++) {
        const int64_t ns = (int64_t)slot - i;
        const int64_t os = ns - k;
        if (os < 0 || os >= old_end || old_end - os > (int64_t)ZH_DAY_N || ns < 0) {
            z->day[((ns % (int64_t)ZH_DAY_N) + ZH_DAY_N) % ZH_DAY_N] = NO_SAMPLE;
        }
    }
    /* The slot that was in progress carries on in the one in progress now
     * (the acc fields are left as they are). Hours are rebuilt from the
     * moved samples; older ones were never on the wall clock. */
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        z->hour[i] = NO_HOUR;
    }
    for (uint32_t i = 1; i <= ZH_DAY_N / ZH_SLOTS_PER_H && i <= z->hour_end; i++) {
        const uint32_t h = z->hour_end - i;
        zh_hour_from_day(z, h, &z->hour[h % ZH_HOUR_N]);
    }
}

void zh_merge(zh_stat_t *z, const zh_stat_t *old)
{
    if (!z->started || !old->started) {
        return;
    }
    for (uint32_t i = 1; i <= ZH_DAY_N; i++) {
        const int64_t s = (int64_t)z->day_end - i;
        if (s < 0) {
            break;
        }
        zh_sample_t *v = &z->day[s % ZH_DAY_N];
        if ((v->flags & ZH_F_NODATA) && day_has(old, s)) {
            *v = old->day[s % ZH_DAY_N];
        }
    }
    for (uint32_t i = 1; i <= ZH_HOUR_N; i++) {
        const int64_t h = (int64_t)z->hour_end - i;
        if (h < 0) {
            break;
        }
        zh_hour_t *b = &z->hour[h % ZH_HOUR_N];
        if (i <= ZH_DAY_N / ZH_SLOTS_PER_H) {
            zh_hour_from_day(z, (uint32_t)h, b); /* the day samples may have filled in */
        }
        if (b->avg == ZH_ABSENT && b->heat == 0 && hour_has(old, h)) {
            *b = old->hour[h % ZH_HOUR_N];
        }
    }
}

bool zh_has_data(const zh_stat_t *z)
{
    if (z->acc_n) {
        return true;
    }
    for (size_t i = 0; i < ZH_DAY_N; i++) {
        if (z->day[i].t10 != ZH_ABSENT) {
            return true;
        }
    }
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        if (z->hour[i].avg != ZH_ABSENT) {
            return true;
        }
    }
    return false;
}

/* ---- file ----------------------------------------------------------------------- */

static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*p++ << 8);
        for (int i = 0; i < 8; i++) {
            c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
        }
    }
    return c;
}

static uint8_t *put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return p + 2;
}

static uint8_t *put32(uint8_t *p, uint32_t v)
{
    p = put16(p, (uint16_t)v);
    return put16(p, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static const uint8_t MAGIC[4] = { 'H', 'M', 'H', 'I' };

size_t zh_encode(const zh_stat_t *z, uint8_t addr, uint8_t *out, size_t cap)
{
    if (cap < ZH_FILE_SIZE || !z->started) {
        return 0;
    }
    uint8_t *p = out;
    memcpy(p, MAGIC, 4);
    p += 4;
    *p++ = ZH_FILE_VERSION;
    *p++ = addr;
    *p++ = (uint8_t)(ZH_DAY_SLOT_S / 60);
    *p++ = (uint8_t)(ZH_HOUR_N / 24);
    p = put32(p, z->day_end);
    p = put32(p, z->hour_end);
    for (size_t i = 0; i < ZH_DAY_N; i++) {
        p = put16(p, (uint16_t)z->day[i].t10);
        *p++ = z->day[i].set;
        *p++ = z->day[i].flags;
    }
    for (size_t i = 0; i < ZH_HOUR_N; i++) {
        p = put16(p, (uint16_t)z->hour[i].min);
        p = put16(p, (uint16_t)z->hour[i].avg);
        p = put16(p, (uint16_t)z->hour[i].max);
        *p++ = z->hour[i].heat;
        *p++ = z->hour[i].set;
    }
    p = put16(p, crc16(out, (size_t)(p - out)));
    return (size_t)(p - out);
}

int zh_decode(const uint8_t *in, size_t len, uint8_t addr, zh_stat_t *z)
{
    if (!in || len != ZH_FILE_SIZE || memcmp(in, MAGIC, 4) != 0 || in[4] != ZH_FILE_VERSION || in[5] != addr ||
        in[6] != ZH_DAY_SLOT_S / 60 || in[7] != ZH_HOUR_N / 24 || get16(in + len - 2) != crc16(in, len - 2)) {
        return -1;
    }
    const uint32_t day_end = get32(in + 8), hour_end = get32(in + 12);
    if (hour_end != day_end / ZH_SLOTS_PER_H) {
        return -1;
    }
    zh_init(z);
    z->started = true;
    z->day_end = day_end;
    z->hour_end = hour_end;
    const uint8_t *p = in + 16;
    for (size_t i = 0; i < ZH_DAY_N; i++, p += 4) {
        z->day[i].t10 = (int16_t)get16(p);
        z->day[i].set = p[2];
        z->day[i].flags = p[3];
    }
    for (size_t i = 0; i < ZH_HOUR_N; i++, p += 8) {
        z->hour[i].min = (int16_t)get16(p);
        z->hour[i].avg = (int16_t)get16(p + 2);
        z->hour[i].max = (int16_t)get16(p + 4);
        z->hour[i].heat = p[6] > 100 ? 100 : p[6];
        z->hour[i].set = p[7];
    }
    return 0;
}

/* ---- summaries ------------------------------------------------------------------- */

void zh_day_summary(const zh_sample_t *s, size_t n, zh_summary_t *out)
{
    memset(out, 0, sizeof *out);
    out->min = out->max = ZH_ABSENT;
    uint32_t heat16 = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i].t10 != ZH_ABSENT) {
            if (out->min == ZH_ABSENT || s[i].t10 < out->min) {
                out->min = s[i].t10;
            }
            if (out->max == ZH_ABSENT || s[i].t10 > out->max) {
                out->max = s[i].t10;
            }
            out->data_min += ZH_DAY_SLOT_S / 60;
        }
        if (!(s[i].flags & ZH_F_NODATA)) {
            heat16 += s[i].flags & ZH_F_HEAT_MASK;
        }
    }
    out->heat_min = (heat16 * (ZH_DAY_SLOT_S / 60) + ZH_F_HEAT_FULL / 2) / ZH_F_HEAT_FULL;
}

void zh_hour_summary(const zh_hour_t *h, size_t n, zh_summary_t *out)
{
    memset(out, 0, sizeof *out);
    out->min = out->max = ZH_ABSENT;
    uint32_t heat = 0;
    for (size_t i = 0; i < n; i++) {
        if (h[i].avg != ZH_ABSENT) {
            if (out->min == ZH_ABSENT || h[i].min < out->min) {
                out->min = h[i].min;
            }
            if (out->max == ZH_ABSENT || h[i].max > out->max) {
                out->max = h[i].max;
            }
            out->data_min += 60;
        }
        heat += h[i].heat;
    }
    out->heat_min = (heat * 60 + 50) / 100;
}

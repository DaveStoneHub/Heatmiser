/* SPDX-License-Identifier: Apache-2.0 */
#include "weblog_ring.h"

#include <string.h>

void wl_ring_init(wl_ring_t *r, char *buf, size_t cap)
{
    r->buf = buf;
    r->cap = cap;
    r->head = 0;
    r->tail = 0;
}

static char at(const wl_ring_t *r, uint64_t off)
{
    return r->buf[off % r->cap];
}

/* Drop the oldest line. */
static void drop_line(wl_ring_t *r)
{
    while (r->tail < r->head) {
        if (at(r, r->tail++) == '\n') {
            return;
        }
    }
}

static void put(wl_ring_t *r, const char *s, size_t n)
{
    size_t pos = (size_t)(r->head % r->cap);
    size_t first = r->cap - pos < n ? r->cap - pos : n;
    memcpy(r->buf + pos, s, first);
    memcpy(r->buf, s + first, n - first);
    r->head += n;
}

void wl_ring_put_line(wl_ring_t *r, const char *s, size_t n)
{
    if (!r->buf || r->cap < 8) {
        return;
    }
    if (n > r->cap / 4) {
        n = r->cap / 4;
    }
    while (r->head - r->tail + n + 1 > r->cap) {
        drop_line(r);
    }
    put(r, s, n);
    put(r, "\n", 1);
}

size_t wl_ring_read(const wl_ring_t *r, uint64_t from, char *out, size_t cap, uint64_t *next, bool *lost)
{
    *lost = false;
    if (from < r->tail || from > r->head) {
        *lost = from != 0 || r->tail != 0;
        from = r->tail;
    }
    uint64_t avail = r->head - from;
    size_t n = avail < cap ? (size_t)avail : cap;
    /* Whole lines only: stop after the last newline that fits. */
    while (n && at(r, from + n - 1) != '\n') {
        n--;
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = at(r, from + i);
    }
    *next = from + n;
    return n;
}

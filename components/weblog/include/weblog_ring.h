/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The web console's log history: whole lines of text in a fixed circular
 * buffer, oldest lines dropped to make room. Plain C with no ESP-IDF
 * dependencies, so the host tests can run it; weblog.c adds the locking.
 *
 * Every byte ever written has an absolute offset (a uint64_t, so it never
 * wraps). A reader asks for everything from the offset it last saw and gets
 * back whole lines and the offset to ask for next.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char    *buf;
    size_t   cap;
    uint64_t head; /* offset just past the newest byte */
    uint64_t tail; /* offset of the oldest byte kept: always the start of a line */
} wl_ring_t;

void wl_ring_init(wl_ring_t *r, char *buf, size_t cap);

/* Append one line (no newline in it; one is added). A line longer than
 * cap / 4 is cut short. */
void wl_ring_put_line(wl_ring_t *r, const char *s, size_t n);

/*
 * Copy whole lines from offset 'from' into out (at most cap bytes, no NUL
 * added) and return the number of bytes copied. *next is the offset to ask
 * for next time. *lost is set when 'from' was no longer held (dropped to
 * make room, or from before a restart) so reading began at the oldest line.
 */
size_t wl_ring_read(const wl_ring_t *r, uint64_t from, char *out, size_t cap, uint64_t *next, bool *lost);

#ifdef __cplusplus
}
#endif

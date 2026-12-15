/* SPDX-License-Identifier: Apache-2.0 */
/* The web console's log history (components/weblog/weblog_ring.c). */
#include <stdio.h>
#include <string.h>

#include "test_util.h"
#include "weblog_ring.h"

static void put(wl_ring_t *r, const char *s)
{
    wl_ring_put_line(r, s, strlen(s));
}

static void test_empty(void)
{
    char buf[64], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    uint64_t next = 99;
    bool lost = true;
    CHECK_EQ(wl_ring_read(&r, 0, out, sizeof out, &next, &lost), 0);
    CHECK_EQ(next, 0);
    CHECK(!lost);
}

static void test_read_from(void)
{
    char buf[64], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    put(&r, "one");
    put(&r, "two");
    uint64_t next;
    bool lost;
    size_t n = wl_ring_read(&r, 0, out, sizeof out, &next, &lost);
    CHECK_EQ(n, 8);
    CHECK(!memcmp(out, "one\ntwo\n", 8));
    CHECK_EQ(next, 8);
    CHECK(!lost);
    /* Nothing new: nothing returned, same offset. */
    CHECK_EQ(wl_ring_read(&r, next, out, sizeof out, &next, &lost), 0);
    CHECK_EQ(next, 8);
    put(&r, "three");
    n = wl_ring_read(&r, next, out, sizeof out, &next, &lost);
    CHECK_EQ(n, 6);
    CHECK(!memcmp(out, "three\n", 6));
    CHECK_EQ(next, 14);
}

static void test_whole_lines_only(void)
{
    char buf[64], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    put(&r, "aaaa");
    put(&r, "bbbb");
    uint64_t next;
    bool lost;
    /* Room for 7 bytes: only the first line (5 bytes) fits whole. */
    CHECK_EQ(wl_ring_read(&r, 0, out, 7, &next, &lost), 5);
    CHECK_EQ(next, 5);
    CHECK_EQ(wl_ring_read(&r, next, out, 7, &next, &lost), 5);
    CHECK(!memcmp(out, "bbbb\n", 5));
    CHECK_EQ(next, 10);
}

static void test_wrap_drops_oldest(void)
{
    char buf[32], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    char line[8];
    for (int i = 0; i < 20; i++) {
        snprintf(line, sizeof line, "line%02d", i); /* 7 bytes with the newline */
        put(&r, line);
    }
    CHECK_EQ(r.head, 140);
    CHECK(r.head - r.tail <= sizeof buf);
    uint64_t next;
    bool lost;
    /* An offset that has been dropped starts at the oldest line kept. */
    size_t n = wl_ring_read(&r, 0, out, sizeof out, &next, &lost);
    CHECK(lost);
    CHECK_EQ(n, 28); /* four lines of 7 fit in 32 bytes */
    CHECK(!memcmp(out, "line16\nline17\nline18\nline19\n", 28));
    CHECK_EQ(next, 140);
    /* The newest lines are still read in order across the wrap. */
    put(&r, "line20");
    n = wl_ring_read(&r, next, out, sizeof out, &next, &lost);
    CHECK(!lost);
    CHECK_EQ(n, 7);
    CHECK(!memcmp(out, "line20\n", 7));
}

static void test_restart_offset(void)
{
    char buf[64], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    put(&r, "fresh");
    uint64_t next;
    bool lost;
    /* A browser still holding an offset from before a restart. */
    size_t n = wl_ring_read(&r, 5000, out, sizeof out, &next, &lost);
    CHECK(lost);
    CHECK_EQ(n, 6);
    CHECK_EQ(next, 6);
}

static void test_long_line_cut(void)
{
    char buf[64], out[64];
    wl_ring_t r;
    wl_ring_init(&r, buf, sizeof buf);
    char big[100];
    memset(big, 'x', sizeof big);
    wl_ring_put_line(&r, big, sizeof big);
    uint64_t next;
    bool lost;
    CHECK_EQ(wl_ring_read(&r, 0, out, sizeof out, &next, &lost), 17); /* cap/4 + newline */
    CHECK_EQ(out[16], '\n');
}

void test_weblog_all(void)
{
    test_empty();
    test_read_from();
    test_whole_lines_only();
    test_wrap_drops_oldest();
    test_restart_offset();
    test_long_line_cut();
}

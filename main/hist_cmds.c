/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The 'history' console command: the room temperature history, for bench
 * checks.
 *   history                         status: storage, clock, files saved
 *   history <addr> [day|week|month] the samples, oldest first
 *   history clear <addr>|all        forget it, in memory and on flash
 *   history save                    write every zone's file now
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bench.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "zone_store.h"

static void fmt_t10(char *buf, size_t cap, int16_t t)
{
    if (t == ZH_ABSENT) {
        snprintf(buf, cap, "  -- ");
    } else {
        snprintf(buf, cap, "%s%2d.%d", t < 0 ? "-" : " ", abs(t) / 10, abs(t) % 10);
    }
}

/* "Sat 12 Dec 14:05", or "-23:55" (hours:minutes ago) before the clock is set. */
static void fmt_when(char *buf, size_t cap, const zone_hist_info_t *info, uint32_t t)
{
    if (info->wall) {
        time_t tt = (time_t)t;
        struct tm tm;
        localtime_r(&tt, &tm);
        strftime(buf, cap, "%a %d %b %H:%M", &tm);
    } else {
        const uint32_t ago = (info->now - t) / 60;
        snprintf(buf, cap, "-%02" PRIu32 ":%02" PRIu32 " ago", ago / 60, ago % 60);
    }
}

static void print_status(void)
{
    zone_hist_status_t st;
    zone_store_hist_status(&st);
    printf("History: storage %s", st.mounted ? "mounted" : "NOT mounted (RAM only)");
    if (st.mounted) {
        printf(", %" PRIu32 " of %" PRIu32 " KB used", st.fs_used / 1024, st.fs_total / 1024);
    }
    printf("\nClock %s; %" PRIu32 " file(s) saved since boot, %" PRIu32 " failed; %" PRIu32
           " zone(s) read back at the clock sync\n",
           st.wall ? "set: history on the wall clock and saved hourly" : "NOT set: history since boot, not saved",
           st.saves, st.save_errors, st.loaded);
    printf("Each zone: %u x %u min for 24 h, %u x 1 h for %u days\n", ZH_DAY_N, ZH_DAY_SLOT_S / 60, ZH_HOUR_N,
           ZH_HOUR_N / 24);
}

static int dump_day(uint8_t addr)
{
    zh_sample_t *s = heap_caps_malloc(ZH_DAY_N * sizeof *s, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    zone_hist_info_t info;
    if (!s || !zone_store_hist_day(addr, s, ZH_DAY_N, &info)) {
        free(s);
        printf("Stat %u is not a zone\n", addr);
        return 1;
    }
    const uint32_t first = (info.now / ZH_DAY_SLOT_S - (ZH_DAY_N - 1)) * ZH_DAY_SLOT_S;
    printf("Stat %u, 5-minute averages, oldest first (the last is still being averaged):\n", addr);
    printf("when                 room   set  heat  mode\n");
    for (uint32_t i = 0; i < ZH_DAY_N; i++) {
        /* A run of empty slots prints as one line. */
        uint32_t j = i;
        while (j < ZH_DAY_N && (s[j].flags & ZH_F_NODATA)) {
            j++;
        }
        char when[32], t[12];
        fmt_when(when, sizeof when, &info, first + i * ZH_DAY_SLOT_S);
        if (j > i) {
            printf("%-20s no reading for %" PRIu32 " min\n", when, (j - i) * (ZH_DAY_SLOT_S / 60));
            i = j - 1;
            continue;
        }
        fmt_t10(t, sizeof t, s[i].t10);
        const unsigned heat = (s[i].flags & ZH_F_HEAT_MASK) * 100u / ZH_F_HEAT_FULL;
        printf("%-20s %s  %3u  %3u%%  %s\n", when, t, s[i].set, heat,
               (s[i].flags & ZH_F_OFF) ? "off" : (s[i].flags & ZH_F_FROST) ? "frost" : "heat");
    }
    zh_summary_t sum;
    zh_day_summary(s, ZH_DAY_N, &sum);
    char lo[12], hi[12];
    fmt_t10(lo, sizeof lo, sum.min);
    fmt_t10(hi, sizeof hi, sum.max);
    printf("Low %s, high %s, heating %" PRIu32 " h %02" PRIu32 " min, readings for %" PRIu32 " h %02" PRIu32
           " min\n", lo, hi, sum.heat_min / 60, sum.heat_min % 60, sum.data_min / 60, sum.data_min % 60);
    free(s);
    return 0;
}

static int dump_hours(uint8_t addr, size_t n)
{
    zh_hour_t *h = heap_caps_malloc(n * sizeof *h, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    zone_hist_info_t info;
    if (!h || !zone_store_hist_hours(addr, h, n, &info)) {
        free(h);
        printf("Stat %u is not a zone\n", addr);
        return 1;
    }
    const uint32_t first = (info.now / ZH_HOUR_S - (uint32_t)(n - 1)) * ZH_HOUR_S;
    printf("Stat %u, hourly, oldest first (the last is the hour so far):\n", addr);
    printf("when                  min   avg   max  heat  set\n");
    for (size_t i = 0; i < n; i++) {
        size_t j = i;
        while (j < n && h[j].avg == ZH_ABSENT && h[j].heat == 0) {
            j++;
        }
        char when[32], lo[12], av[12], hi[12];
        fmt_when(when, sizeof when, &info, first + (uint32_t)i * ZH_HOUR_S);
        if (j > i) {
            printf("%-20s no reading for %u h\n", when, (unsigned)(j - i));
            i = j - 1;
            continue;
        }
        fmt_t10(lo, sizeof lo, h[i].min);
        fmt_t10(av, sizeof av, h[i].avg);
        fmt_t10(hi, sizeof hi, h[i].max);
        printf("%-20s %s %s %s  %3u%%  %3u\n", when, lo, av, hi, h[i].heat, h[i].set);
    }
    zh_summary_t sum;
    zh_hour_summary(h, n, &sum);
    char lo[12], hi[12];
    fmt_t10(lo, sizeof lo, sum.min);
    fmt_t10(hi, sizeof hi, sum.max);
    printf("Low %s, high %s, heating %" PRIu32 " h %02" PRIu32 " min\n", lo, hi, sum.heat_min / 60,
           sum.heat_min % 60);
    free(h);
    return 0;
}

static int cmd_history(int argc, char **argv)
{
    if (argc < 2) {
        print_status();
        return 0;
    }
    if (strcmp(argv[1], "save") == 0) {
        const int n = zone_store_hist_save_all();
        if (n < 0) {
            printf("Not saved: the clock is not set yet, or the storage partition is not mounted\n");
            return 1;
        }
        printf("%d file(s) written\n", n);
        return 0;
    }
    if (strcmp(argv[1], "clear") == 0) {
        int a = 0;
        if (argc < 3 || (strcmp(argv[2], "all") != 0 && bench_parse_int(argv[2], 0, 1, 32, &a) != 0)) {
            printf("history clear <addr>|all\n");
            return 1;
        }
        zone_store_hist_clear((uint8_t)a);
        printf("History cleared for %s\n", a ? argv[2] : "every zone");
        return 0;
    }
    int a;
    if (bench_parse_int(argv[1], 0, 1, 32, &a) != 0) {
        printf("history [<addr> [day|week|month] | clear <addr>|all | save]\n");
        return 1;
    }
    const char *span = argc > 2 ? argv[2] : "day";
    if (strcmp(span, "day") == 0) {
        return dump_day((uint8_t)a);
    }
    if (strcmp(span, "week") == 0) {
        return dump_hours((uint8_t)a, 7 * 24);
    }
    if (strcmp(span, "month") == 0) {
        return dump_hours((uint8_t)a, ZH_HOUR_N);
    }
    printf("history <addr> day|week|month\n");
    return 1;
}

void hist_register_command(void)
{
    const esp_console_cmd_t cmd = {
        .command = "history",
        .help = "Room temperature history: status (default); <addr> [day|week|month] dumps the "
                "samples; clear <addr>|all; save writes every zone's file now",
        .hint = "[<addr> [day|week|month] | clear <addr>|all | save]",
        .func = cmd_history,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
}

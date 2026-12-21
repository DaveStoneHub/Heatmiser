/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Room temperature history on the board: one zh_stat_t per zone in PSRAM,
 * fed from the zone store's poller listener, a minute timer that closes
 * slots for zones that are not answering and saves files, and the storage
 * partition (LittleFS) mounted at /storage.
 *
 * Time. Until SNTP sets the clock, slots are counted from boot (plus a
 * constant, so a month of slots fits before it). When the clock is first
 * set, the minute timer moves every zone's history onto the wall clock
 * (zh_rebase), reads each zone's saved file and fills in what the bridge
 * missed while it was off (zh_merge), and from then on saves.
 *
 * Flash. Each zone's file (about 7 KB) is written once an hour, one zone per
 * minute so the writes are spread out: 12 zones write about 83 KB an hour
 * across a 7.8 MB wear-levelled partition. A file is written beside the old
 * one and renamed over it, so a power cut mid-write keeps the old one.
 *
 * Locking. s_io guards the file buffers and is taken first; s_hmu guards
 * everything else here. The listener calls in with the
 * zone store's lock held (zone store -> history); nothing here takes the zone
 * store's lock while holding s_hmu, and flash is never touched under it.
 */
#include "zone_hist_store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "zone_store.h"

static const char *TAG = "hist";

#define FS_LABEL      "storage"
#define FS_BASE       "/storage"
#define HIST_DIR      FS_BASE "/hist"
#define TICK_MS       60000
#define SAVE_EVERY_S  ZH_HOUR_S
/* Seconds since boot are counted from here until the clock is set, so the
 * rings can look back a month from the first minute without going below 0.
 * Well below any real UTC time (clock_ok). */
#define UPTIME_BASE   100000000u

#define N_STATS       HM_STAT_ADDR_MAX

static SemaphoreHandle_t s_hmu;
static SemaphoreHandle_t s_io;              /* s_buf, s_tmp and the files; before s_hmu */
static zh_stat_t *s_z[N_STATS];
static uint32_t   s_last_save[N_STATS];     /* UTC */
static bool       s_wall;                   /* slots are UTC */
static bool       s_mounted;
static uint32_t   s_version = 1;            /* never 0: the UI keeps 0 for "not drawn" */
static uint32_t   s_saves, s_save_errors, s_loaded;
static uint8_t   *s_buf;                    /* one encoded file, PSRAM */
static zh_stat_t *s_tmp;                    /* one decoded file, PSRAM */

static void lock(void)   { xSemaphoreTake(s_hmu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_hmu); }
static void io_lock(void)   { xSemaphoreTake(s_io, portMAX_DELAY); }
static void io_unlock(void) { xSemaphoreGive(s_io); }

static bool clock_ok(void)
{
    return time(NULL) > 1700000000; /* Nov 2023: SNTP has set it */
}

/* Under s_hmu. */
static uint32_t now_locked(void)
{
    return s_wall ? (uint32_t)time(NULL) : (uint32_t)(esp_timer_get_time() / 1000000) + UPTIME_BASE;
}

static bool configured(uint8_t addr)
{
    return addr >= HM_STAT_ADDR_MIN && addr <= HM_STAT_ADDR_MAX && (zone_store_list() & (1u << (addr - 1)));
}

/* Under s_hmu: the zone's history, made on first use. PSRAM only: internal
 * RAM is kept for Wi-Fi, BLE and Matter. */
static zh_stat_t *get_locked(uint8_t addr)
{
    zh_stat_t **z = &s_z[addr - 1];
    if (!*z) {
        *z = heap_caps_malloc(sizeof **z, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!*z) {
            ESP_LOGE(TAG, "no PSRAM for stat %u's history", addr);
            return NULL;
        }
        zh_init(*z);
        zh_advance(*z, now_locked());
    }
    return *z;
}

/* Under s_hmu. */
static void advance_locked(zh_stat_t *z, uint32_t now)
{
    const uint32_t before = z->day_end;
    zh_advance(z, now);
    if (z->day_end != before) {
        s_version++;
    }
}

void zone_hist_store_feed(uint8_t addr, const zone_view_t *v)
{
    if (!s_hmu || !v->have || addr < HM_STAT_ADDR_MIN || addr > HM_STAT_ADDR_MAX) {
        return;
    }
    uint8_t mode = 0, set = v->set_temp;
    if (v->mode == HM_MODE_OFF) {
        mode = ZH_F_OFF;
        set = 0;
    } else if (v->mode == HM_MODE_FROST) {
        mode = ZH_F_FROST;
        set = v->frost_temp;
    }
    lock();
    zh_stat_t *z = get_locked(addr);
    if (z) {
        const uint32_t before = z->day_end;
        zh_feed(z, now_locked(), v->room_t10, set, mode, v->heating && v->mode != HM_MODE_OFF);
        if (z->day_end != before) {
            s_version++;
        }
    }
    unlock();
}

/* ---- files ---------------------------------------------------------------------- */

static void file_path(char *buf, size_t cap, uint8_t addr, bool tmp)
{
    snprintf(buf, cap, HIST_DIR "/z%02u.%s", addr, tmp ? "tmp" : "bin");
}

static bool write_file(uint8_t addr, const uint8_t *data, size_t len)
{
    char path[40], tmp[40];
    file_path(path, sizeof path, addr, false);
    file_path(tmp, sizeof tmp, addr, true);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        ESP_LOGE(TAG, "%s: %s", tmp, strerror(errno));
        return false;
    }
    const ssize_t n = write(fd, data, len);
    const int err = errno;
    if (close(fd) != 0 || n != (ssize_t)len) {
        ESP_LOGE(TAG, "%s: %s", tmp, n < 0 ? strerror(err) : "short write");
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        /* Some VFS layers will not rename over a file. */
        unlink(path);
        if (rename(tmp, path) != 0) {
            ESP_LOGE(TAG, "%s: %s", path, strerror(errno));
            unlink(tmp);
            return false;
        }
    }
    return true;
}

/* Under s_io: 0 and the file in s_tmp, or -1. */
static int read_file(uint8_t addr)
{
    char path[40];
    file_path(path, sizeof path, addr, false);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    const ssize_t n = read(fd, s_buf, ZH_FILE_SIZE);
    close(fd);
    if (n != (ssize_t)ZH_FILE_SIZE || zh_decode(s_buf, (size_t)n, addr, s_tmp) != 0) {
        ESP_LOGW(TAG, "%s is not a history file this firmware understands; ignoring it", path);
        return -1;
    }
    return 0;
}

static void delete_files(uint8_t addr)
{
    if (!s_mounted) {
        return;
    }
    char path[40];
    io_lock();
    file_path(path, sizeof path, addr, false);
    unlink(path);
    file_path(path, sizeof path, addr, true);
    unlink(path);
    io_unlock();
}

/* Encode under the lock, write outside it. */
static bool save_one(uint8_t addr)
{
    io_lock();
    lock();
    zh_stat_t *z = s_z[addr - 1];
    size_t len = 0;
    if (z && s_wall) {
        advance_locked(z, now_locked());
        len = zh_has_data(z) ? zh_encode(z, addr, s_buf, ZH_FILE_SIZE) : 0;
    }
    s_last_save[addr - 1] = (uint32_t)time(NULL);
    unlock();
    bool ok = false;
    if (len) {
        ok = write_file(addr, s_buf, len);
        if (ok) {
            s_saves++;
        } else {
            s_save_errors++;
        }
    }
    io_unlock();
    return ok;
}

/* ---- the clock is set ------------------------------------------------------------ */

static void go_wall(uint32_t list)
{
    lock();
    const uint32_t utc = (uint32_t)time(NULL);
    const uint32_t up = now_locked();
    const int64_t offset = (int64_t)utc - (int64_t)up;
    for (int i = 0; i < N_STATS; i++) {
        if (s_z[i]) {
            zh_rebase(s_z[i], offset, utc);
        }
    }
    s_wall = true;
    s_version++;
    unlock();
    ESP_LOGI(TAG, "clock set: history now on the wall clock");
    if (!s_mounted) {
        return;
    }
    /* What was saved before the restart fills the time the bridge was off
     * or restarting. Saves follow an hour on, a minute apart. */
    int k = 0;
    io_lock();
    for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX; a++) {
        if (!(list & (1u << (a - 1)))) {
            continue;
        }
        const bool have = read_file(a) == 0;
        lock();
        zh_stat_t *z = get_locked(a);
        if (z && have) {
            zh_advance(z, now_locked());
            zh_merge(z, s_tmp);
            s_loaded++;
        }
        s_last_save[a - 1] = utc - SAVE_EVERY_S + (uint32_t)(++k) * 60u;
        s_version++;
        unlock();
        if (have) {
            ESP_LOGI(TAG, "stat %u: saved history read back", a);
        }
    }
    io_unlock();
}

/* ---- the minute timer -------------------------------------------------------------- */

static void tick(void *arg)
{
    (void)arg;
    const uint32_t list = zone_store_list();
    if (!s_wall && clock_ok()) {
        go_wall(list);
    }
    /* Close slots for zones that are not answering, so they show a gap. */
    lock();
    const uint32_t now = now_locked();
    for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX; a++) {
        if (list & (1u << (a - 1))) {
            zh_stat_t *z = get_locked(a);
            if (z) {
                advance_locked(z, now);
            }
        }
    }
    /* At most one file a minute. */
    uint8_t due = 0;
    if (s_wall && s_mounted) {
        for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX && !due; a++) {
            if (s_z[a - 1] && (list & (1u << (a - 1))) &&
                (int32_t)(now - s_last_save[a - 1]) >= (int32_t)SAVE_EVERY_S) {
                due = a;
            }
        }
    }
    unlock();
    if (due) {
        save_one(due);
    }
}

/* ---- public ------------------------------------------------------------------------- */

int zone_hist_store_init(void)
{
    s_hmu = xSemaphoreCreateMutex();
    s_io = xSemaphoreCreateMutex();
    s_buf = heap_caps_malloc(ZH_FILE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_tmp = heap_caps_malloc(sizeof *s_tmp, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_hmu || !s_io || !s_buf || !s_tmp) {
        ESP_LOGE(TAG, "no memory: room temperature history off");
        if (s_hmu) {
            vSemaphoreDelete(s_hmu);
            s_hmu = NULL;
        }
        return -1;
    }
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = FS_BASE,
        .partition_label = FS_LABEL,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err == ESP_OK) {
        if (mkdir(HIST_DIR, 0775) != 0 && errno != EEXIST) {
            ESP_LOGW(TAG, "%s: %s", HIST_DIR, strerror(errno));
        }
        s_mounted = true;
        size_t total = 0, used = 0;
        esp_littlefs_info(FS_LABEL, &total, &used);
        ESP_LOGI(TAG, "storage mounted at %s: %u of %u KB used", FS_BASE, (unsigned)(used / 1024),
                 (unsigned)(total / 1024));
    } else {
        ESP_LOGE(TAG, "storage partition not mounted (%s): history kept in RAM only", esp_err_to_name(err));
    }
    const esp_timer_create_args_t ta = { .callback = tick, .name = "zone_hist" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) {
        esp_timer_start_periodic(t, TICK_MS * 1000ull);
    }
    return 0;
}

void zone_hist_store_forget(uint8_t addr)
{
    if (!s_hmu || addr < HM_STAT_ADDR_MIN || addr > HM_STAT_ADDR_MAX) {
        return;
    }
    lock();
    heap_caps_free(s_z[addr - 1]);
    s_z[addr - 1] = NULL;
    s_version++;
    unlock();
    delete_files(addr);
}

bool zone_store_hist_day(uint8_t addr, zh_sample_t *out, size_t n, zone_hist_info_t *info)
{
    if (!s_hmu || !configured(addr)) {
        return false;
    }
    lock();
    zh_stat_t *z = get_locked(addr);
    const uint32_t now = now_locked();
    if (z) {
        advance_locked(z, now);
        zh_day_series(z, out, n);
    }
    if (info) {
        info->wall = s_wall;
        info->now = now;
    }
    unlock();
    return z != NULL;
}

bool zone_store_hist_hours(uint8_t addr, zh_hour_t *out, size_t n, zone_hist_info_t *info)
{
    if (!s_hmu || !configured(addr)) {
        return false;
    }
    lock();
    zh_stat_t *z = get_locked(addr);
    const uint32_t now = now_locked();
    if (z) {
        advance_locked(z, now);
        zh_hour_series(z, out, n);
    }
    if (info) {
        info->wall = s_wall;
        info->now = now;
    }
    unlock();
    return z != NULL;
}

uint32_t zone_store_hist_version(void)
{
    return s_version;
}

void zone_store_hist_clear(uint8_t addr)
{
    if (!s_hmu) {
        return;
    }
    lock();
    const uint32_t now = now_locked();
    for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX; a++) {
        if ((addr == 0 || a == addr) && s_z[a - 1]) {
            zh_init(s_z[a - 1]);
            zh_advance(s_z[a - 1], now);
        }
    }
    s_version++;
    unlock();
    for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX; a++) {
        if (addr == 0 || a == addr) {
            delete_files(a);
        }
    }
    if (addr) {
        ESP_LOGI(TAG, "stat %u: history cleared", addr);
    } else {
        ESP_LOGI(TAG, "history cleared for every zone");
    }
}

void zone_store_hist_status(zone_hist_status_t *out)
{
    memset(out, 0, sizeof *out);
    out->mounted = s_mounted;
    out->wall = s_wall;
    out->saves = s_saves;
    out->save_errors = s_save_errors;
    out->loaded = s_loaded;
    if (s_mounted) {
        size_t total = 0, used = 0;
        if (esp_littlefs_info(FS_LABEL, &total, &used) == ESP_OK) {
            out->fs_total = (uint32_t)total;
            out->fs_used = (uint32_t)used;
        }
    }
}

int zone_store_hist_save_all(void)
{
    if (!s_hmu || !s_wall || !s_mounted) {
        return -1;
    }
    const uint32_t list = zone_store_list();
    int n = 0;
    for (uint8_t a = HM_STAT_ADDR_MIN; a <= HM_STAT_ADDR_MAX; a++) {
        if ((list & (1u << (a - 1))) && save_one(a)) {
            n++;
        }
    }
    return n;
}

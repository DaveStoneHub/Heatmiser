/* SPDX-License-Identifier: Apache-2.0 */
#include "weblog.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "weblog_ring.h"

#define WL_LINE_MAX 320

static const char *TAG = "weblog";

static wl_ring_t s_ring;
static SemaphoreHandle_t s_lock;
static vprintf_like_t s_prev = vprintf;
static uint32_t s_boot_id;
static uint32_t s_dropped;

/* The line being put together: ESP_LOG may hand a line over in pieces. */
static char s_line[WL_LINE_MAX];
static size_t s_len;
static bool s_in_esc; /* inside an ANSI colour sequence */
static char s_fmt[WL_LINE_MAX];

static bool lock(void)
{
    if (!s_lock || xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return false;
    }
    /* Never hold up the task that is logging: if the history is busy for
     * long, the line still goes to the serial port, just not to the web. */
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) == pdTRUE;
}

/* Add text to the line being built; each newline sends a line to the history.
 * Carriage returns and colour codes are dropped. Called with the lock held. */
static void collect(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (s_in_esc) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                s_in_esc = false;
            }
            continue;
        }
        if (c == '\x1b') {
            s_in_esc = true;
        } else if (c == '\n') {
            if (s_len) { /* blank lines are left out */
                wl_ring_put_line(&s_ring, s_line, s_len);
            }
            s_len = 0;
        } else if (c == '\r') {
            continue;
        } else if (s_len < sizeof s_line) {
            s_line[s_len++] = (c == '\t' || (unsigned char)c >= 0x20) ? c : '?';
        }
    }
}

static void keep(const char *fmt, va_list args)
{
    if (!s_ring.buf) {
        return;
    }
    if (!lock()) {
        s_dropped++;
        return;
    }
    int n = vsnprintf(s_fmt, sizeof s_fmt, fmt, args);
    if (n > 0) {
        size_t len = (size_t)n < sizeof s_fmt ? (size_t)n : sizeof s_fmt - 1;
        collect(s_fmt, len);
        const size_t fl = strlen(fmt);
        if ((size_t)n >= sizeof s_fmt && fl && fmt[fl - 1] == '\n') {
            collect("\n", 1); /* cut short: still end the line */
        }
    }
    xSemaphoreGive(s_lock);
}

int weblog_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int n = s_prev(fmt, args);
    keep(fmt, copy);
    va_end(copy);
    return n;
}

int weblog_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = weblog_vprintf(fmt, args);
    va_end(args);
    return n;
}

esp_err_t weblog_init(void)
{
    if (s_ring.buf) {
        return ESP_OK;
    }
    s_boot_id = esp_random();
    s_lock = xSemaphoreCreateMutex();
    const size_t cap = (size_t)CONFIG_HM_WEBLOG_KB * 1024;
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_lock || !buf) {
        ESP_LOGE(TAG, "no room for %u KB of log history in PSRAM; the web console will show no log",
                 (unsigned)(cap / 1024));
        return ESP_ERR_NO_MEM;
    }
    wl_ring_init(&s_ring, buf, cap);
    s_prev = esp_log_set_vprintf(weblog_vprintf);
    ESP_LOGI(TAG, "keeping the last %u KB of log for the web console", (unsigned)(cap / 1024));
    return ESP_OK;
}

size_t weblog_read(uint64_t from, char *out, size_t cap, uint64_t *next, bool *lost)
{
    *next = 0;
    *lost = false;
    if (!s_ring.buf || !s_lock || xSemaphoreTake(s_lock, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return 0;
    }
    size_t n = wl_ring_read(&s_ring, from, out, cap, next, lost);
    xSemaphoreGive(s_lock);
    return n;
}

uint32_t weblog_boot_id(void)
{
    return s_boot_id;
}

void weblog_stats(weblog_stats_t *o)
{
    memset(o, 0, sizeof *o);
    if (!s_ring.buf) {
        return;
    }
    o->cap = s_ring.cap;
    o->used = (size_t)(s_ring.head - s_ring.tail);
    o->written = s_ring.head;
    o->dropped = s_dropped;
}

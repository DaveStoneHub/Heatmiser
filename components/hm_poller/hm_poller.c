/* SPDX-License-Identifier: Apache-2.0 */
#include "hm_poller.h"

#include <string.h>

#include <stdarg.h>
#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hm_bus.h"

static const char *TAG = "hm_poll";

#define MAX_LISTENERS 4
#define DONE_RING     16

static hm_sched_t *s_sched;
static SemaphoreHandle_t s_lock;     /* the scheduler's tables */
static SemaphoreHandle_t s_ev_lock;  /* listeners and the done ring */
static TaskHandle_t s_task;
static volatile bool s_running;
static volatile bool s_log = true;

static struct {
    hm_poller_listener_t fn;
    void *arg;
} s_listeners[MAX_LISTENERS];

static hm_event_t s_done[DONE_RING];
static size_t s_done_next;

/* ---- bad reply log (issue #28) -------------------------------------------
 * One HMBRIDGE-BADRX line per failed frame, from the scheduler's fail hook,
 * with the bytes of the transaction that failed (the bus task's last one).
 * The line buffer and the per-stat tallies live in PSRAM. */
static hm_txn_t s_txn;          /* the bus task's last transaction */
static bool s_txn_valid;        /* s_txn describes the last io_xfer call */
static char *s_line;            /* PSRAM */
static hm_badrx_t *s_bad;       /* PSRAM, [HM_SCHED_MAX_STATS] */
static hm_poller_namer_t s_namer;
static uint32_t s_hex_window_ms, s_hex_in_window;

static portMUX_TYPE s_trace_mux = portMUX_INITIALIZER_UNLOCKED;
static hm_trace_t s_trace[HM_TRACE_LEN];
static size_t s_trace_next, s_trace_n;

static void trace(bool tx, hm_xfer_t r, const uint8_t *b, size_t len, uint32_t timeout_ms)
{
    hm_trace_t e = {
        .ms = (uint32_t)(esp_timer_get_time() / 1000),
        .tx = tx,
        .result = r,
        .len = (uint16_t)len,
        .n = (uint8_t)(len < HM_TRACE_BYTES ? len : HM_TRACE_BYTES),
        .timeout_ms = (uint16_t)(timeout_ms > 65535 ? 65535 : timeout_ms),
    };
    if (b && e.n) {
        memcpy(e.b, b, e.n);
    } else {
        e.n = 0;
    }
    portENTER_CRITICAL(&s_trace_mux);
    s_trace[s_trace_next] = e;
    s_trace_next = (s_trace_next + 1) % HM_TRACE_LEN;
    if (s_trace_n < HM_TRACE_LEN) {
        s_trace_n++;
    }
    portEXIT_CRITICAL(&s_trace_mux);
}

/* ---- scheduler I/O ------------------------------------------------------ */

static void io_lock(void *ctx);
static void io_unlock(void *ctx);

/* A reply that lost its first byte and was used once it was put back and its
 * CRC passed (issue #52). Not a failure, but kept visible: one short line
 * and a per-stat count. */
static void note_repaired(uint8_t stat, const hm_txn_t *t)
{
    uint8_t model = 0xFF;
    if (stat >= 1 && stat <= HM_SCHED_MAX_STATS) {
        io_lock(NULL);
        const hm_stat_t *st = &s_sched->stats[stat - 1];
        if (st->used && st->have_dcb) {
            model = st->dcb[HM_IDX_MODEL];
        }
        io_unlock(NULL);
        if (s_bad) {
            portENTER_CRITICAL(&s_trace_mux);
            s_bad[stat - 1].repaired++;
            portEXIT_CRITICAL(&s_trace_mux);
        }
    }
    char name[24] = "";
    if (s_namer && !s_namer(stat, name, sizeof name)) {
        name[0] = 0;
    }
    for (char *p = name; *p; p++) {
        if (*p == '"') *p = '\'';
    }
    ESP_LOGW(TAG, "HMBRIDGE-RXFIXED addr=%u name=\"%s\" model=%s len=%u turn_us=%ld%s uart_err=%u "
             "t_ms=%lu", stat, name, model == 0xFF ? "unknown" : hm_model_str(model),
             (unsigned)t->rx_len, (long)t->turnaround_us, t->turnaround_from_edge ? "" : "~",
             (unsigned)t->uart_errors, (unsigned long)(esp_timer_get_time() / 1000));
}

static hm_xfer_t io_xfer(void *ctx, const uint8_t *req, size_t req_len, uint8_t stat,
                         uint32_t timeout_ms, hm_reply_t *reply)
{
    (void)ctx;
    hm_txn_t *t = &s_txn; /* only the bus task calls this */
    trace(true, HM_XFER_OK, req, req_len, 0);
    hm_xfer_t r;
    s_txn_valid = hm_bus_transact_timeout(req, req_len, stat, timeout_ms, t) == ESP_OK;
    if (!s_txn_valid) {
        r = HM_XFER_BAD;
    } else {
        switch (t->result) {
        case HM_TXN_OK:
            *reply = t->reply; /* data points into t->rx, valid until the next call */
            r = HM_XFER_OK;
            if (t->repaired) {
                note_repaired(stat, t);
            }
            break;
        case HM_TXN_TIMEOUT:
        case HM_TXN_ECHO_ONLY:
            r = HM_XFER_TIMEOUT;
            break;
        case HM_TXN_BAD_FRAME:
            r = t->proto == HM_ERR_CRC ? HM_XFER_CRC : HM_XFER_BAD;
            break;
        default:
            r = HM_XFER_BAD;
            break;
        }
    }
    trace(false, r, t->rx, r == HM_XFER_TIMEOUT || !s_txn_valid ? 0 : t->rx_len, timeout_ms);
    return r;
}


static hm_badrx_reason_t bad_reason(const hm_fail_t *f, const hm_txn_t *t, bool valid)
{
    if (f->why) {
        return f->r == HM_XFER_BAD && strcmp(f->op, "write") == 0 ? HM_BADRX_NOT_ACK
                                                                  : HM_BADRX_NOT_DCB;
    }
    if (!valid) {
        return HM_BADRX_DRIVER;
    }
    switch (t->result) {
    case HM_TXN_TIMEOUT:   return HM_BADRX_TIMEOUT;
    case HM_TXN_ECHO_ONLY: return HM_BADRX_ECHO_ONLY;
    case HM_TXN_PARTIAL:   return HM_BADRX_SHORT;
    case HM_TXN_BAD_FRAME:
        switch (t->proto) {
        case HM_ERR_CRC:   return HM_BADRX_CRC;
        case HM_ERR_LEN:   return HM_BADRX_LEN;
        case HM_ERR_DST:   return HM_BADRX_DST;
        case HM_ERR_SRC:   return HM_BADRX_SRC;
        case HM_ERR_FUNC:  return HM_BADRX_FUNC;
        case HM_ERR_COUNT: return HM_BADRX_COUNT;
        case HM_ERR_SHORT: return HM_BADRX_SHORT;
        default:           return HM_BADRX_OTHER;
        }
    default:
        return HM_BADRX_DRIVER;
    }
}

const char *hm_badrx_reason_str(hm_badrx_reason_t r)
{
    static const char *const k[HM_BADRX_REASONS] = {
        [HM_BADRX_TIMEOUT] = "timeout", [HM_BADRX_ECHO_ONLY] = "echo_only",
        [HM_BADRX_SHORT] = "short",     [HM_BADRX_LEN] = "len",
        [HM_BADRX_CRC] = "crc",         [HM_BADRX_DST] = "dst",
        [HM_BADRX_SRC] = "src",         [HM_BADRX_FUNC] = "func",
        [HM_BADRX_COUNT] = "count",     [HM_BADRX_NOT_DCB] = "not_dcb",
        [HM_BADRX_NOT_ACK] = "not_ack", [HM_BADRX_DRIVER] = "driver",
        [HM_BADRX_OTHER] = "other",
    };
    return (unsigned)r < HM_BADRX_REASONS && k[r] ? k[r] : "?";
}

/* Append to s_line; quietly stops at the end of the buffer. */
static size_t s_line_len;
static void line_add(const char *fmt, ...)
{
    if (s_line_len >= HM_BADRX_LINE_MAX - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(&s_line[s_line_len], HM_BADRX_LINE_MAX - s_line_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        s_line_len += (size_t)n;
        if (s_line_len > HM_BADRX_LINE_MAX - 1) {
            s_line_len = HM_BADRX_LINE_MAX - 1;
        }
    }
}

static void line_hex(const char *label, const uint8_t *b, size_t n)
{
    line_add(" %s[%u]=", label, (unsigned)n);
    static const char hx[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n && s_line_len + 4 < HM_BADRX_LINE_MAX; i++) {
        if (i) {
            s_line[s_line_len++] = '.';
        }
        s_line[s_line_len++] = hx[b[i] >> 4];
        s_line[s_line_len++] = hx[b[i] & 15];
    }
    s_line[s_line_len] = 0;
}

static void io_fail(void *ctx, const hm_fail_t *f)
{
    (void)ctx;
    const hm_txn_t *t = &s_txn;
    const bool valid = s_txn_valid;
    const hm_badrx_reason_t why = bad_reason(f, t, valid);
    const size_t got = valid ? t->rx_len : 0;
    const size_t late = valid ? t->late_len : 0;
    const uint8_t master = hm_bus_config()->master_addr;

    /* The reply's data against the stat's last good DCB: noise flips a byte
     * or two anywhere; the clock bytes differ every poll anyway. */
    int diff = -1, diff_at = -1;
    if (got > 9 && f->r != HM_XFER_TIMEOUT) {
        io_lock(NULL);
        const hm_stat_t *st = &s_sched->stats[f->stat - 1];
        if (st->used && st->have_dcb) {
            size_t n = got - 9 < st->dcb_len ? got - 9 : st->dcb_len;
            diff = 0;
            for (size_t i = 0; i < n; i++) {
                if (t->rx[9 + i] != st->dcb[i]) {
                    if (diff_at < 0) {
                        diff_at = (int)i;
                    }
                    diff++;
                }
            }
        }
        io_unlock(NULL);
    }

    /* The reply with its late tail added: a valid frame means the stat only
     * paused mid-reply and the bytes themselves were fine. */
    const char *joined = NULL;
    bool joined_ok = false;
    if (late) {
        hm_reply_t rep;
        hm_status_t st = hm_parse_reply(t->rx, got + late, master, f->stat, &rep);
        joined_ok = st == HM_OK;
        joined = joined_ok ? "ok" : (st == HM_ERR_CRC ? "crc" : st == HM_ERR_SHORT ? "short" : "bad");
    }

    if (s_bad && f->stat >= 1 && f->stat <= HM_SCHED_MAX_STATS) {
        hm_badrx_t *b = &s_bad[f->stat - 1];
        portENTER_CRITICAL(&s_trace_mux);
        b->n[why]++;
        b->total++;
        if (late) b->late++;
        if (joined_ok) b->joined_ok++;
        if (valid) {
            b->uart_errors += t->uart_errors;
            if (t->max_gap_us > b->max_gap_us) b->max_gap_us = t->max_gap_us;
        }
        b->last_ms = (uint32_t)(esp_timer_get_time() / 1000);
        b->last_reason = (uint8_t)why;
        portEXIT_CRITICAL(&s_trace_mux);
    }

    if (!s_line) {
        ESP_LOGW(TAG, "HMBRIDGE-BADRX addr=%u op=%s try=%u/%u reason=%s (no buffer for detail)",
                 f->stat, f->op, f->attempt, f->tries, hm_badrx_reason_str(why));
        return;
    }

    char name[24] = "";
    if (s_namer && !s_namer(f->stat, name, sizeof name)) {
        name[0] = 0;
    }
    for (char *p = name; *p; p++) {
        if (*p == '"') *p = '\'';
    }

    s_line_len = 0;
    s_line[0] = 0;
    line_add("HMBRIDGE-BADRX addr=%u name=\"%s\" model=%s op=%s try=%u/%u reason=%s", f->stat, name,
             f->model == 0xFF ? "unknown" : hm_model_str(f->model), f->op, f->attempt, f->tries,
             hm_badrx_reason_str(why));
    if (valid) {
        size_t want = got >= 3 ? hm_reply_frame_len(t->rx, got) : 0;
        line_add(" got=%u want=%u", (unsigned)got, (unsigned)want);
        if (f->dcb_len) {
            line_add(" expect=%u", (unsigned)(f->dcb_len + HM_READ_REPLY_OVERHEAD));
        }
        line_add(" late=%u", (unsigned)late);
        if (late) {
            line_add(" late_gap_us=%ld joined=%s", (long)t->late_gap_us, joined);
        }
        long dur = t->t_rx_first_us && t->t_rx_last_us ? (long)(t->t_rx_last_us - t->t_rx_first_us) : 0;
        line_add(" max_gap_us=%lu@%u turn_us=%ld%s dur_us=%ld uart_err=%u echo=%u",
                 (unsigned long)t->max_gap_us, t->max_gap_at, (long)t->turnaround_us,
                 t->turnaround_from_edge ? "" : "~", dur, (unsigned)t->uart_errors,
                 t->echo_seen ? 1u : 0u);
        if (diff >= 0) {
            line_add(" diff=%d@%d", diff, diff_at);
        }
    }
    line_add(" t_ms=%lu", (unsigned long)(esp_timer_get_time() / 1000));

    /* Raw bytes, unless a storm of failures would flood the console: then
     * the line still comes (one per failure) but without them. */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (now - s_hex_window_ms >= 60000) {
        s_hex_window_ms = now;
        s_hex_in_window = 0;
    }
    if (valid && s_hex_in_window < HM_BADRX_HEX_PER_MIN) {
        s_hex_in_window++;
        line_hex("tx", t->req, t->req_len);
        line_hex("rx", t->rx, got);
        if (late) {
            line_hex("late", &t->rx[got], late);
        }
    } else if (valid) {
        line_add(" bytes=skipped");
    }
    ESP_LOGW(TAG, "%s", s_line);
}

static uint32_t io_now(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void io_lock(void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void io_unlock(void *ctx)
{
    (void)ctx;
    xSemaphoreGive(s_lock);
}

static void log_event(const hm_event_t *ev)
{
    char what[40];
    switch (ev->type) {
    case HM_EV_ONLINE:
        ESP_LOGI(TAG, "stat %u online", ev->stat);
        break;
    case HM_EV_OFFLINE:
        ESP_LOGW(TAG, "stat %u OFFLINE (retrying every %u s)", ev->stat,
                 (unsigned)(CONFIG_HM_POLL_OFFLINE_RETRY_MS / 1000));
        break;
    case HM_EV_SCAN_FOUND:
        ESP_LOGI(TAG, "scan: stat %u found, %s", ev->stat, hm_model_str(ev->model));
        break;
    case HM_EV_SCAN_DONE:
        ESP_LOGI(TAG, "scan done: %d stat(s)", __builtin_popcount(ev->found_mask));
        break;
    case HM_EV_WRITE_DONE:
        hm_write_describe(&ev->write, what, sizeof what);
        if (ev->wdone == HM_WDONE_OK) {
            ESP_LOGI(TAG, "stat %u %s: %s (%u attempt%s)", ev->stat, what,
                     hm_wdone_str(ev->wdone), ev->attempts, ev->attempts == 1 ? "" : "s");
        } else if (ev->wdone != HM_WDONE_SUPERSEDED) {
            ESP_LOGW(TAG, "stat %u %s: %s after %u attempt(s)", ev->stat, what,
                     hm_wdone_str(ev->wdone), ev->attempts);
        }
        break;
    default:
        break;
    }
}

static void io_event(void *ctx, const hm_event_t *ev)
{
    (void)ctx;
    if (s_log) {
        log_event(ev);
    }
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);
    if (ev->type == HM_EV_WRITE_DONE) {
        s_done[s_done_next] = *ev;
        s_done_next = (s_done_next + 1) % DONE_RING;
    }
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (s_listeners[i].fn) {
            s_listeners[i].fn(ev, s_listeners[i].arg);
        }
    }
    xSemaphoreGive(s_ev_lock);
}

/* ---- task --------------------------------------------------------------- */

static void poller_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!s_running) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        /* Follow the bench 'master' command. */
        io_lock(NULL);
        s_sched->cfg.master = hm_bus_config()->master_addr;
        io_unlock(NULL);
        hm_step_t did;
        uint32_t wait = hm_sched_step(s_sched, &did);
        if (did == HM_STEP_IDLE) {
            /* Sleep until the next stat is due, or a write or scan wakes us. */
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait ? wait : 1));
        }
    }
}

static void wake(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

esp_err_t hm_poller_init(void)
{
    if (s_sched) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    s_ev_lock = xSemaphoreCreateMutex();
    s_sched = heap_caps_calloc(1, sizeof(*s_sched), MALLOC_CAP_8BIT);
    if (!s_lock || !s_ev_lock || !s_sched) {
        return ESP_ERR_NO_MEM;
    }
    /* Bad reply log: PSRAM only. Without it the lines still come, shorter. */
    s_line = heap_caps_malloc(HM_BADRX_LINE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bad = heap_caps_calloc(HM_SCHED_MAX_STATS, sizeof(*s_bad), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_line || !s_bad) {
        ESP_LOGW(TAG, "no PSRAM for the bad reply log; logging without detail");
    }
    hm_sched_config_t cfg = HM_SCHED_CONFIG_DEFAULT();
    cfg.master = hm_bus_config()->master_addr;
    cfg.poll_interval_ms = CONFIG_HM_POLL_INTERVAL_MS;
    cfg.read_timeout_ms = hm_bus_config()->reply_timeout_ms;
    cfg.write_timeout_ms = CONFIG_HM_POLL_WRITE_TIMEOUT_MS;
    cfg.write_retries = CONFIG_HM_POLL_WRITE_RETRIES;
    cfg.offline_after = CONFIG_HM_POLL_OFFLINE_AFTER;
    cfg.offline_retry_ms = CONFIG_HM_POLL_OFFLINE_RETRY_MS;
    cfg.scan_timeout_ms = CONFIG_HM_POLL_SCAN_TIMEOUT_MS;
    cfg.scan_recheck_ms = CONFIG_HM_POLL_SCAN_RECHECK_MS;
    const hm_sched_io_t io = {
        .xfer = io_xfer, .now_ms = io_now, .event = io_event, .fail = io_fail,
        .lock = io_lock, .unlock = io_unlock, .ctx = NULL,
    };
    hm_sched_init(s_sched, &cfg, &io);

    /* Core 0, as the design's task table has it; the UI will take core 1. */
    if (xTaskCreatePinnedToCore(poller_task, "hm_bus", 6144, NULL, CONFIG_HM_POLL_TASK_PRIORITY,
                                &s_task, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "poller ready (paused): interval %u ms, master 0x%02X", (unsigned)cfg.poll_interval_ms,
             cfg.master);
    return ESP_OK;
}

void hm_poller_run(bool on)
{
    s_running = on;
    wake();
}

bool hm_poller_running(void)
{
    return s_running;
}

int hm_poller_add(uint8_t addr)
{
    int rc = hm_sched_add(s_sched, addr);
    wake();
    return rc;
}

int hm_poller_remove(uint8_t addr)
{
    return hm_sched_remove(s_sched, addr);
}

void hm_poller_scan(void)
{
    hm_sched_scan(s_sched);
    wake();
}

bool hm_poller_scanning(void)
{
    return hm_sched_scanning(s_sched);
}

bool hm_poller_scan_state(uint8_t *pass, uint8_t *next)
{
    io_lock(NULL);
    bool on = s_sched->scanning;
    if (pass) {
        *pass = s_sched->scan_pass;
    }
    if (next) {
        *next = s_sched->scan_next;
    }
    io_unlock(NULL);
    return on;
}

void hm_poller_set_interval(uint32_t ms)
{
    hm_sched_set_interval(s_sched, ms);
    wake();
}

uint32_t hm_poller_interval(void)
{
    io_lock(NULL);
    uint32_t v = s_sched->cfg.poll_interval_ms;
    io_unlock(NULL);
    return v;
}

int hm_poller_write(uint8_t stat, const hm_write_t *w, uint32_t *id)
{
    int rc = hm_sched_write(s_sched, stat, w, id);
    wake();
    return rc;
}

bool hm_poller_wait_write(uint32_t id, uint32_t timeout_ms, hm_event_t *out)
{
    const int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        bool found = false;
        xSemaphoreTake(s_ev_lock, portMAX_DELAY);
        for (int i = 0; i < DONE_RING; i++) {
            if (s_done[i].type == HM_EV_WRITE_DONE && s_done[i].write_id == id) {
                if (out) {
                    *out = s_done[i];
                }
                found = true;
                break;
            }
        }
        xSemaphoreGive(s_ev_lock);
        if (found) {
            return true;
        }
        if (esp_timer_get_time() >= end) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

bool hm_poller_get(uint8_t addr, hm_stat_t *out)
{
    return hm_sched_get(s_sched, addr, out);
}

uint32_t hm_poller_list(void)
{
    return hm_sched_list(s_sched);
}

size_t hm_poller_queue_len(void)
{
    return hm_sched_queue_len(s_sched);
}

void hm_poller_clear_counters(uint8_t addr)
{
    hm_sched_clear_counters(s_sched, addr);
    if (s_bad && addr <= HM_SCHED_MAX_STATS) {
        portENTER_CRITICAL(&s_trace_mux);
        if (addr == 0) {
            memset(s_bad, 0, HM_SCHED_MAX_STATS * sizeof(*s_bad));
        } else {
            memset(&s_bad[addr - 1], 0, sizeof(*s_bad));
        }
        portEXIT_CRITICAL(&s_trace_mux);
    }
}

bool hm_poller_badrx(uint8_t addr, hm_badrx_t *out)
{
    if (!s_bad || addr < 1 || addr > HM_SCHED_MAX_STATS) {
        return false;
    }
    portENTER_CRITICAL(&s_trace_mux);
    *out = s_bad[addr - 1];
    portEXIT_CRITICAL(&s_trace_mux);
    return true;
}

void hm_poller_set_namer(hm_poller_namer_t fn)
{
    s_namer = fn;
}

int hm_poller_poll_now(uint8_t addr)
{
    int rc = hm_sched_poll_now(s_sched, addr);
    wake();
    return rc;
}

size_t hm_poller_trace(hm_trace_t *out, size_t max)
{
    portENTER_CRITICAL(&s_trace_mux);
    size_t n = s_trace_n < max ? s_trace_n : max;
    size_t first = (s_trace_next + HM_TRACE_LEN - n) % HM_TRACE_LEN;
    for (size_t i = 0; i < n; i++) {
        out[i] = s_trace[(first + i) % HM_TRACE_LEN];
    }
    portEXIT_CRITICAL(&s_trace_mux);
    return n;
}

esp_err_t hm_poller_listen(hm_poller_listener_t fn, void *arg)
{
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_LISTENERS; i++) {
        if (!s_listeners[i].fn) {
            s_listeners[i].fn = fn;
            s_listeners[i].arg = arg;
            err = ESP_OK;
            break;
        }
    }
    xSemaphoreGive(s_ev_lock);
    return err;
}

void hm_poller_log_events(bool on)
{
    s_log = on;
}

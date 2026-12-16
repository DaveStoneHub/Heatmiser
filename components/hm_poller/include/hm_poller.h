/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The bus task: runs the hm_sched scheduler on the RS485 bus. It owns the
 * polling; other tasks queue writes, start scans and read state through the
 * functions here, which are thread safe.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "hm_sched.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Create the task, paused. Settings come from Kconfig. */
esp_err_t hm_poller_init(void);

/* Pause or resume polling. Queued writes and scans also wait while paused. */
void hm_poller_run(bool on);
bool hm_poller_running(void);

int  hm_poller_add(uint8_t addr);
int  hm_poller_remove(uint8_t addr);
void hm_poller_scan(void);
bool hm_poller_scanning(void);
/* Scan progress: pass (1 or 2) and the address being probed. Returns
 * hm_poller_scanning(). */
bool hm_poller_scan_state(uint8_t *pass, uint8_t *next);
void hm_poller_set_interval(uint32_t ms);
uint32_t hm_poller_interval(void);

/* Queue a write; see hm_sched_write. Wakes the task. */
int hm_poller_write(uint8_t stat, const hm_write_t *w, uint32_t *id);

/* Wait for a queued write to finish. Returns true with its WRITE_DONE event,
 * or false on timeout. */
bool hm_poller_wait_write(uint32_t id, uint32_t timeout_ms, hm_event_t *out);

bool     hm_poller_get(uint8_t addr, hm_stat_t *out);
uint32_t hm_poller_list(void);
size_t   hm_poller_queue_len(void);

/* Zero one stat's bus counters (0 = all), or poll one at the next slot. */
void hm_poller_clear_counters(uint8_t addr);
int  hm_poller_poll_now(uint8_t addr);

/* The last bus frames, for the diagnostics screen: each request (tx) and
 * what came back. Bytes beyond HM_TRACE_BYTES are left out. */
#define HM_TRACE_BYTES 24  /* more than a line of the diagnostics screen holds */
#define HM_TRACE_LEN   12
typedef struct {
    uint32_t  ms;
    bool      tx;
    hm_xfer_t result;        /* rx only */
    uint16_t  len;           /* whole frame */
    uint8_t   n;             /* bytes in b */
    uint8_t   b[HM_TRACE_BYTES];
    uint16_t  timeout_ms;    /* rx timeouts */
} hm_trace_t;
/* Copies up to max entries, oldest first. */
size_t hm_poller_trace(hm_trace_t *out, size_t max);

/* Listeners run on the bus task: keep them short and never block. */
typedef void (*hm_poller_listener_t)(const hm_event_t *ev, void *arg);
esp_err_t hm_poller_listen(hm_poller_listener_t fn, void *arg);

/* ---- Bad replies (issue #28) ----------------------------------------------
 * Every failed frame (each retry too) logs one WARN line on tag hm_poll:
 *
 *   HMBRIDGE-BADRX addr=4 name="Kitchen" model=PRT/HW op=poll try=1/2 reason=short
 *     got=213 want=304 expect=304 late=91 late_gap_us=61000 joined=ok
 *     max_gap_us=400@208 turn_us=7120 dur_us=443200 uart_err=0 echo=1 diff=2@41
 *     t_ms=123456 tx[10]=04.0A... rx[213]=81.30... late[91]=...
 *
 * (all on one line; turn_us ends in ~ when timed from byte arrival rather
 * than the start bit). got: reply bytes received; want: the length its own
 * header gives; expect: a good reply from this stat (its last DCB). late:
 * bytes that arrived after the bridge gave up on the frame, and joined=ok if
 * reply plus late tail make a valid frame (the stat paused, the bytes were
 * fine). max_gap_us: the longest silence inside the reply and how many bytes
 * came before it. diff: data bytes that differ from the stat's last good
 * DCB, and the first one (the clock bytes always differ by a few). Raw bytes
 * are left out (bytes=skipped) past HM_BADRX_HEX_PER_MIN lines a minute.
 * A reply that lost only its first byte (the master address) and passes its
 * CRC once that is put back is used, not retried, and logs a short
 * HMBRIDGE-RXFIXED line instead (issue #52).
 * reason=timeout lines are timeouts; the others add up to the crc + bad
 * counts. Per-stat tallies by reason are kept in PSRAM. */
typedef enum {
    HM_BADRX_TIMEOUT = 0, HM_BADRX_ECHO_ONLY, HM_BADRX_SHORT, HM_BADRX_LEN, HM_BADRX_CRC,
    HM_BADRX_DST, HM_BADRX_SRC, HM_BADRX_FUNC, HM_BADRX_COUNT, HM_BADRX_NOT_DCB,
    HM_BADRX_NOT_ACK, HM_BADRX_DRIVER, HM_BADRX_OTHER,
    HM_BADRX_REASONS
} hm_badrx_reason_t;

#define HM_BADRX_LINE_MAX    2560  /* PSRAM; a 512-byte reply is 1.5 KB of hex */
#define HM_BADRX_HEX_PER_MIN 30

typedef struct {
    uint32_t n[HM_BADRX_REASONS];
    uint32_t total;
    uint32_t late;          /* failures with a late tail */
    uint32_t joined_ok;     /* ... that made a valid frame with it */
    uint32_t uart_errors;   /* framing, parity, overflow in failed transactions */
    uint32_t max_gap_us;    /* longest silence inside a failed reply */
    uint32_t last_ms;
    uint32_t repaired;      /* good replies that had lost their first byte (not failures) */
    uint8_t  last_reason;
} hm_badrx_t;

const char *hm_badrx_reason_str(hm_badrx_reason_t r);
/* One stat's tallies since boot or the last clear. False if not kept. */
bool hm_poller_badrx(uint8_t addr, hm_badrx_t *out);

/* Names stats in the log lines. Called on the bus task: must not block
 * for long. Returns false for no name. */
typedef bool (*hm_poller_namer_t)(uint8_t addr, char *buf, size_t cap);
void hm_poller_set_namer(hm_poller_namer_t fn);

/* Print scheduler events to the log (on by default). */
void hm_poller_log_events(bool on);

#ifdef __cplusplus
}
#endif

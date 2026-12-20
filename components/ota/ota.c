/* SPDX-License-Identifier: Apache-2.0 */
/* Firmware updates: see ota.h. */
#include "ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_tls.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "ota_ver.h"
#include "weblog.h"

static const char *TAG = "ota";

#define GITHUB          "https://github.com/"
#define TASK_STACK      8192   /* the check task, in PSRAM */
/* The install task writes flash, which turns the cache off, so its stack
 * must be internal RAM (ESP-IDF asserts it). A whole GitHub (HTTPS) download
 * went 5.0 KB deep on the bench (stack line, Dec 2026). v0.7.3 cut it to
 * 6.5 KB because the 12-stat unit had no free block of 8 KB; with the static
 * data in PSRAM (issue #55) the largest block is about 70 KB, so it has its
 * 3 KB of margin back. */
#define INSTALL_STACK   8192
#define TIMEOUT_MS      15000
/* The download redirects to a signed URL of several hundred bytes, which
 * must fit in the client's header and request buffers. */
#define HTTP_RX_BUF     4096
#define HTTP_TX_BUF     2048
#define VERIFY_TICK_MS  10000

static SemaphoreHandle_t s_mu;
static ota_status_t s_st;
/* The check runs in a task of its own, made at the first check and kept:
 * its stack (8 KB) and control block are in PSRAM. Internal RAM is often
 * left with no free block of 8 KB (issue #55), so a stack there failed with
 * "Out of memory". The check never writes flash, so the cache is never off
 * while it runs. The download writes flash, so its task keeps its stack in
 * internal RAM and is made only for the download (it restarts the bridge
 * when it succeeds). */
static TaskHandle_t s_checker;
static bool s_busy;          /* a check or download is running */
static char *s_url;          /* 512 bytes in PSRAM, from ota_init */
#define URL_MAX 512
static ota_health_fn s_healthy;
static esp_timer_handle_t s_verify;

static void lock(void)   { xSemaphoreTake(s_mu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mu); }

const char *ota_state_str(ota_state_t s)
{
    switch (s) {
    case OTA_IDLE:        return "idle";
    case OTA_CHECKING:    return "checking";
    case OTA_UP_TO_DATE:  return "up to date";
    case OTA_AVAILABLE:   return "update available";
    case OTA_DOWNLOADING: return "downloading";
    case OTA_RESTARTING:  return "restarting";
    case OTA_FAILED:      return "failed";
    }
    return "?";
}

static void set_state(ota_state_t s, const char *err)
{
    lock();
    s_st.state = s;
    snprintf(s_st.error, sizeof s_st.error, "%s", err ? err : "");
    unlock();
}

static void fail(const char *why)
{
    ESP_LOGW(TAG, "%s", why);
    weblog_printf("HMBRIDGE-OTA result=FAIL why=\"%s\"\n", why);
    set_state(OTA_FAILED, why);
}

/* ---- what went wrong, for the log ------------------------------------------ */

/* The TLS layer's own error, which esp_http_client's error codes hide: a
 * failed read during the headers is only ESP_ERR_HTTP_FETCH_HEADER. */
static esp_err_t s_tls_err;
static int s_tls_code;

static esp_err_t diag_event(esp_http_client_event_t *e)
{
    if ((e->event_id == HTTP_EVENT_ERROR || e->event_id == HTTP_EVENT_DISCONNECTED) && e->data) {
        esp_err_t err;
        int code = 0;
        err = esp_tls_get_and_clear_last_error((esp_tls_error_handle_t)e->data, &code, NULL);
        if (err != ESP_OK && s_tls_err == ESP_OK) {
            s_tls_err = err;
            s_tls_code = code;
        }
    }
    return ESP_OK;
}

/* One line with the RAM a connection draws on, then and at its lowest since
 * boot: internal RAM (sockets, Wi-Fi, the task's stack), the internal DMA RAM
 * the AES engine needs, and PSRAM (TLS and HTTP buffers). */
static void heap_line(const char *when)
{
    weblog_printf("HMBRIDGE-OTA heap when=%s int_free=%u int_big=%u int_min=%u dma_big=%u psram_free=%u psram_big=%u\n", when,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
}

/* A connection that failed: the reason on the screen, and the detail behind
 * it (HTTP error, socket errno, TLS error and RAM) in the log. */
static void fail_net(const char *what, esp_err_t err, int sock_errno)
{
    weblog_printf("HMBRIDGE-OTA net err=%s errno=%d tls=%s tls_code=-0x%04x\n", esp_err_to_name(err), sock_errno,
                  esp_err_to_name(s_tls_err), (unsigned)-s_tls_code);
    heap_line("failed");
    char why[80];
    snprintf(why, sizeof why, "%s (%s)", what, esp_err_to_name(err));
    fail(why);
}

/* ---- the check: the latest release, from GitHub's API ----------------------- */

/* The API's reply has short headers (about 1.2 KB, where the github.com page
 * sends 5.5 KB of browser headers that grow over time) and gives the tag as
 * "tag_name" in its first 2 KB or so. The body is read in small pieces until
 * the tag is found, and the rest is never fetched. */
#define API              "https://api.github.com/repos/"
#define CHECK_RX_BUF     2048
#define CHECK_TX_BUF     1024
#define CHECK_READ       256
#define CHECK_BODY_MAX   (16 * 1024)

/* Reads the body until the tag is found. Its own function, so the read
 * buffer is not on the stack during the TLS handshake, its deepest point. */
static bool __attribute__((noinline)) read_tag(esp_http_client_handle_t c, ota_tag_scan_t *scan)
{
    char buf[CHECK_READ];
    int total = 0;
    while (total < CHECK_BODY_MAX) {
        const int n = esp_http_client_read(c, buf, sizeof buf);
        if (n <= 0) {
            return false;
        }
        total += n;
        if (ota_tag_scan_feed(scan, buf, (size_t)n)) {
            return true;
        }
    }
    return false;
}

static void do_check(void)
{
    char url[160];
    snprintf(url, sizeof url, API "%s/releases/latest", CONFIG_HM_OTA_REPO);
    s_tls_err = ESP_OK;
    s_tls_code = 0;
    heap_line("check");
    esp_http_client_config_t hc = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = TIMEOUT_MS,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = diag_event,
        .user_agent = "heatmiser-bridge", /* the API refuses a request without one */
        .buffer_size = CHECK_RX_BUF,
        .buffer_size_tx = CHECK_TX_BUF,
    };
    esp_http_client_handle_t c = esp_http_client_init(&hc);
    if (!c) {
        heap_line("failed");
        fail("Could not start the HTTP client");
        return;
    }
    esp_http_client_set_header(c, "Accept", "application/vnd.github+json");
    esp_http_client_set_header(c, "X-GitHub-Api-Version", "2022-11-28");

    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        const int en = esp_http_client_get_errno(c);
        esp_http_client_cleanup(c);
        fail_net("Could not reach GitHub", err, en);
        return;
    }
    const int64_t hdr = esp_http_client_fetch_headers(c);
    if (hdr < 0) {
        const int en = esp_http_client_get_errno(c);
        esp_http_client_cleanup(c);
        fail_net("No answer from GitHub", hdr == -ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : ESP_ERR_HTTP_FETCH_HEADER, en);
        return;
    }
    const int status = esp_http_client_get_status_code(c);
    ota_tag_scan_t scan;
    ota_tag_scan_init(&scan);
    const bool found = status == 200 && read_tag(c, &scan);
    esp_http_client_cleanup(c); /* closes without reading the rest */

    if (!found) {
        char why[80];
        if (status == 404) {
            snprintf(why, sizeof why, "No release found (is the repository public?)");
        } else if (status == 403 || status == 429) {
            snprintf(why, sizeof why, "GitHub is limiting requests: try again in an hour");
        } else if (status == 200) {
            snprintf(why, sizeof why, "GitHub's reply had no release tag");
        } else {
            snprintf(why, sizeof why, "GitHub answered HTTP %d", status);
        }
        fail(why);
        return;
    }
    const char *tag = scan.tag;
    lock();
    snprintf(s_st.latest, sizeof s_st.latest, "%s", tag);
    const bool newer = ota_ver_newer(tag, s_st.running);
    s_st.state = newer ? OTA_AVAILABLE : OTA_UP_TO_DATE;
    s_st.error[0] = '\0';
    unlock();
    ESP_LOGI(TAG, "latest release %s, running %s: %s", tag, s_st.running, newer ? "update available" : "up to date");
    weblog_printf("HMBRIDGE-OTA check latest=%s running=%s newer=%d\n", tag, s_st.running, newer);
}

/* ---- the download ----------------------------------------------------------- */

static void stack_line(const char *task, unsigned size);

static void do_install(void)
{
    ESP_LOGI(TAG, "downloading %s", s_url);
    weblog_printf("HMBRIDGE-OTA start url=%s\n", s_url);
    lock();
    s_st.state = OTA_DOWNLOADING;
    s_st.percent = 0;
    s_st.error[0] = '\0';
    unlock();
    s_tls_err = ESP_OK;
    s_tls_code = 0;
    heap_line("install");
    esp_http_client_config_t hc = {
        .url = s_url,
        .timeout_ms = TIMEOUT_MS,
        .keep_alive_enable = true,
        .event_handler = diag_event,
        .buffer_size = HTTP_RX_BUF,
        .buffer_size_tx = HTTP_TX_BUF,
    };
    if (strncmp(s_url, "https:", 6) == 0) {
        hc.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_https_ota_config_t oc = { .http_config = &hc };
    esp_https_ota_handle_t h = NULL;
    esp_err_t err = esp_https_ota_begin(&oc, &h);
    if (err != ESP_OK) {
        fail_net("Download did not start", err, 0);
        return;
    }
    esp_app_desc_t nd;
    err = esp_https_ota_get_img_desc(h, &nd);
    const esp_app_desc_t *me = esp_app_get_description();
    if (err != ESP_OK) {
        esp_https_ota_abort(h);
        fail("The file is not a firmware image");
        return;
    }
    if (strncmp(nd.project_name, me->project_name, sizeof nd.project_name) != 0) {
        esp_https_ota_abort(h);
        char why[80];
        snprintf(why, sizeof why, "Not bridge firmware (it is '%.32s')", nd.project_name);
        fail(why);
        return;
    }
    ESP_LOGI(TAG, "new firmware %s (built %s %s)", nd.version, nd.date, nd.time);
    const int size = esp_https_ota_get_image_size(h);
    int last = -10;
    while ((err = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        const int got = esp_https_ota_get_image_len_read(h);
        const int pct = size > 0 ? (int)((int64_t)got * 100 / size) : -1;
        lock();
        s_st.percent = pct;
        unlock();
        if (pct >= last + 10) {
            weblog_printf("HMBRIDGE-OTA progress=%d bytes=%d\n", pct, got);
            last = pct;
        }
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        fail_net("Download failed", err, 0);
        return;
    }
    err = esp_https_ota_finish(h); /* checks the image and sets it to boot */
    if (err != ESP_OK) {
        char why[80];
        if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
            snprintf(why, sizeof why, "The image is corrupt");
        } else {
            snprintf(why, sizeof why, "Install failed (%s)", esp_err_to_name(err));
        }
        fail(why);
        return;
    }
    weblog_printf("HMBRIDGE-OTA result=OK version=%s restarting\n", nd.version);
    heap_line("done");                    /* int_min: the whole download's low point */
    stack_line("install", INSTALL_STACK); /* the whole download's depth */
    lock();
    s_st.state = OTA_RESTARTING;
    s_st.percent = 100;
    snprintf(s_st.latest, sizeof s_st.latest, "%.31s", nd.version);
    unlock();
    vTaskDelay(pdMS_TO_TICKS(2000)); /* time for the screen to say so */
    esp_restart();
}

/* How deep the task's stack went: for sizing TASK_STACK. */
static void stack_line(const char *task, unsigned size)
{
    weblog_printf("HMBRIDGE-OTA stack task=%s size=%u free_min=%u\n", task, size,
                  (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void done(void)
{
    lock();
    s_busy = false;
    unlock();
}

static void check_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        do_check();
        stack_line("check", TASK_STACK);
        done();
    }
}

static void install_task(void *arg)
{
    (void)arg;
    do_install(); /* restarts the bridge if it succeeds */
    stack_line("install", INSTALL_STACK);
    done();
    vTaskDelete(NULL);
}

/* Starting a task failed: say which RAM ran out, on the screen and in the log. */
static void no_task(const char *what, const char *why)
{
    heap_line("failed");
    weblog_printf("HMBRIDGE-OTA result=FAIL why=\"no RAM for the %s task\"\n", what);
    lock();
    s_busy = false;
    s_st.state = OTA_FAILED;
    snprintf(s_st.error, sizeof s_st.error, "%s", why);
    unlock();
}

static esp_err_t start(bool check_only)
{
    lock();
    const bool busy = s_busy || s_st.state == OTA_RESTARTING;
    if (!busy) {
        s_busy = true;
        s_st.state = check_only ? OTA_CHECKING : OTA_DOWNLOADING;
        s_st.percent = 0;
        s_st.error[0] = '\0';
    }
    unlock();
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (check_only) {
        /* Core 0, with Wi-Fi and lwIP; core 1 belongs to the screen. */
        if (!s_checker &&
            xTaskCreatePinnedToCoreWithCaps(check_task, "ota_check", TASK_STACK, NULL, 3, &s_checker, 0,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            s_checker = NULL;
            no_task("check", "Out of memory (PSRAM)");
            return ESP_ERR_NO_MEM;
        }
        xTaskNotifyGive(s_checker);
        return ESP_OK;
    }
    if (xTaskCreate(install_task, "ota", INSTALL_STACK, NULL, 3, NULL) != pdPASS) {
        no_task("download", "Out of memory: restart the bridge and try again");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ota_check(void)
{
    return start(true);
}

esp_err_t ota_install(const char *url)
{
    if (url && url[0]) {
        if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
            return ESP_ERR_INVALID_ARG;
        }
        lock();
        const bool busy = s_busy;
        if (!busy) {
            snprintf(s_url, URL_MAX, "%s", url);
        }
        unlock();
        if (busy) {
            return ESP_ERR_INVALID_STATE;
        }
    } else {
        lock();
        const bool have = s_st.latest[0] && !s_busy;
        if (have) {
            snprintf(s_url, URL_MAX, GITHUB "%s/releases/download/%s/%s", CONFIG_HM_OTA_REPO, s_st.latest,
                     CONFIG_HM_OTA_ASSET);
        }
        unlock();
        if (!have) {
            return ESP_ERR_INVALID_STATE; /* check first */
        }
    }
    return start(false);
}

void ota_status(ota_status_t *out)
{
    lock();
    *out = s_st;
    unlock();
}

/* ---- the trial of a new firmware ------------------------------------------- */

static void verify_tick(void *arg)
{
    (void)arg;
    const int64_t up_s = esp_timer_get_time() / 1000000;
    if (up_s >= CONFIG_HM_OTA_VERIFY_S && (!s_healthy || s_healthy())) {
        esp_timer_stop(s_verify);
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
            ESP_LOGI(TAG, "new firmware %s is healthy: kept", s_st.running);
            weblog_printf("HMBRIDGE-OTA kept version=%s\n", s_st.running);
            lock();
            s_st.on_trial = false;
            unlock();
        }
        return;
    }
    if (up_s >= CONFIG_HM_OTA_ROLLBACK_S) {
        esp_timer_stop(s_verify);
        ESP_LOGE(TAG, "new firmware %s never got healthy: going back to the previous one", s_st.running);
        weblog_printf("HMBRIDGE-OTA rollback version=%s\n", s_st.running);
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

esp_err_t ota_init(ota_health_fn healthy)
{
    s_mu = xSemaphoreCreateMutex();
    s_url = heap_caps_calloc(1, URL_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_url) {
        s_url = calloc(1, URL_MAX);
    }
    if (!s_mu || !s_url) {
        return ESP_ERR_NO_MEM;
    }
    s_healthy = healthy;
    snprintf(s_st.running, sizeof s_st.running, "%.31s", esp_app_get_description()->version);
    s_st.percent = -1;
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_st.on_trial = true;
        ESP_LOGW(TAG, "new firmware %s on trial: kept after %d s if the bus answers, else rolled back by %d s",
                 s_st.running, CONFIG_HM_OTA_VERIFY_S, CONFIG_HM_OTA_ROLLBACK_S);
        weblog_printf("HMBRIDGE-OTA trial version=%s\n", s_st.running);
        const esp_timer_create_args_t ta = { .callback = verify_tick, .name = "ota_verify" };
        if (esp_timer_create(&ta, &s_verify) == ESP_OK) {
            esp_timer_start_periodic(s_verify, VERIFY_TICK_MS * 1000ull);
        }
    }
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t bd;
    if (bad && esp_ota_get_partition_description(bad, &bd) == ESP_OK) {
        s_st.rolled_back = true;
        snprintf(s_st.error, sizeof s_st.error, "Firmware %.32s did not start properly and was undone", bd.version);
        ESP_LOGW(TAG, "%s", s_st.error);
    }
    ESP_LOGI(TAG, "running %s from %s", s_st.running, run ? run->label : "?");
    return ESP_OK;
}

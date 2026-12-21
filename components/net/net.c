/* SPDX-License-Identifier: Apache-2.0 */
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "net";

#define RETRY_MIN_MS  2000
#define RETRY_MAX_MS  60000
#define JOIN_MS       15000   /* a join has this long before it counts as failed */
#define OP_STACK      6144    /* internal RAM, as it writes flash; only while it runs */

static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry;
static uint32_t s_retry_ms = RETRY_MIN_MS;
static volatile bool s_up, s_time_set, s_started;
static bool s_shared; /* Matter owns the Wi-Fi driver; we only watch it */
static volatile unsigned s_disconnects;
/* The one join, forget, scan or restore in progress. s_lock guards these. */
typedef enum { OP_NONE = 0, OP_JOIN, OP_FORGET, OP_SCAN, OP_RESTORE } op_t;
static SemaphoreHandle_t s_lock;
static volatile op_t s_op;
static wifi_config_t s_new;        /* what OP_JOIN tries */
static char s_target[33], s_fail_ssid[33];
static net_fail_t s_fail;
static net_ap_t s_aps[NET_APS_MAX];
static size_t s_ap_count;
static net_scan_state_t s_scan;
static net_owner_t s_owner;
static EventGroupHandle_t s_ev;
#define EV_DOWN   BIT0
#define EV_IP     BIT1
#define EV_CANCEL BIT2
#define EV_LINK   BIT3  /* connected, before an IP address */
static volatile unsigned s_reason; /* of the last EV_DOWN */

static char s_tz[64] = NET_TZ_DEFAULT;

static bool configured(char *ssid, size_t cap)
{
    wifi_config_t c;
    if (esp_wifi_get_config(WIFI_IF_STA, &c) != ESP_OK || !c.sta.ssid[0]) {
        return false;
    }
    if (ssid) {
        snprintf(ssid, cap, "%.32s", (const char *)c.sta.ssid);
    }
    return true;
}

static void retry_cb(void *arg)
{
    (void)arg;
    if (!s_shared && s_op == OP_NONE && !s_up && configured(NULL, 0)) {
        esp_wifi_connect();
    }
}

/*
 * One "Wi-Fi:" line per state change, so the boot log says what the driver's
 * "wifi:Haven't to connect to a suitable AP now!" warning can't: whether a
 * network is saved, a join is running, or a reconnect is pending.
 */
typedef enum { ST_UNKNOWN, ST_NONE, ST_JOINING, ST_DOWN, ST_UP } wifi_state_t;
static volatile wifi_state_t s_state;

static const char *reason_name(unsigned r)
{
    static const struct { uint8_t code; const char *name; } k[] = {
        { WIFI_REASON_UNSPECIFIED, "UNSPECIFIED" },
        { WIFI_REASON_AUTH_EXPIRE, "AUTH_EXPIRE" },
        { WIFI_REASON_AUTH_LEAVE, "AUTH_LEAVE" },
        { WIFI_REASON_DISASSOC_DUE_TO_INACTIVITY, "INACTIVITY" },
        { WIFI_REASON_ASSOC_TOOMANY, "ASSOC_TOOMANY" },
        { WIFI_REASON_ASSOC_LEAVE, "ASSOC_LEAVE" },
        { WIFI_REASON_ASSOC_NOT_AUTHED, "ASSOC_NOT_AUTHED" },
        { WIFI_REASON_MIC_FAILURE, "MIC_FAILURE" },
        { WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT, "4WAY_HANDSHAKE_TIMEOUT" },
        { WIFI_REASON_GROUP_KEY_UPDATE_TIMEOUT, "GROUP_KEY_UPDATE_TIMEOUT" },
        { WIFI_REASON_802_1X_AUTH_FAILED, "802_1X_AUTH_FAILED" },
        { WIFI_REASON_MISSING_ACKS, "MISSING_ACKS" },
        { WIFI_REASON_STA_LEAVING, "STA_LEAVING" },
        { WIFI_REASON_TIMEOUT, "TIMEOUT" },
        { WIFI_REASON_PEER_INITIATED, "PEER_INITIATED" },
        { WIFI_REASON_AP_INITIATED, "AP_INITIATED" },
        { WIFI_REASON_BEACON_TIMEOUT, "BEACON_TIMEOUT" },
        { WIFI_REASON_NO_AP_FOUND, "NO_AP_FOUND" },
        { WIFI_REASON_AUTH_FAIL, "AUTH_FAIL" },
        { WIFI_REASON_ASSOC_FAIL, "ASSOC_FAIL" },
        { WIFI_REASON_HANDSHAKE_TIMEOUT, "HANDSHAKE_TIMEOUT" },
        { WIFI_REASON_CONNECTION_FAIL, "CONNECTION_FAIL" },
        { WIFI_REASON_AP_TSF_RESET, "AP_TSF_RESET" },
        { WIFI_REASON_ROAMING, "ROAMING" },
        { WIFI_REASON_SA_QUERY_TIMEOUT, "SA_QUERY_TIMEOUT" },
        { WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY, "NO_AP_FOUND_W_COMPATIBLE_SECURITY" },
        { WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD, "NO_AP_FOUND_IN_AUTHMODE_THRESHOLD" },
        { WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD, "NO_AP_FOUND_IN_RSSI_THRESHOLD" },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        if (k[i].code == r) {
            return k[i].name;
        }
    }
    return "OTHER";
}

/* Not associated: say whether a network is saved (so a join is running) or not. */
static void report_idle(void)
{
    char ssid[33];
    if (configured(ssid, sizeof ssid)) {
        if (s_state != ST_JOINING) {
            s_state = ST_JOINING;
            ESP_LOGI(TAG, "Wi-Fi: joining '%s' (scan/association in progress). A driver \"suitable AP\" "
                          "warning before this completes is normal.", ssid);
        }
    } else if (s_state != ST_NONE) {
        s_state = ST_NONE;
        ESP_LOGI(TAG, "Wi-Fi: no network saved. Commission with a Matter controller, use "
                      "Settings > Wi-Fi on the screen, or run 'wifi join <ssid> <password>'.");
    }
}

static void report_up(const esp_ip4_addr_t *ip)
{
    s_state = ST_UP;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi: connected to '%.32s', IP " IPSTR ", RSSI %d dBm", (const char *)ap.ssid,
                 IP2STR(ip), ap.rssi);
    } else {
        ESP_LOGI(TAG, "Wi-Fi: connected, IP " IPSTR, IP2STR(ip));
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!s_shared && s_op == OP_NONE && configured(NULL, 0)) {
            esp_wifi_connect();
        }
        report_idle();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_ev, EV_LINK);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ev, EV_LINK);
        const wifi_event_sta_disconnected_t *d = data;
        bool was_up = s_up;
        if (s_op != OP_NONE) { /* its task decides what happens next */
            s_up = false;
            s_reason = d ? d->reason : 0;
            ESP_LOGI(TAG, "Wi-Fi: down (reason %u: %s)", s_reason, reason_name(s_reason));
            xEventGroupSetBits(s_ev, EV_DOWN);
            return;
        }
        if (s_up) {
            s_disconnects++;
        }
        s_up = false;
        if (!configured(NULL, 0)) {
            report_idle(); /* 'wifi forget' */
            return;
        }
        s_state = ST_DOWN;
        unsigned r = d ? d->reason : 0;
        int n = d ? (d->ssid_len > 32 ? 32 : d->ssid_len) : 0;
        const char *ssid = d ? (const char *)d->ssid : "";
        const char *what = was_up ? "lost" : "could not join";
        if (s_shared) {
            ESP_LOGW(TAG, "Wi-Fi: %s '%.*s' (reason %u: %s); Matter will reconnect", what, n, ssid, r,
                     reason_name(r));
            return; /* Matter reconnects */
        }
        ESP_LOGW(TAG, "Wi-Fi: %s '%.*s' (reason %u: %s); retrying in %u s", what, n, ssid, r,
                 reason_name(r), (unsigned)(s_retry_ms / 1000));
        esp_timer_stop(s_retry);
        esp_timer_start_once(s_retry, (uint64_t)s_retry_ms * 1000);
        s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_up = true;
        s_retry_ms = RETRY_MIN_MS;
        report_up(&e->ip_info.ip);
        xEventGroupSetBits(s_ev, EV_IP);
    }
}

static void time_synced(struct timeval *tv)
{
    (void)tv;
    if (!s_time_set) {
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char buf[40];
        strftime(buf, sizeof buf, "%a %d %b %Y %H:%M:%S %Z", &tm);
        ESP_LOGI(TAG, "clock set by SNTP: %s", buf);
    }
    s_time_set = true;
}

static void load_tz(void)
{
    nvs_handle_t h;
    if (nvs_open("ui", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof s_tz;
        if (nvs_get_str(h, "tz", s_tz, &len) != ESP_OK) {
            snprintf(s_tz, sizeof s_tz, "%s", NET_TZ_DEFAULT);
        }
        nvs_close(h);
    }
    setenv("TZ", s_tz, 1);
    tzset();
}

static void start_sntp(void)
{
    esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sc.sync_cb = time_synced;
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sc));
}

/* ---- join, forget and scan ---------------------------------------------------------
 * Matter reconnects the station by itself, every 100 ms when it is down, so it
 * is held off while the network changes or a scan needs the radio. */

/* The network to go back to, as the driver's own config: in NVS from before a
 * join changes the driver's saved network until the join has worked or been
 * undone. Found at boot, the power went during a join. */
static void backup_save(const wifi_config_t *c)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "prev", c, sizeof *c);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void backup_clear(void)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "prev");
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool backup_load(wifi_config_t *c)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = sizeof *c;
    const bool ok = nvs_get_blob(h, "prev", c, &len) == ESP_OK && len == sizeof *c;
    nvs_close(h);
    return ok;
}

static bool hold(bool on)
{
    return !s_shared || !s_owner.hold || s_owner.hold(on);
}

static void tell_saved(const wifi_config_t *c)
{
    if (s_shared && s_owner.saved) {
        char ssid[33], pass[65];
        snprintf(ssid, sizeof ssid, "%.32s", (const char *)c->sta.ssid);
        snprintf(pass, sizeof pass, "%.64s", (const char *)c->sta.password);
        s_owner.saved(ssid, pass);
        memset(pass, 0, sizeof pass);
    }
}

static void fail_set(net_fail_t f, const char *ssid)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_fail = f;
    snprintf(s_fail_ssid, sizeof s_fail_ssid, "%s", ssid);
    xSemaphoreGive(s_lock);
}

/* Leave the network, or stop trying to join one. */
static void drop(void)
{
    wifi_ap_record_t ap;
    const bool on = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    xEventGroupClearBits(s_ev, EV_DOWN);
    esp_wifi_disconnect();
    xEventGroupWaitBits(s_ev, EV_DOWN, pdTRUE, pdFALSE, pdMS_TO_TICKS(on ? 1000 : 300));
    s_up = false;
}

static esp_err_t set_config(wifi_config_t *c)
{
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 10; i++) {
        err = esp_wifi_set_config(WIFI_IF_STA, c);
        if (err != ESP_ERR_WIFI_STATE) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100)); /* still letting go of the last connect */
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi: network not saved: %s", esp_err_to_name(err));
    }
    return err;
}

/* Try the network now in the driver until it works, clearly won't, or time is up. */
static net_fail_t try_connect(bool *cancelled)
{
    const int64_t end = esp_timer_get_time() + JOIN_MS * 1000LL;
    net_fail_t why = NET_FAIL_TIMEOUT;
    int seen[NET_FAIL_COUNT] = { 0 };
    bool again = true;
    for (;;) {
        const int64_t left = (end - esp_timer_get_time()) / 1000;
        if (left <= 0) {
            break;
        }
        if (again) {
            xEventGroupClearBits(s_ev, EV_DOWN | EV_IP | EV_LINK);
            const esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Wi-Fi: connect: %s", esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            again = false;
        }
        const EventBits_t b = xEventGroupWaitBits(s_ev, EV_DOWN | EV_IP | EV_CANCEL, pdFALSE, pdFALSE,
                                                  pdMS_TO_TICKS(left));
        if (b & EV_CANCEL) {
            *cancelled = true;
            return NET_FAIL_NONE;
        }
        if (b & EV_DOWN) {
            /* Twice the same clear answer is enough; once can be a bad moment. */
            const net_fail_t f = net_fail_from_reason(s_reason);
            if (f != NET_FAIL_TIMEOUT) {
                why = f;
                if (++seen[f] >= 2) {
                    return f;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(300));
            again = true;
            continue;
        }
        if (b & EV_IP) {
            return NET_FAIL_NONE;
        }
    }
    wifi_ap_record_t ap;
    return net_fail_at_timeout(xEventGroupGetBits(s_ev) & EV_LINK, esp_wifi_sta_get_ap_info(&ap) == ESP_OK,
                               s_new.sta.password[0] != 0, why);
}

static void do_join(void)
{
    if (!hold(true)) {
        fail_set(NET_FAIL_BUSY, s_target);
        return;
    }
    wifi_config_t old = { 0 };
    esp_wifi_get_config(WIFI_IF_STA, &old);
    backup_save(&old);
    drop();
    bool cancelled = false;
    net_fail_t f = NET_FAIL_TIMEOUT;
    if (set_config(&s_new) == ESP_OK) {
        s_state = ST_UNKNOWN; /* always say which network we are now joining */
        report_idle();
        f = try_connect(&cancelled);
    }
    if (f == NET_FAIL_NONE && !cancelled) {
        tell_saved(&s_new);
        backup_clear();
    } else {
        ESP_LOGW(TAG, "Wi-Fi: '%s' %s; back to %s%.32s%s", s_target, cancelled ? "cancelled" : "not joined",
                 old.sta.ssid[0] ? "'" : "no network", (const char *)old.sta.ssid, old.sta.ssid[0] ? "'" : "");
        drop();
        if (set_config(&old) == ESP_OK) {
            backup_clear(); /* else the next boot tries again */
        }
        if (!cancelled) {
            fail_set(f, s_target);
        }
    }
    memset(&old, 0, sizeof old);
}

static void do_forget(void)
{
    if (!hold(true)) {
        char ssid[33] = "";
        configured(ssid, sizeof ssid);
        fail_set(NET_FAIL_BUSY, ssid);
        return;
    }
    drop();
    wifi_config_t none = { 0 };
    if (set_config(&none) == ESP_OK) {
        tell_saved(&none);
    }
}

static void do_restore(void)
{
    wifi_config_t old;
    if (!backup_load(&old) || !hold(true)) {
        return;
    }
    ESP_LOGW(TAG, "Wi-Fi: the bridge restarted while joining a network; going back to the one before");
    drop();
    if (set_config(&old) == ESP_OK) {
        tell_saved(&old);
        backup_clear();
    }
    memset(&old, 0, sizeof old);
}

static void do_scan(void)
{
    /* The driver won't scan while it is connecting, which with the router gone
     * is all the time. */
    const bool held = !s_up;
    esp_err_t err = ESP_ERR_NOT_ALLOWED;
    wifi_ap_record_t *rec = NULL;
    uint16_t n = 0;
    if (!held || hold(true)) {
        if (held) {
            drop();
        }
        err = esp_wifi_scan_start(NULL, true);
        if (err == ESP_OK) {
            err = esp_wifi_scan_get_ap_num(&n);
        }
        if (err == ESP_OK && n && !(rec = calloc(n, sizeof *rec))) {
            esp_wifi_clear_ap_list();
            err = ESP_ERR_NO_MEM;
        }
        if (rec) {
            err = esp_wifi_scan_get_ap_records(&n, rec); /* frees the driver's copy */
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_ap_count = 0;
    for (uint16_t i = 0; err == ESP_OK && rec && i < n; i++) {
        s_ap_count = net_ap_add(s_aps, s_ap_count, (const char *)rec[i].ssid, rec[i].rssi,
                                rec[i].authmode != WIFI_AUTH_OPEN);
    }
    s_scan = err == ESP_OK ? NET_SCAN_DONE : NET_SCAN_FAILED;
    xSemaphoreGive(s_lock);
    free(rec);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi: scan found %u access points, %u networks", n, (unsigned)s_ap_count);
    } else {
        ESP_LOGW(TAG, "Wi-Fi: scan failed: %s", esp_err_to_name(err));
    }
}

static void op_task(void *arg)
{
    (void)arg;
    switch (s_op) {
    case OP_JOIN:    do_join(); break;
    case OP_FORGET:  do_forget(); break;
    case OP_SCAN:    do_scan(); break;
    case OP_RESTORE: do_restore(); break;
    default: break;
    }
    ESP_LOGD(TAG, "op stack: %u bytes never used", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_new, 0, sizeof s_new);
    s_op = OP_NONE; /* events go the normal way again */
    xSemaphoreGive(s_lock);
    hold(false);
    if (!s_up) {
        s_state = ST_UNKNOWN;
        report_idle();
        if (!s_shared && configured(NULL, 0)) {
            s_retry_ms = RETRY_MIN_MS;
            esp_wifi_connect();
        }
    }
    vTaskDelete(NULL);
}

/* Call with s_lock held and s_op OP_NONE; what the task needs is already set. */
static esp_err_t op_start(op_t op)
{
    esp_timer_stop(s_retry);
    xEventGroupClearBits(s_ev, EV_DOWN | EV_IP | EV_CANCEL);
    s_op = op;
    if (xTaskCreate(op_task, "net_op", OP_STACK, NULL, 4, NULL) != pdPASS) {
        s_op = OP_NONE;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t op_begin(void)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_op != OP_NONE) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t net_join(const char *ssid, const char *password)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || (password && strlen(password) > 63)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = op_begin();
    if (err != ESP_OK) {
        return err;
    }
    memset(&s_new, 0, sizeof s_new);
    memcpy(s_new.sta.ssid, ssid, strlen(ssid));
    if (password) {
        memcpy(s_new.sta.password, password, strlen(password));
    }
    s_new.sta.threshold.authmode = password && password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    s_new.sta.pmf_cfg.capable = true;
    s_new.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    s_new.sta.scan_method = WIFI_ALL_CHANNEL_SCAN; /* the strongest point of a mesh, not the first */
    s_new.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    snprintf(s_target, sizeof s_target, "%s", ssid);
    s_fail = NET_FAIL_NONE;
    err = op_start(OP_JOIN);
    xSemaphoreGive(s_lock);
    return err;
}

void net_join_cancel(void)
{
    if (s_started && s_op == OP_JOIN) {
        xEventGroupSetBits(s_ev, EV_CANCEL);
    }
}

esp_err_t net_forget(void)
{
    esp_err_t err = op_begin();
    if (err == ESP_OK) {
        s_fail = NET_FAIL_NONE;
        err = op_start(OP_FORGET);
        xSemaphoreGive(s_lock);
    }
    return err;
}

void net_fail_clear(void)
{
    s_fail = NET_FAIL_NONE;
}

esp_err_t net_scan(void)
{
    esp_err_t err = op_begin();
    if (err == ESP_OK) {
        s_scan = NET_SCAN_RUNNING;
        s_ap_count = 0;
        err = op_start(OP_SCAN);
        if (err != ESP_OK) {
            s_scan = NET_SCAN_FAILED;
        }
        xSemaphoreGive(s_lock);
    }
    return err;
}

void net_scan_clear(void)
{
    if (!s_started) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_scan != NET_SCAN_RUNNING) {
        s_scan = NET_SCAN_IDLE;
        s_ap_count = 0;
    }
    xSemaphoreGive(s_lock);
}

net_scan_state_t net_scan_result(net_ap_t *out, size_t *n)
{
    *n = 0;
    if (!s_started) {
        return NET_SCAN_IDLE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const net_scan_state_t st = s_scan;
    if (st == NET_SCAN_DONE) {
        *n = s_ap_count;
        memcpy(out, s_aps, s_ap_count * sizeof s_aps[0]);
    }
    xSemaphoreGive(s_lock);
    return st;
}

/* Before anything can be started or an event can arrive. */
static void op_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(s_lock && s_ev ? ESP_OK : ESP_ERR_NO_MEM);
}

esp_err_t net_attach(const net_owner_t *owner)
{
    load_tz();
    s_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    wifi_mode_t mode;
    if (!s_netif || esp_wifi_get_mode(&mode) != ESP_OK) {
        return ESP_ERR_INVALID_STATE; /* Matter has not set up Wi-Fi, or it failed */
    }
    s_shared = true;
    s_owner = *owner;
    op_init();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_retry));
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK && ip.ip.addr) {
        s_up = true; /* joined before we started watching */
    }
    s_started = true;
    start_sntp();
    if (s_up) {
        report_up(&ip.ip);
    } else {
        report_idle(); /* Matter drives the join */
    }
    wifi_config_t prev;
    if (backup_load(&prev) && op_begin() == ESP_OK) {
        op_start(OP_RESTORE);
        xSemaphoreGive(s_lock);
    }
    memset(&prev, 0, sizeof prev);
    return ESP_OK;
}

esp_err_t net_init(void)
{
    load_tz();
    op_init();
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    /* Matter may have made the station interface before its Wi-Fi start failed. */
    s_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!s_netif) {
        s_netif = esp_netif_create_default_wifi_sta();
    }
    esp_netif_set_hostname(s_netif, "heatmiser-bridge");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&ta, &s_retry));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    wifi_config_t prev;
    if (backup_load(&prev) && set_config(&prev) == ESP_OK) {
        backup_clear(); /* the power went during a join */
    }
    memset(&prev, 0, sizeof prev);
    ESP_ERROR_CHECK(esp_wifi_start());
    s_started = true;
    start_sntp();
    report_idle();
    return ESP_OK;
}

void net_status(net_status_t *o)
{
    memset(o, 0, sizeof *o);
    if (!s_started) {
        return;
    }
    o->configured = configured(o->ssid, sizeof o->ssid);
    o->up = s_up;
    o->disconnects = s_disconnects;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    o->joining = s_op == OP_JOIN;
    if (o->joining) {
        snprintf(o->target, sizeof o->target, "%s", s_target);
    } else if (s_fail != NET_FAIL_NONE) {
        o->fail = s_fail;
        snprintf(o->fail_ssid, sizeof o->fail_ssid, "%s", s_fail_ssid);
    }
    xSemaphoreGive(s_lock);
    if (s_up) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
            snprintf(o->ip, sizeof o->ip, IPSTR, IP2STR(&ip.ip));
            snprintf(o->gw, sizeof o->gw, IPSTR, IP2STR(&ip.gw));
        }
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            o->rssi = ap.rssi;
        }
    }
}

bool net_time_set(void)
{
    return s_time_set;
}

esp_err_t net_set_tz(const char *tz)
{
    if (!tz || !tz[0] || strlen(tz) >= sizeof s_tz) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_tz, sizeof s_tz, "%s", tz);
    setenv("TZ", s_tz, 1);
    tzset();
    nvs_handle_t h;
    esp_err_t err = nvs_open("ui", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "tz", s_tz);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    return err;
}

const char *net_tz(void)
{
    return s_tz;
}

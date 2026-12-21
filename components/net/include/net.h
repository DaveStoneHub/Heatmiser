/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Wi-Fi station and the clock: joins the saved network at boot, reconnects
 * with back-off, syncs time over SNTP and applies the saved timezone.
 * With Matter, the Matter stack owns the Wi-Fi driver and joins the network
 * the controller gives it at pairing (or one set with 'wifi join'); net then
 * only watches it, and runs the clock.
 *
 * net_join, net_forget and net_scan return at once and work in a short-lived
 * task. A join that fails goes back to the network used before, so a mistyped
 * password can't leave the bridge offline. The old network is also kept in
 * NVS during the attempt, for a power cut in the middle of it.
 */
#pragma once
#include <stdbool.h>

#include "esp_err.h"
#include "net_util.h"

#ifdef __cplusplus
extern "C" {
#endif

/* UK by default: GMT, BST from the last Sunday in March to the last in October. */
#define NET_TZ_DEFAULT "GMT0BST,M3.5.0/1,M10.5.0"

typedef struct {
    bool configured;     /* an SSID is saved */
    bool up;             /* associated and has an IP */
    char ssid[33];
    char ip[16];
    char gw[16];
    int  rssi;
    unsigned disconnects;
    bool joining;        /* net_join is trying target */
    char target[33];
    net_fail_t fail;     /* the last net_join failed: why, and on what */
    char fail_ssid[33];
} net_status_t;

/* How Matter shares the Wi-Fi driver with net. Called from net's own task. */
typedef struct {
    /* true: leave the station alone; false if it can't, because a controller
     * is setting up Wi-Fi now. hold(false) lets Matter connect again. */
    bool (*hold)(bool on);
    /* The saved network is now this one ("" = none). */
    void (*saved)(const char *ssid, const char *password);
} net_owner_t;

typedef enum { NET_SCAN_IDLE = 0, NET_SCAN_RUNNING, NET_SCAN_DONE, NET_SCAN_FAILED } net_scan_state_t;

esp_err_t net_init(void);  /* needs nvs_flash_init() first */
/* Instead of net_init when Matter has started Wi-Fi. */
esp_err_t net_attach(const net_owner_t *owner);
/* ESP_ERR_INVALID_STATE if a join, forget or scan is already running. */
esp_err_t net_join(const char *ssid, const char *password);
void net_join_cancel(void);
esp_err_t net_forget(void);
void net_fail_clear(void);   /* the user has seen the failure */
esp_err_t net_scan(void);
void net_scan_clear(void);
/* Copies up to NET_APS_MAX networks, strongest first. */
net_scan_state_t net_scan_result(net_ap_t *out, size_t *n);
void net_status(net_status_t *out);

bool net_time_set(void);
esp_err_t net_set_tz(const char *posix_tz);
const char *net_tz(void);

#ifdef __cplusplus
}
#endif

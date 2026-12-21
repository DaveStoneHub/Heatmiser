/* SPDX-License-Identifier: Apache-2.0 */
/* The parts of Wi-Fi setup that need no driver, so the host tests cover them:
 * what a disconnect reason means to a person, and tidying a scan. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NET_FAIL_NONE = 0,
    NET_FAIL_TIMEOUT,        /* no answer in time, or a reason we can't name */
    NET_FAIL_PASSWORD,
    NET_FAIL_NOT_FOUND,
    NET_FAIL_SECURITY,       /* the network wants another kind of security */
    NET_FAIL_NO_IP,          /* joined, but the router gave no address */
    NET_FAIL_BUSY,           /* a Matter controller is setting up the bridge */
    NET_FAIL_COUNT
} net_fail_t;

/* reason is the driver's wifi_err_reason_t. */
net_fail_t net_fail_from_reason(unsigned reason);
/* Time ran out. linked: the driver said it was connected, password and all.
 * attached: it is on an access point. With a wrong password the driver can
 * work through a network's access points without reporting any failure, so
 * attached and never linked means the password. seen is the last clear
 * reason, or NET_FAIL_TIMEOUT. */
net_fail_t net_fail_at_timeout(bool linked, bool attached, bool has_password, net_fail_t seen);

#define NET_APS_MAX 20
typedef struct {
    char   ssid[33];
    int8_t rssi;
    bool   secured;
} net_ap_t;

/* Add one scan result to a list of n: hidden (empty) names are dropped, a
 * name already there keeps its strongest signal, and the list stays sorted
 * strongest first with at most NET_APS_MAX entries. Returns the new n. */
size_t net_ap_add(net_ap_t *list, size_t n, const char *ssid, int8_t rssi, bool secured);

#ifdef __cplusplus
}
#endif

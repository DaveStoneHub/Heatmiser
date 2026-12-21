/* SPDX-License-Identifier: Apache-2.0 */
#include "net_util.h"

#include <string.h>

net_fail_t net_fail_from_reason(unsigned r)
{
    switch (r) {
    case 14:  /* MIC_FAILURE */
    case 15:  /* 4WAY_HANDSHAKE_TIMEOUT: a wrong WPA2 password */
    case 202: /* AUTH_FAIL: a wrong WPA3 password */
    case 204: /* HANDSHAKE_TIMEOUT */
        return NET_FAIL_PASSWORD;
    case 201: /* NO_AP_FOUND */
    case 212: /* NO_AP_FOUND_IN_RSSI_THRESHOLD */
        return NET_FAIL_NOT_FOUND;
    case 210: /* NO_AP_FOUND_W_COMPATIBLE_SECURITY */
    case 211: /* NO_AP_FOUND_IN_AUTHMODE_THRESHOLD */
        return NET_FAIL_SECURITY;
    default:
        return NET_FAIL_TIMEOUT;
    }
}

net_fail_t net_fail_at_timeout(bool linked, bool attached, bool has_password, net_fail_t seen)
{
    if (linked) {
        return NET_FAIL_NO_IP;
    }
    return attached && has_password ? NET_FAIL_PASSWORD : seen;
}

size_t net_ap_add(net_ap_t *list, size_t n, const char *ssid, int8_t rssi, bool secured)
{
    if (!ssid || !ssid[0]) {
        return n;
    }
    size_t i;
    for (i = 0; i < n; i++) {
        if (strcmp(list[i].ssid, ssid) == 0) {
            if (list[i].rssi >= rssi) {
                return n;
            }
            /* Take the weaker one out, then put this one in its place. */
            memmove(&list[i], &list[i + 1], (n - i - 1) * sizeof list[0]);
            n--;
            break;
        }
    }
    for (i = 0; i < n && list[i].rssi >= rssi; i++) {
    }
    if (i >= NET_APS_MAX) {
        return n;
    }
    if (n == NET_APS_MAX) {
        n--; /* the weakest falls off the end */
    }
    memmove(&list[i + 1], &list[i], (n - i) * sizeof list[0]);
    memset(&list[i], 0, sizeof list[0]);
    strncpy(list[i].ssid, ssid, sizeof list[i].ssid - 1);
    list[i].rssi = rssi;
    list[i].secured = secured;
    return n + 1;
}

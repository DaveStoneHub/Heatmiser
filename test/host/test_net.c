/* SPDX-License-Identifier: Apache-2.0 */
/* Wi-Fi setup: what a failed join tells the user, and the scan list. */
#include <stdio.h>
#include <string.h>

#include "net_util.h"
#include "test_util.h"

static void test_reasons(void)
{
    CHECK_EQ(net_fail_from_reason(15), NET_FAIL_PASSWORD);
    CHECK_EQ(net_fail_from_reason(204), NET_FAIL_PASSWORD);
    CHECK_EQ(net_fail_from_reason(202), NET_FAIL_PASSWORD);
    CHECK_EQ(net_fail_from_reason(201), NET_FAIL_NOT_FOUND);
    CHECK_EQ(net_fail_from_reason(211), NET_FAIL_SECURITY);
    CHECK_EQ(net_fail_from_reason(2), NET_FAIL_TIMEOUT);
    CHECK_EQ(net_fail_from_reason(0), NET_FAIL_TIMEOUT);
}

static void test_timeout(void)
{
    /* Seen on the bench: a wrong password, still on an access point at 15 s. */
    CHECK_EQ(net_fail_at_timeout(false, true, true, NET_FAIL_TIMEOUT), NET_FAIL_PASSWORD);
    CHECK_EQ(net_fail_at_timeout(true, true, true, NET_FAIL_TIMEOUT), NET_FAIL_NO_IP);
    CHECK_EQ(net_fail_at_timeout(true, true, false, NET_FAIL_TIMEOUT), NET_FAIL_NO_IP);
    CHECK_EQ(net_fail_at_timeout(false, true, false, NET_FAIL_TIMEOUT), NET_FAIL_TIMEOUT);
    CHECK_EQ(net_fail_at_timeout(false, false, true, NET_FAIL_TIMEOUT), NET_FAIL_TIMEOUT);
    CHECK_EQ(net_fail_at_timeout(false, false, true, NET_FAIL_NOT_FOUND), NET_FAIL_NOT_FOUND);
}

static void test_scan_list(void)
{
    net_ap_t l[NET_APS_MAX];
    size_t n = 0;
    n = net_ap_add(l, n, "", -30, true); /* hidden */
    CHECK_EQ(n, 0);
    n = net_ap_add(l, n, "Mesh", -70, true);
    n = net_ap_add(l, n, "Cafe", -60, false);
    n = net_ap_add(l, n, "Mesh", -80, true); /* a weaker point of the same network */
    CHECK_EQ(n, 2);
    CHECK(!strcmp(l[0].ssid, "Cafe") && !l[0].secured);
    n = net_ap_add(l, n, "Mesh", -50, true); /* a stronger one moves it up */
    CHECK_EQ(n, 2);
    CHECK(!strcmp(l[0].ssid, "Mesh") && l[0].secured);
    CHECK_EQ(l[0].rssi, -50);
    CHECK(!strcmp(l[1].ssid, "Cafe"));
    n = net_ap_add(l, n, "12345678901234567890123456789012", -90, true); /* 32 characters */
    CHECK_EQ(strlen(l[2].ssid), 32);
}

static void test_scan_list_full(void)
{
    net_ap_t l[NET_APS_MAX];
    size_t n = 0;
    char name[8];
    for (int i = 0; i < NET_APS_MAX + 5; i++) {
        snprintf(name, sizeof name, "n%d", i);
        n = net_ap_add(l, n, name, (int8_t)(-90 + i), true); /* each stronger than the last */
    }
    CHECK_EQ(n, NET_APS_MAX);
    CHECK_EQ(l[0].rssi, -90 + NET_APS_MAX + 4);
    CHECK_EQ(l[NET_APS_MAX - 1].rssi, -85);
    n = net_ap_add(l, n, "weak", -99, true); /* no room */
    CHECK_EQ(n, NET_APS_MAX);
    CHECK_EQ(l[NET_APS_MAX - 1].rssi, -85);
    n = net_ap_add(l, n, l[NET_APS_MAX - 1].ssid, -20, true); /* the last one moves to the front */
    CHECK_EQ(n, NET_APS_MAX);
    CHECK_EQ(l[0].rssi, -20);
    for (size_t i = 1; i < n; i++) {
        CHECK(l[i - 1].rssi >= l[i].rssi);
    }
}

void test_net_all(void)
{
    test_reasons();
    test_timeout();
    test_scan_list();
    test_scan_list_full();
}

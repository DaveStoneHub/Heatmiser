/* SPDX-License-Identifier: Apache-2.0 */
/* The read-only web console on port 80 (issue #48): live log and health line. */
#pragma once
#include "esp_err.h"

/* Start the server. Safe before Wi-Fi is up: it answers once there is an IP.
 * Does nothing when CONFIG_HM_WEB_CONSOLE is off. */
esp_err_t web_console_start(void);

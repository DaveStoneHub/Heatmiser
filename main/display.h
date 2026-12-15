/* SPDX-License-Identifier: Apache-2.0 */
/* Display glue: the UI console, the saved screen timeout and accent colour. */
#pragma once
#include <stdint.h>

void ui_register_commands(void);

/* Load the saved screen timeout. */
uint32_t display_saved_blank_timeout(void);
/* Load the saved accent colour preset. */
int display_saved_accent(void);

/* Milestone 6: the hourly health line and the health, ota and pin commands. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

/* Room for either line below. */
#define HEALTH_LINE_MAX 512

void health_register_commands(void);
void health_print(void);
/* The health line, without a newline; returns its length. */
size_t health_format(char *buf, size_t cap);
/* One line of free RAM: internal, internal DMA and PSRAM, as the OTA heap line. */
size_t health_heap_format(char *buf, size_t cap);
/* For the trial of a new firmware: the bus works. */
bool health_ok(void);

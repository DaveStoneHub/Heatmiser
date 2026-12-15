/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Firmware version strings, for the update check. Pure C (host tested).
 *
 * Releases are tagged vMAJOR.MINOR.PATCH. A build from git between releases
 * has a version like "v0.6.0-3-gabc1234-dirty" (git describe), or just a
 * commit hash before the first tag.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int major, minor, patch;
    bool exact;          /* nothing after the three numbers: a release build */
} ota_ver_t;

/* Parse "v1.2.3" or "1.2.3", with anything after it. False if s does not
 * start with a version. */
bool ota_ver_parse(const char *s, ota_ver_t *out);

/* Whether the release tagged `latest` should be offered to a bridge running
 * `running`: it is a version, and either running is not one (a build from
 * before the first release) or latest is higher. A build made after a
 * release (v0.6.0-3-g...) is not offered that same release again. */
bool ota_ver_newer(const char *latest, const char *running);

/* Finds "tag_name" in the JSON of GitHub's releases/latest API, fed in
 * pieces as it arrives, so the check never holds the whole reply (about
 * 8 KB). Feed each piece until it returns true; tag then holds the tag. */
#define OTA_TAG_MAX 32
typedef struct {
    unsigned char state;  /* 0 the key, 1 the colon, 2 the opening quote, 3 the tag, 4 done, 5 bad */
    unsigned char matched;
    unsigned char len;
    char tag[OTA_TAG_MAX];
} ota_tag_scan_t;

void ota_tag_scan_init(ota_tag_scan_t *s);
bool ota_tag_scan_feed(ota_tag_scan_t *s, const char *data, size_t len);

#ifdef __cplusplus
}
#endif

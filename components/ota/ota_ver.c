/* SPDX-License-Identifier: Apache-2.0 */
#include "ota_ver.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool num(const char **p, int *out)
{
    if (!isdigit((unsigned char)**p)) {
        return false;
    }
    long v = 0;
    while (isdigit((unsigned char)**p)) {
        v = v * 10 + (**p - '0');
        if (v > 99999) {
            return false;
        }
        (*p)++;
    }
    *out = (int)v;
    return true;
}

bool ota_ver_parse(const char *s, ota_ver_t *out)
{
    if (!s) {
        return false;
    }
    const char *p = s;
    if (*p == 'v' || *p == 'V') {
        p++;
    }
    ota_ver_t v = { 0 };
    if (!num(&p, &v.major) || *p++ != '.' || !num(&p, &v.minor) || *p++ != '.' || !num(&p, &v.patch)) {
        return false;
    }
    if (isdigit((unsigned char)*p) || *p == '.') {
        return false; /* 1.2.3.4 */
    }
    v.exact = *p == '\0';
    *out = v;
    return true;
}

static int cmp(const ota_ver_t *a, const ota_ver_t *b)
{
    if (a->major != b->major) {
        return a->major < b->major ? -1 : 1;
    }
    if (a->minor != b->minor) {
        return a->minor < b->minor ? -1 : 1;
    }
    if (a->patch != b->patch) {
        return a->patch < b->patch ? -1 : 1;
    }
    return 0;
}

bool ota_ver_newer(const char *latest, const char *running)
{
    ota_ver_t l, r;
    if (!ota_ver_parse(latest, &l)) {
        return false;
    }
    if (!ota_ver_parse(running, &r)) {
        return true;
    }
    return cmp(&l, &r) > 0;
}

void ota_tag_scan_init(ota_tag_scan_t *s)
{
    memset(s, 0, sizeof *s);
}

static bool json_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool ota_tag_scan_feed(ota_tag_scan_t *s, const char *data, size_t len)
{
    static const char key[] = "\"tag_name\"";
    for (size_t i = 0; i < len && s->state < 4; i++) {
        const char c = data[i];
        switch (s->state) {
        case 0:
            /* The key starts with the only quote in it, so a mismatch
             * restarts at that quote or at nothing. */
            if (c == key[s->matched]) {
                if (++s->matched == sizeof key - 1) {
                    s->state = 1;
                }
            } else {
                s->matched = c == '"' ? 1 : 0;
            }
            break;
        case 1:
        case 2:
            if (json_space(c)) {
                break;
            }
            if (c == (s->state == 1 ? ':' : '"')) {
                s->state++;
                s->len = 0;
            } else {
                s->state = 5; /* "tag_name" not followed by a string */
            }
            break;
        case 3:
            if (c == '"') {
                s->tag[s->len] = '\0';
                s->state = s->len ? 4 : 5;
            } else if (c == '\\' || (unsigned char)c < 0x20 || s->len + 1 >= OTA_TAG_MAX) {
                s->state = 5; /* not a tag this bridge could use */
            } else {
                s->tag[s->len++] = c;
            }
            break;
        }
    }
    return s->state == 4;
}

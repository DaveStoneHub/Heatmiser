/* SPDX-License-Identifier: Apache-2.0 */
/* Firmware version strings for the update check. */
#include <string.h>

#include "ota_ver.h"
#include "test_util.h"

static void test_parse(void)
{
    ota_ver_t v;
    CHECK(ota_ver_parse("v0.6.1", &v));
    CHECK_EQ(v.major, 0);
    CHECK_EQ(v.minor, 6);
    CHECK_EQ(v.patch, 1);
    CHECK(v.exact);
    CHECK(ota_ver_parse("1.12.30", &v));
    CHECK_EQ(v.minor, 12);
    CHECK_EQ(v.patch, 30);
    CHECK(ota_ver_parse("v0.6.0-3-gabc1234-dirty", &v));
    CHECK(!v.exact);
    CHECK_EQ(v.patch, 0);
    CHECK(!ota_ver_parse("b1aca23", &v));          /* a hash, before the first tag */
    CHECK(!ota_ver_parse("b1aca23-dirty", &v));
    CHECK(!ota_ver_parse("v1.2", &v));
    CHECK(!ota_ver_parse("v1.2.3.4", &v));
    CHECK(!ota_ver_parse("", &v));
    CHECK(!ota_ver_parse(NULL, &v));
    CHECK(!ota_ver_parse("v1..3", &v));
}

static void test_newer(void)
{
    CHECK(ota_ver_newer("v0.6.1", "v0.6.0"));
    CHECK(ota_ver_newer("v0.7.0", "v0.6.9"));
    CHECK(ota_ver_newer("v1.0.0", "v0.99.99"));
    CHECK(ota_ver_newer("v0.6.10", "v0.6.9"));      /* numbers, not text */
    CHECK(!ota_ver_newer("v0.6.0", "v0.6.0"));
    CHECK(!ota_ver_newer("v0.5.9", "v0.6.0"));
    CHECK(!ota_ver_newer("v0.6.0", "v0.6.0-3-gabc1234")); /* built after that release */
    CHECK(ota_ver_newer("v0.6.1", "v0.6.0-3-gabc1234-dirty"));
    CHECK(ota_ver_newer("v0.6.0", "b1aca23"));       /* a build from before releases */
    CHECK(!ota_ver_newer("nightly", "v0.6.0"));      /* not a version tag */
    CHECK(!ota_ver_newer(NULL, "v0.6.0"));
}

/* Feeds the text in pieces of `step` bytes, as the network would. */
static bool scan(const char *json, size_t step, char *tag)
{
    ota_tag_scan_t s;
    ota_tag_scan_init(&s);
    const size_t n = strlen(json);
    bool found = false;
    for (size_t i = 0; i < n && !found; i += step) {
        found = ota_tag_scan_feed(&s, json + i, n - i < step ? n - i : step);
    }
    if (found) {
        strcpy(tag, s.tag);
    }
    return found;
}

static void test_tag_scan(void)
{
    /* The start of GitHub's reply, trimmed. */
    static const char api[] =
        "{\"url\":\"https://api.github.com/repos/o/r/releases/454784210\","
        "\"html_url\":\"https://github.com/o/r/releases/tag/v0.6.0\",\"id\":454784210,"
        "\"author\":{\"login\":\"github-actions[bot]\",\"type\":\"Bot\"},"
        "\"node_id\":\"RE_kwDO\",\"tag_name\":\"v0.6.1\",\"target_commitish\":\"main\","
        "\"body\":\"notes\"}";
    char tag[OTA_TAG_MAX];
    for (size_t step = 1; step <= sizeof api; step++) { /* every split of the key and the tag */
        tag[0] = '\0';
        CHECK(scan(api, step, tag));
        CHECK(strcmp(tag, "v0.6.1") == 0);
    }
    CHECK(scan("{ \"tag_name\" :\n \"v1.2.3\" }", 3, tag));
    CHECK(strcmp(tag, "v1.2.3") == 0);
    CHECK(scan("{\"x\":\"\"tag_name\":\"v2.0.0\"}", 4, tag)); /* a quote just before the key */
    CHECK(strcmp(tag, "v2.0.0") == 0);
    /* Not there, not a string, empty, too long, or only mentioned in the notes. */
    CHECK(!scan("{\"message\":\"Not Found\"}", 5, tag));
    CHECK(!scan("{\"tag_name\":null}", 5, tag));
    CHECK(!scan("{\"tag_name\":\"\"}", 5, tag));
    CHECK(!scan("{\"tag_name\":\"v0123456789012345678901234567890123\"}", 5, tag));
    CHECK(!scan("{\"body\":\"set \\\"tag_name\\\" here\"}", 5, tag));
    CHECK(!scan("", 1, tag));
}

void test_ota_all(void)
{
    test_parse();
    test_newer();
    test_tag_scan();
}

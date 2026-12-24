#include <stdio.h>
#include <string.h>

#include "check.h"
#include "contract.h"

#define CAP 16384

/* The golden file without its final line feed. */
static const char *golden(const char *path) {
    static char b[CAP];
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    if (n && b[n - 1] == '\n') n--;
    b[n] = 0;
    return b;
}

static void test_discovery_matches_golden(void) {
    char buf[CAP];
    int n = discovery_build(buf, sizeof buf, SERIAL_PLACEHOLDER, 1);
    CHECK_INT(strlen(buf), n);
    CHECK_STR(golden("contract/discovery.json"), buf);
    CHECK(discovery_build(buf, sizeof buf, SERIAL_PLACEHOLDER, 0) > 0);
    CHECK_STR(golden("contract/discovery-no-upload.json"), buf);
}

static void test_discovery_fits_send_buffer(void) {
    char buf[CAP];
    for (int with_upload = 0; with_upload <= 1; with_upload++) {
        int n = discovery_build(buf, sizeof buf, SERIAL_PLACEHOLDER, with_upload);
        CHECK(n > 2000);
        CHECK(n + strlen(T_DISCOVERY) + 7 <= CAP);
    }
}

static void test_discovery_too_small_buffer(void) {
    char buf[CAP];
    CHECK_INT(-1, discovery_build(buf, 100, "X", 1));
    int n = discovery_build(buf, sizeof buf, "X", 1);
    CHECK_INT(-1, discovery_build(buf, (size_t)n, "X", 1));   /* no room for the NUL */
    CHECK_INT(n, discovery_build(buf, (size_t)n + 1, "X", 1));
}

static void test_serial_is_inserted_once(void) {
    char buf[CAP];
    discovery_build(buf, sizeof buf, "ABC123", 1);
    char *first = strstr(buf, "ABC123");
    CHECK(strstr(buf, "\"sn\":\"ABC123\"") != NULL);
    CHECK(first && !strstr(first + 1, "ABC123"));
    CHECK(!strchr(buf, '#'));
}

static void test_no_upload_has_removal_stubs(void) {
    char buf[CAP];
    discovery_build(buf, sizeof buf, "X", 0);
    CHECK(strstr(buf, "\"clip_upload\":{\"p\":\"sensor\"},\"last_clip\":{\"p\":\"sensor\"}") != NULL);
    CHECK(!strstr(buf, "cp4_doorbell_clip_upload"));
}

static void test_topics(void) {
    CHECK_STR("cp4-doorbell/doorbell/event", T_EVENT("doorbell"));
    CHECK_STR("cp4-doorbell/talk_volume/set", T_SET("talk_volume"));
    CHECK_STR("cp4-doorbell/talk_volume/state", T_CTL_STATE("talk_volume"));
    CHECK_STR("homeassistant/device/cp4_doorbell/config", T_DISCOVERY);
}

int main(void) {
    RUN(test_discovery_matches_golden);
    RUN(test_discovery_fits_send_buffer);
    RUN(test_discovery_too_small_buffer);
    RUN(test_serial_is_inserted_once);
    RUN(test_no_upload_has_removal_stubs);
    RUN(test_topics);
    return check_summary();
}

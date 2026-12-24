#include <string.h>

#include "check.h"
#include "state.h"

static const int32_t ON_BATTERY[4] = { 87, 0, 2, 21 };

static const char *build(const struct cp4_state *s) {
    static char b[512];
    return state_build(b, sizeof b, s) < 0 ? "(too long)" : b;
}

/* The state after a normal wake. */
static struct cp4_state full(void) {
    struct cp4_state s;
    state_init(&s, "motion");
    state_set_battery(&s, ON_BATTERY);
    s.night_mode = TRI_OFF;
    s.screen = TRI_OFF;
    s.wifi_signal = 72;
    state_set_upload(&s, "ok 2026-12-18/075150.ts");
    return s;
}

static void test_full_document(void) {
    struct cp4_state s = full();
    CHECK_STR("{\"wake_reason\":\"motion\",\"battery\":87,\"temperature\":21,\"charging\":\"OFF\","
              "\"charger_connected\":\"OFF\",\"power_source\":\"battery\",\"charge_state\":\"not_charging\","
              "\"night_mode\":\"OFF\",\"screen\":\"OFF\",\"wifi_signal\":72,\"talking\":\"OFF\","
              "\"clip_upload\":\"ok\",\"last_clip\":\"2026-12-18/075150.ts\"}", build(&s));
}

/* Not read yet: left out, so that Home Assistant keeps the last value. */
static void test_unread_document(void) {
    struct cp4_state s;
    state_init(&s, "network");
    CHECK_STR("{\"wake_reason\":\"network\",\"screen\":null,\"wifi_signal\":null,"
              "\"talking\":\"OFF\"}", build(&s));
    state_set_battery(&s, ON_BATTERY);
    CHECK(strstr(build(&s), "\"battery\":87,\"temperature\":21,\"charging\":\"OFF\"") != NULL);
    CHECK(strstr(build(&s), "night_mode") == NULL);
    CHECK(strstr(build(&s), "clip_upload") == NULL);
}

/* Another build of the vendor app: nothing will ever be read, say so. */
static void test_all_null_document(void) {
    struct cp4_state s;
    state_init(&s, "network");
    s.unsupported = 1;
    CHECK_STR("{\"wake_reason\":\"network\",\"battery\":null,\"temperature\":null,\"charging\":null,"
              "\"charger_connected\":null,\"power_source\":null,\"charge_state\":null,"
              "\"night_mode\":null,\"screen\":null,\"wifi_signal\":null,\"talking\":\"OFF\","
              "\"clip_upload\":null,\"last_clip\":null}", build(&s));
}

static void check_battery(int level, int charge, int source, int temp, int charging,
                          const char *charge_state, int charger, const char *power) {
    struct cp4_state s;
    int32_t words[4] = { level, charge, source, temp };
    state_init(&s, "other");
    state_set_battery(&s, words);
    CHECK_INT(level, s.battery);
    CHECK_INT(temp, s.temperature);
    CHECK_INT(charging, s.charging);
    CHECK_INT(charger, s.charger_connected);
    CHECK_STR(charge_state ? charge_state : "-", s.charge_state ? s.charge_state : "-");
    CHECK_STR(power ? power : "-", s.power_source ? s.power_source : "-");
}

static void test_battery_mapping(void) {
    check_battery(87, 1, 3, 21, TRI_ON, "charging", TRI_ON, "usb");
    check_battery(100, 3, 3, 25, TRI_OFF, "charged", TRI_ON, "usb");
    check_battery(50, 0, 2, -5, TRI_OFF, "not_charging", TRI_OFF, "battery");
    check_battery(50, 2, 7, 20, TRI_NULL, NULL, TRI_NULL, NULL);

    struct cp4_state s = full();
    int32_t too_high[4] = { 101, 0, 2, 20 }, negative[4] = { -1, 0, 2, 20 };
    state_set_battery(&s, too_high);
    state_set_battery(&s, negative);
    CHECK_INT(87, s.battery);
    CHECK_INT(21, s.temperature);
}

static void test_upload_line(void) {
    struct cp4_state s;
    state_init(&s, "other");
    state_set_upload(&s, "ok 2026-12-18/075150.ts");
    CHECK_STR("ok", s.clip_upload);
    CHECK_STR("2026-12-18/075150.ts", s.last_clip);
    state_set_upload(&s, "unreachable");
    CHECK_STR("unreachable", s.clip_upload);
    CHECK_STR("2026-12-18/075150.ts", s.last_clip);
    state_set_upload(&s, "bogus x");
    state_set_upload(&s, "ok 2026-12-18/075150.ts-and-a-very-long-tail-of-some-kind");
    state_set_upload(&s, "");
    CHECK_STR("unreachable", s.clip_upload);
    CHECK_STR("2026-12-18/075150.ts", s.last_clip);
    /* The clip name only changes with "ok", and only if it looks like one. */
    state_set_upload(&s, "skipped 2026-12-19/000000.ts");
    CHECK_STR("2026-12-18/075150.ts", s.last_clip);
    state_set_upload(&s, "ok x\"}{\\");
    CHECK_STR("ok", s.clip_upload);
    CHECK_STR("2026-12-18/075150.ts", s.last_clip);
}

/* The last clip must not get lost when a later outcome is stored over it. */
static void test_upload_survives_a_boot(void) {
    struct cp4_state s = full(), next;
    char line[64];
    state_init(&next, "other");
    CHECK_INT(0, state_upload_line(line, sizeof line, &next));
    state_set_upload(&s, "unreachable");
    CHECK(state_upload_line(line, sizeof line, &s) > 0);
    CHECK_STR("unreachable 2026-12-18/075150.ts", line);
    state_restore_upload(&next, line);
    CHECK_STR("unreachable", next.clip_upload);
    CHECK_STR("2026-12-18/075150.ts", next.last_clip);
}

static void test_ready(void) {
    struct cp4_state s;
    state_init(&s, "other");
    CHECK(!state_ready(&s));
    state_set_battery(&s, ON_BATTERY);
    s.night_mode = TRI_ON;
    s.screen = TRI_OFF;
    CHECK(!state_ready(&s));
    s.wifi_signal = 1;
    CHECK(state_ready(&s));
}

static void test_due(void) {
    struct cp4_state sent = full(), now = full();
    CHECK(!state_due(&now, &sent, 29999, 0));
    CHECK(state_due(&now, &sent, 30000, 0));
    now.screen = TRI_ON;
    CHECK(state_due(&now, &sent, 1, 0));
    now = sent;
    now.wifi_signal = 10;
    CHECK(!state_due(&now, &sent, 9999, 0));
    CHECK(state_due(&now, &sent, 10000, 0));
    now = sent;
    state_set_upload(&now, "refused");
    CHECK(state_due(&now, &sent, 1, 0));
}

static void test_clear_live(void) {
    struct cp4_state s = full();
    state_clear_live(&s);
    const char *d = build(&s);
    CHECK(strstr(d, "\"screen\":null,\"wifi_signal\":null,\"talking\":null") != NULL);
    CHECK(strstr(d, "\"battery\":87") != NULL);
}

static void test_small_buffer(void) {
    struct cp4_state s = full();
    char b[512];
    CHECK_INT(-1, state_build(b, 40, &s));
    int n = state_build(b, sizeof b, &s);
    CHECK_INT(strlen(b), n);
    CHECK_INT(-1, state_build(b, (size_t)n, &s));
}

static void test_wake_reason_name(void) {
    CHECK_STR("home", wake_reason_name(1));
    CHECK_STR("doorbell", wake_reason_name(2));
    CHECK_STR("network", wake_reason_name(3));
    CHECK_STR("motion", wake_reason_name(4));
    CHECK_STR("other", wake_reason_name(0));
    CHECK_STR("other", wake_reason_name(12));
    CHECK_STR("other", wake_reason_name(-1));
}

int main(void) {
    RUN(test_full_document);
    RUN(test_unread_document);
    RUN(test_all_null_document);
    RUN(test_battery_mapping);
    RUN(test_upload_line);
    RUN(test_upload_survives_a_boot);
    RUN(test_ready);
    RUN(test_due);
    RUN(test_clear_live);
    RUN(test_small_buffer);
    RUN(test_wake_reason_name);
    return check_summary();
}

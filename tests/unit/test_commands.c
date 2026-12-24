#include <string.h>

#include "check.h"
#include "commands.h"

#define SET "cp4-doorbell/talk_volume/set"

static int value;

static enum cmd_result parse_on(const char *topic, const char *payload, size_t len, int lo, int hi) {
    struct mq_message m = { topic, strlen(topic), (const uint8_t *)payload, len, 0, 0 };
    value = 12345;
    return command_parse(&m, SET, lo, hi, &value);
}

static void accepted(const char *payload, int expected, int lo, int hi) {
    check_test = payload;
    CHECK_INT(CMD_ACCEPTED, parse_on(SET, payload, strlen(payload), lo, hi));
    CHECK_INT(expected, value);
}

static void rejected(const char *payload, size_t len, int lo, int hi) {
    check_test = payload;
    CHECK_INT(CMD_REJECTED, parse_on(SET, payload, len, lo, hi));
    CHECK_INT(12345, value);
}

static void test_accepted(void) {
    accepted("70", 70, 0, 100);
    accepted("70.0", 70, 0, 100);
    accepted("70.6", 71, 0, 100);
    accepted(" 70\n", 70, 0, 100);
    accepted("0", 0, 0, 100);
    accepted("100", 100, 0, 100);
    accepted("-42", -42, -70, -20);
    accepted("-70.4", -70, -70, -20);
    accepted("-42.5", -43, -70, -20);
}

static void test_rejected(void) {
    static const char *const bad[] = { "101", "-1", "250", "nan", "inf", "7x", "0x10", " ", "1e99",
                                       "1111111111111111111111111111111111111111" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) rejected(bad[i], strlen(bad[i]), 0, 100);
    rejected("7\0005", 3, 0, 100);
    rejected("-19", 3, -70, -20);
}

static void test_empty_and_other_topics(void) {
    CHECK_INT(CMD_EMPTY, parse_on(SET, "", 0, 0, 100));
    CHECK_INT(CMD_OTHER_TOPIC, parse_on("cp4-doorbell/talk_volume/state", "5", 1, 0, 100));
    CHECK_INT(CMD_OTHER_TOPIC, parse_on(SET "x", "5", 1, 0, 100));
    CHECK_INT(12345, value);
}

int main(void) {
    RUN(test_accepted);
    RUN(test_rejected);
    RUN(test_empty_and_other_topics);
    return check_summary();
}

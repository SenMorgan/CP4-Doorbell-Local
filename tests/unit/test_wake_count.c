#include <string.h>

#include "check.h"
#include "wake_count.h"

static void next(const struct wake_count *stored, long today, long day, long count, long prev) {
    struct wake_count w = wake_count_next(stored, today);
    CHECK_INT(day, w.day);
    CHECK_INT(count, w.count);
    CHECK_INT(prev, w.prev);
}

static void test_next(void) {
    const struct wake_count s = { 20811, 5, 2 };
    next(&s, 20811, 20811, 6, 2);
    next(&s, 20812, 20812, 1, 5);
    next(&s, 20813, 20813, 1, 0);
    next(&s, 20810, 20810, 1, 0);        /* clock went back */
    next(NULL, 20811, 20811, 1, 0);
    next(&s, -1, 20811, 6, 2);
    next(NULL, -1, -1, 1, 0);
    const struct wake_count unset = { -1, 3, 0 }, huge = { 20811, 100000, 0 };
    next(&unset, 20811, 20811, 1, 0);
    next(&huge, 20811, 20811, 100000, 0);
}

static int parse(const char *json, struct wake_count *w) {
    return wake_count_parse(json, strlen(json), w);
}

static void test_parse(void) {
    struct wake_count w;
    CHECK_INT(0, parse("{\"day\":20811,\"count\":5,\"prev\":2,\"date_utc\":\"2026-12-24\","
                       "\"limit\":99,\"remaining\":94,\"blocked_today\":false}", &w));
    CHECK_INT(20811, w.day);
    CHECK_INT(5, w.count);
    CHECK_INT(2, w.prev);
    CHECK_INT(0, parse("{\"day\":-1,\"count\":1,\"prev\":0}", &w));
    CHECK_INT(-1, parse("{\"count\":5}", &w));
    CHECK_INT(-1, parse("garbage", &w));
    CHECK_INT(-1, parse("", &w));
    CHECK_INT(-1, parse("{\"day\":20811,\"count\":-3,\"prev\":2}", &w));
    CHECK_INT(-1, parse("{\"day\":20811,\"count\":100001,\"prev\":2}", &w));
    CHECK_INT(-1, parse("{\"day\":20811,\"count\":99999999999999999999,\"prev\":2}", &w));
    CHECK_INT(-1, parse("{\"day\":20811,\"count\":x,\"prev\":2}", &w));
    CHECK_INT(-1, parse("{\"day\":-7,\"count\":1,\"prev\":2}", &w));
}

static void test_json(void) {
    const struct wake_count w = { 20811, 6, 2 };
    char b[64];
    CHECK_INT(32, wake_count_json(b, sizeof b, &w));
    CHECK_STR("{\"day\":20811,\"count\":6,\"prev\":2}", b);
    CHECK_INT(-1, wake_count_json(b, 10, &w));
}

int main(void) {
    RUN(test_next);
    RUN(test_parse);
    RUN(test_json);
    return check_summary();
}

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "mqtt_codec.h"

static const uint8_t *field(const uint8_t *p, const char *expected) {
    size_t n = ((size_t)p[0] << 8) | p[1];
    CHECK_INT(strlen(expected), n);
    CHECK(!memcmp(p + 2, expected, n));
    return p + 2 + n;
}

static void test_connect_bytes(void) {
    struct mq_connect c = { "cp4-doorbell", "cp4-doorbell", "secret", "cp4-doorbell/awake/state",
                            "OFF", 1, 1, 10 };
    uint8_t b[256];
    size_t n = mq_connect_packet(b, sizeof b, &c);
    CHECK_INT(0x10, b[0]);
    CHECK_INT(n - 2, b[1]);
    const uint8_t *p = field(b + 2, "MQTT");
    CHECK_INT(4, p[0]);
    CHECK_INT(0xEE, p[1]);
    CHECK_INT(10, (p[2] << 8) | p[3]);
    p = field(p + 4, "cp4-doorbell");
    p = field(p, "cp4-doorbell/awake/state");
    p = field(p, "OFF");
    p = field(p, "cp4-doorbell");
    p = field(p, "secret");
    CHECK_INT(n, p - b);
    CHECK_INT(0, mq_connect_packet(b, n - 1, &c));
}

static void test_publish_flags(void) {
    uint8_t b[64];
    size_t n = mq_publish_packet(b, sizeof b, "a/b", "xy", 2, 0, 0, 0);
    CHECK_INT(9, n);
    CHECK_INT(0x30, b[0]);
    mq_publish_packet(b, sizeof b, "a/b", "xy", 2, 0, 1, 0);
    CHECK_INT(0x31, b[0]);
    n = mq_publish_packet(b, sizeof b, "a/b", "xy", 2, 1, 0, 0x1234);
    CHECK_INT(11, n);
    CHECK_INT(0x32, b[0]);
    CHECK_INT(0x12, b[7]);
    CHECK_INT(0x34, b[8]);
}

static void test_subscribe_and_ping(void) {
    uint8_t b[64];
    CHECK_INT(12, mq_subscribe_packet(b, sizeof b, "a/bcd", 7));
    CHECK_INT(0x82, b[0]);
    CHECK_INT(0, b[11]);
    CHECK_INT(11, mq_unsubscribe_packet(b, sizeof b, "a/bcd", 7));
    CHECK_INT(0xA2, b[0]);
    CHECK_INT(2, mq_pingreq_packet(b, sizeof b));
    CHECK_INT(0xC0, b[0]);
    CHECK_INT(0, mq_pingreq_packet(b, 1));
}

static void check_length(size_t payload, size_t header) {
    static uint8_t b[20000], data[17000];
    memset(data, 'x', sizeof data);
    size_t n = mq_publish_packet(b, sizeof b, "t", data, payload - 3, 0, 0, 0);   /* 3 = topic */
    size_t value = 0, used = 0;
    CHECK_INT(1 + header + payload, n);
    CHECK_INT(1, mq_remaining_length(b + 1, n - 1, &value, &used));
    CHECK_INT(payload, value);
    CHECK_INT(header, used);
    struct mq_message m;
    CHECK_INT(0, mq_parse_publish(b[0], b + 1 + used, value, &m));
    CHECK_INT(payload - 3, m.payload_len);
}

static void test_remaining_length_boundaries(void) {
    check_length(127, 1);
    check_length(128, 2);
    check_length(7000, 2);
    check_length(16383, 2);
    check_length(16384, 3);
}

static void test_overflow_returns_zero(void) {
    static uint8_t b[4096], data[5000];
    CHECK_INT(0, mq_publish_packet(b, sizeof b, "t", data, sizeof data, 0, 0, 0));
}

static void test_parse_publish(void) {
    const uint8_t body[] = { 0, 1, 't', 0, 9, '7', '0' };
    struct mq_message m;
    CHECK_INT(0, mq_parse_publish(0x33, body, sizeof body, &m));
    CHECK_INT(1, m.qos);
    CHECK_INT(1, m.retain);
    CHECK_INT(1, m.topic_len);
    CHECK_INT(2, m.payload_len);
    CHECK(!memcmp(m.payload, "70", 2));
}

static void test_parse_publish_malformed(void) {
    const uint8_t long_topic[] = { 0, 9, 't' }, no_id[] = { 0, 1, 't', 0 };
    struct mq_message m;
    CHECK_INT(-1, mq_parse_publish(0x30, long_topic, sizeof long_topic, &m));
    CHECK_INT(-1, mq_parse_publish(0x32, no_id, sizeof no_id, &m));
    CHECK_INT(-1, mq_parse_publish(0x30, long_topic, 1, &m));
    CHECK_INT(-1, mq_parse_publish(0x36, no_id, sizeof no_id, &m));      /* QoS 3 */
}

static void test_remaining_length_malformed(void) {
    const uint8_t b[] = { 0x80, 0x80, 0x80, 0x80, 0x01 };
    size_t value, used;
    CHECK_INT(-1, mq_remaining_length(b, sizeof b, &value, &used));
    CHECK_INT(0, mq_remaining_length(b, 3, &value, &used));
    CHECK_INT(0, mq_remaining_length(b, 0, &value, &used));
}

static void test_puback(void) {
    const uint8_t b[] = { 0x12, 0x34 };
    CHECK(mq_is_puback(0x40, b, 2, 0x1234));
    CHECK(!mq_is_puback(0x40, b, 2, 0x1235));
    CHECK(!mq_is_puback(0x90, b, 2, 0x1234));
    CHECK(!mq_is_puback(0x40, b, 1, 0x1234));
}

int main(void) {
    RUN(test_connect_bytes);
    RUN(test_publish_flags);
    RUN(test_subscribe_and_ping);
    RUN(test_remaining_length_boundaries);
    RUN(test_overflow_returns_zero);
    RUN(test_parse_publish);
    RUN(test_parse_publish_malformed);
    RUN(test_remaining_length_malformed);
    RUN(test_puback);
    return check_summary();
}

#include <string.h>

#include "mqtt_codec.h"

/* Writes the fixed header for a body of rem bytes. Returns its length, or 0 if the
 * whole packet does not fit. */
static size_t header(uint8_t *out, size_t cap, uint8_t first_byte, size_t rem) {
    uint8_t h[5];
    size_t n = 0, left = rem;
    h[n++] = first_byte;
    do {
        uint8_t d = left % 128;
        left /= 128;
        if (left) d |= 0x80;
        h[n++] = d;
    } while (left && n < sizeof h);
    if (left || n + rem > cap) return 0;
    memcpy(out, h, n);
    return n;
}

static uint8_t *put16(uint8_t *p, uint16_t v) {
    *p++ = (uint8_t)(v >> 8);
    *p++ = (uint8_t)v;
    return p;
}

static uint8_t *put_string(uint8_t *p, const char *s) {
    size_t n = strlen(s);
    p = put16(p, (uint16_t)n);
    memcpy(p, s, n);
    return p + n;
}

size_t mq_connect_packet(uint8_t *out, size_t cap, const struct mq_connect *c) {
    size_t rem = 10 + 2 + strlen(c->client_id) + 2 + strlen(c->will_topic) + 2 +
                 strlen(c->will_payload) + 2 + strlen(c->user) + 2 + strlen(c->pass);
    size_t h = header(out, cap, 0x10, rem);
    if (!h) return 0;
    uint8_t *p = put_string(out + h, "MQTT");
    *p++ = 4;                                                   /* protocol level 3.1.1 */
    /* user, password, will, clean session */
    *p++ = (uint8_t)(0xC6 | (c->will_retain ? 0x20 : 0) | (c->will_qos << 3));
    p = put16(p, c->keepalive_s);
    p = put_string(p, c->client_id);
    p = put_string(p, c->will_topic);
    p = put_string(p, c->will_payload);
    p = put_string(p, c->user);
    p = put_string(p, c->pass);
    return (size_t)(p - out);
}

size_t mq_publish_packet(uint8_t *out, size_t cap, const char *topic, const void *payload,
                         size_t len, int qos, int retain, uint16_t id) {
    size_t rem = 2 + strlen(topic) + (qos ? 2 : 0) + len;
    size_t h = header(out, cap, (uint8_t)(0x30 | (qos ? 0x02 : 0) | (retain ? 0x01 : 0)), rem);
    if (!h) return 0;
    uint8_t *p = put_string(out + h, topic);
    if (qos) p = put16(p, id);
    memcpy(p, payload, len);
    return (size_t)(p + len - out);
}

static size_t subscription(uint8_t *out, size_t cap, uint8_t first_byte, const char *topic,
                           uint16_t id) {
    int subscribe = first_byte == 0x82;
    size_t h = header(out, cap, first_byte, 2 + 2 + strlen(topic) + (subscribe ? 1 : 0));
    if (!h) return 0;
    uint8_t *p = put_string(put16(out + h, id), topic);
    if (subscribe) *p++ = 0;                                    /* QoS 0 */
    return (size_t)(p - out);
}

size_t mq_subscribe_packet(uint8_t *out, size_t cap, const char *topic, uint16_t id) {
    return subscription(out, cap, 0x82, topic, id);
}

size_t mq_unsubscribe_packet(uint8_t *out, size_t cap, const char *topic, uint16_t id) {
    return subscription(out, cap, 0xA2, topic, id);
}

size_t mq_pingreq_packet(uint8_t *out, size_t cap) {
    return header(out, cap, 0xC0, 0);
}

int mq_remaining_length(const uint8_t *b, size_t n, size_t *value, size_t *used) {
    size_t v = 0;
    for (size_t i = 0; i < 4; i++) {
        if (i >= n) return 0;
        v |= (size_t)(b[i] & 0x7f) << (7 * i);
        if (!(b[i] & 0x80)) {
            *value = v;
            *used = i + 1;
            return 1;
        }
    }
    return -1;
}

int mq_parse_publish(uint8_t first_byte, const uint8_t *body, size_t n, struct mq_message *m) {
    int qos = (first_byte >> 1) & 3;
    if (qos == 3 || n < 2) return -1;
    size_t topic_len = ((size_t)body[0] << 8) | body[1];
    size_t at = 2 + topic_len + (qos ? 2 : 0);
    if (at > n) return -1;
    m->topic = (const char *)body + 2;
    m->topic_len = topic_len;
    m->payload = body + at;
    m->payload_len = n - at;
    m->retain = first_byte & 1;
    m->qos = qos;
    return 0;
}

int mq_is_puback(uint8_t first_byte, const uint8_t *body, size_t n, uint16_t id) {
    return (first_byte & 0xf0) == 0x40 && n == 2 && ((body[0] << 8) | body[1]) == id;
}

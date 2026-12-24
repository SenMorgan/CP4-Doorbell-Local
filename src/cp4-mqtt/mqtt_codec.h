/* MQTT 3.1.1 packets on buffers: what this client sends and reads. Pure. */
#ifndef CP4_MQTT_CODEC_H
#define CP4_MQTT_CODEC_H

#include <stddef.h>
#include <stdint.h>

struct mq_connect {
    const char *client_id, *user, *pass, *will_topic, *will_payload;
    int will_qos, will_retain;
    uint16_t keepalive_s;
};

/* Every encoder returns the packet length, or 0 if it does not fit. */
size_t mq_connect_packet(uint8_t *out, size_t cap, const struct mq_connect *c);   /* clean session */
size_t mq_publish_packet(uint8_t *out, size_t cap, const char *topic, const void *payload,
                         size_t len, int qos, int retain, uint16_t id);
size_t mq_subscribe_packet(uint8_t *out, size_t cap, const char *topic, uint16_t id);   /* QoS 0 */
size_t mq_unsubscribe_packet(uint8_t *out, size_t cap, const char *topic, uint16_t id);
size_t mq_pingreq_packet(uint8_t *out, size_t cap);

/* Remaining length from up to 4 bytes: 1 done, 0 need more, -1 malformed. */
int mq_remaining_length(const uint8_t *b, size_t n, size_t *value, size_t *used);

struct mq_message {
    const char *topic;          /* not NUL terminated */
    size_t topic_len;
    const uint8_t *payload;
    size_t payload_len;
    int retain, qos;
};

/* 0 ok, -1 malformed. The message points into body. */
int mq_parse_publish(uint8_t first_byte, const uint8_t *body, size_t n, struct mq_message *m);
int mq_is_puback(uint8_t first_byte, const uint8_t *body, size_t n, uint16_t id);

#endif

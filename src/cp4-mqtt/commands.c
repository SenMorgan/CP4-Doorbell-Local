#include <stdlib.h>
#include <string.h>

#include "commands.h"

#define NUMBER_MAX 15                    /* Home Assistant sends "70" or "70.0" */

enum cmd_result command_parse(const struct mq_message *m, const char *set_topic,
                              int lo, int hi, int *value) {
    if (m->topic_len != strlen(set_topic) || memcmp(m->topic, set_topic, m->topic_len))
        return CMD_OTHER_TOPIC;
    if (!m->payload_len) return CMD_EMPTY;
    if (m->payload_len > NUMBER_MAX) return CMD_REJECTED;
    char text[NUMBER_MAX + 1];
    memcpy(text, m->payload, m->payload_len);
    text[m->payload_len] = 0;
    /* No embedded NUL and no hexadecimal, which strtod would take. */
    if (strlen(text) != m->payload_len || strpbrk(text, "xX")) return CMD_REJECTED;
    char *end;
    double d = strtod(text, &end);
    if (end == text) return CMD_REJECTED;
    while (*end == ' ' || *end == '\r' || *end == '\n') end++;
    if (*end || !(d > -1e6 && d < 1e6)) return CMD_REJECTED;      /* also rejects nan */
    int rounded = (int)(d < 0 ? d - 0.5 : d + 0.5);
    if (rounded < lo || rounded > hi) return CMD_REJECTED;
    *value = rounded;
    return CMD_ACCEPTED;
}

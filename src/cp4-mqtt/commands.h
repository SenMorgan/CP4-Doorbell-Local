/* A number command from Home Assistant. Pure. */
#ifndef CP4_COMMANDS_H
#define CP4_COMMANDS_H

#include "mqtt_codec.h"

enum cmd_result { CMD_OTHER_TOPIC, CMD_EMPTY, CMD_REJECTED, CMD_ACCEPTED };

/* A decimal number, rounded half away from zero, then checked against lo..hi.
 * *value is written only for CMD_ACCEPTED. An empty payload is what clears a
 * retained command: nothing to do. */
enum cmd_result command_parse(const struct mq_message *m, const char *set_topic,
                              int lo, int hi, int *value);

#endif

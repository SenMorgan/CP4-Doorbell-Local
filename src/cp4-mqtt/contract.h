/* The Home Assistant contract: identity, topics, fixed payloads and the discovery
 * document. Entity keys, unique_ids and topics are frozen from v5.0.0. */
#ifndef CP4_CONTRACT_H
#define CP4_CONTRACT_H

#include <stddef.h>

/* build.sh passes both when device.env sets CP4_INSTANCE. */
#ifndef CP4_SLUG
#define CP4_SLUG "cp4-doorbell"
#define CP4_DEVICE_ID "cp4_doorbell"
#endif

/* Sensors that are only true while the camera is awake: three state heartbeats. */
#define EXP_LIVE_S 90
/* Sensors sampled once per wake that stay true while it sleeps: 7 days of silence
 * mean the camera is dead or off the network. */
#define EXP_LASTING_S 604800

#define T_DISCOVERY "homeassistant/device/" CP4_DEVICE_ID "/config"
#define T_STATE CP4_SLUG "/state"
#define T_AWAKE CP4_SLUG "/awake/state"
#define T_WAKE_COUNT CP4_SLUG "/network_wakes_today/state"
#define T_EVENT(key) CP4_SLUG "/" key "/event"
#define T_SET(key) CP4_SLUG "/" key "/set"
#define T_CTL_STATE(key) CP4_SLUG "/" key "/state"

/* Home Assistant 2027.4 requires "ring" of an event with the device class doorbell. */
#define EV_RING "{\"event_type\":\"ring\"}"
#define EV_PRESS "{\"event_type\":\"press\"}"
#define EV_DETECTED "{\"event_type\":\"detected\"}"

/* Takes the place of the serial number in the golden files (contract/). */
#define SERIAL_PLACEHOLDER "############"

/* Writes the discovery document, NUL terminated. with_upload = 0: the two clip upload
 * components are removal markers. The serial goes in as it is: the caller checks its
 * characters. Returns the length, or -1 if it does not fit. */
int discovery_build(char *out, size_t cap, const char *serial, int with_upload);

#endif

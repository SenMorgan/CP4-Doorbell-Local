#include <string.h>

#include "contract.h"
#include "version.h"

#define STR_(x) #x
#define STR(x) STR_(x)

/* "<key>":{"p":..,"uniq_id":..,"def_ent_id":..   oid differs from key for one migrated id. */
#define HEAD_ID(p, key, oid) "\"" key "\":{\"p\":\"" p "\",\"uniq_id\":\"" CP4_DEVICE_ID "_" key \
    "\",\"def_ent_id\":\"" p "." CP4_DEVICE_ID "_" oid "\""
#define HEAD(p, key) HEAD_ID(p, key, key)
#define STAT(topic) ",\"stat_t\":\"" topic "\""
#define VAL(key) ",\"val_tpl\":\"{{ value_json." key " }}\""
/* A lasting key is left out of the state until it was read: these templates then keep
 * the value. Home Assistant ignores an empty number or ON/OFF, but takes it as a
 * value for a text sensor, which has to repeat its own state. */
#define KEEP(key) ",\"val_tpl\":\"{{ value_json." key " | default('') }}\""
#define KEEP_TEXT(key) ",\"val_tpl\":\"{{ value_json." key " if value_json." key " is defined" \
    " else this.state if this.state not in ['unknown', 'unavailable'] else None }}\""
#define LASTING ",\"exp_aft\":" STR(EXP_LASTING_S)
#define LIVE ",\"exp_aft\":" STR(EXP_LIVE_S)
#define NAME(n) ",\"name\":\"" n "\""
#define CLASS(c) ",\"dev_cla\":\"" c "\""
#define ICON(i) ",\"ic\":\"mdi:" i "\""
#define DIAG ",\"ent_cat\":\"diagnostic\""
/* A number whose command Home Assistant retains: the camera is asleep when it moves. */
#define NUMBER(key) HEAD("number", key) ",\"cmd_t\":\"" T_SET(key) "\"" STAT(T_CTL_STATE(key)) \
    ",\"ret\":true,\"opt\":true"
#define SLIDER(min, max) ",\"min\":" min ",\"max\":" max ",\"step\":1,\"mode\":\"slider\""

/* `name` is left out where the device class gives the same text. */

static const char BEFORE_SERIAL[] =
    "{\"dev\":{\"ids\":\"" CP4_DEVICE_ID "\",\"name\":\"CP4 Doorbell\",\"mf\":\"EZVIZ\","
    "\"mdl\":\"CS-CP4-R100\",\"sw\":\"" CP4_VERSION "\",\"sn\":\"";

static const char AFTER_SERIAL[] =
    "\"},"
    "\"o\":{\"name\":\"cp4-doorbell\",\"sw\":\"" CP4_VERSION "\","
    "\"url\":\"https://github.com/SenMorgan/CP4-Doorbell-Local\"}"
    STAT(T_STATE) ","
    "\"cmps\":{"
    HEAD("event", "doorbell") STAT(T_EVENT("doorbell"))
        ",\"evt_typ\":[\"press\"]" CLASS("doorbell") "},"
    HEAD("event", "home_button") STAT(T_EVENT("home_button"))
        ",\"evt_typ\":[\"press\"]" NAME("Home button") CLASS("button") "},"
    HEAD("event", "motion") STAT(T_EVENT("motion"))
        ",\"evt_typ\":[\"detected\"]" CLASS("motion") "},"
    HEAD("binary_sensor", "awake") STAT(T_AWAKE) NAME("Awake") CLASS("running") DIAG "},"
    HEAD("sensor", "wake_reason") VAL("wake_reason") LASTING NAME("Wake reason") CLASS("enum")
        ",\"ops\":[\"home\",\"doorbell\",\"network\",\"motion\",\"other\"]" DIAG ICON("power-sleep") "},"
    HEAD("sensor", "network_wakes_today") STAT(T_WAKE_COUNT) VAL("count") NAME("Network wakes today")
        ",\"unit_of_meas\":\"wakes\",\"stat_cla\":\"total_increasing\"" DIAG ICON("wifi-arrow-up-down") "},"
    HEAD("sensor", "battery") KEEP("battery") LASTING CLASS("battery")
        ",\"unit_of_meas\":\"%\",\"stat_cla\":\"measurement\",\"sug_dsp_prc\":0},"
    HEAD("sensor", "temperature") KEEP("temperature") LASTING CLASS("temperature")
        ",\"unit_of_meas\":\"°C\",\"stat_cla\":\"measurement\",\"sug_dsp_prc\":0" DIAG "},"
    HEAD("binary_sensor", "charging") KEEP("charging") LASTING CLASS("battery_charging") "},"
    HEAD("binary_sensor", "charger_connected") KEEP("charger_connected") LASTING
        NAME("Charger connected") CLASS("plug") "},"
    HEAD("sensor", "power_source") KEEP_TEXT("power_source") LASTING NAME("Power source") CLASS("enum")
        ",\"ops\":[\"battery\",\"usb\"]" DIAG "},"
    HEAD("sensor", "charge_state") KEEP_TEXT("charge_state") LASTING NAME("Charge state") CLASS("enum")
        ",\"ops\":[\"not_charging\",\"charging\",\"charged\"]" DIAG "},"
    HEAD("binary_sensor", "night_mode") KEEP("night_mode") LASTING NAME("Night mode")
        ICON("weather-night") "},"
    HEAD("binary_sensor", "screen") VAL("screen") LIVE NAME("Screen") ICON("monitor") "},"
    HEAD_ID("sensor", "wifi_signal", "wi_fi_signal") VAL("wifi_signal") LIVE NAME("Wi-Fi signal")
        ",\"unit_of_meas\":\"%\",\"stat_cla\":\"measurement\"" DIAG ICON("wifi") "},"
    HEAD("binary_sensor", "talking") VAL("talking") LIVE NAME("Talking") ICON("account-voice") "},"
    NUMBER("talk_volume") SLIDER("0", "100") NAME("Talk volume")
        ",\"unit_of_meas\":\"%\",\"ent_cat\":\"config\"" ICON("volume-high") "},"
    NUMBER("talk_voice_threshold") SLIDER("-70", "-20") NAME("Talk voice threshold")
        ",\"unit_of_meas\":\"dBFS\",\"ent_cat\":\"config\"" ICON("account-voice") "},";

static const char UPLOAD[] =
    HEAD("sensor", "clip_upload") KEEP_TEXT("clip_upload") LASTING NAME("Clip upload") CLASS("enum")
        ",\"ops\":[\"ok\",\"skipped\",\"unreachable\",\"refused\"]" DIAG ICON("cloud-upload") "},"
    HEAD("sensor", "last_clip") KEEP_TEXT("last_clip") LASTING NAME("Last clip") DIAG ICON("filmstrip") "}"
    "}}";

/* Removes the entities of a build that had nas.conf. */
static const char NO_UPLOAD[] =
    "\"clip_upload\":{\"p\":\"sensor\"},\"last_clip\":{\"p\":\"sensor\"}}}";

int discovery_build(char *out, size_t cap, const char *serial, int with_upload) {
    const char *parts[] = { BEFORE_SERIAL, serial, AFTER_SERIAL, with_upload ? UPLOAD : NO_UPLOAD };
    size_t len = 0;
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        size_t n = strlen(parts[i]);
        if (len + n >= cap) return -1;
        memcpy(out + len, parts[i], n);
        len += n;
    }
    out[len] = 0;
    return (int)len;
}

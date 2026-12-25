/*
 * cp4-mqtt: report the CP4 doorbell to Home Assistant over MQTT.
 *
 * Runs once per Linux boot: the camera powers Linux down when it sleeps, without
 * notice. initrun.sh restarts it if it exits. It never holds the camera awake,
 * never wakes it and never writes to the vendor app's memory.
 *
 * Order of a boot: the event of the button or motion that woke the camera (QoS 1,
 * sent once per boot: marker in tmpfs), discovery, the two retained commands, on a
 * network wake the daily counter, then the first state document and "awake" ON.
 * That state waits for the telemetry, which the vendor app has a few seconds into
 * the boot (FIRST_STATE_DEADLINE_MS at most), so everything is fresh when "awake"
 * turns on. When the vendor app starts going to sleep: a last state document
 * without the values that are only true while awake, then "awake" OFF. The broker's
 * last will is the fallback.
 *
 * The wake reason comes from the kernel command line (WAKEUP_SOURCE: 1 Home button,
 * 2 doorbell button, 3 network, 4 motion). Telemetry and button presses while
 * awake are read (read only) from the vendor app's memory, for the one verified
 * build. The contract (topics, entities, payloads) is in contract.c and
 * docs/HOME-ASSISTANT.md.
 *
 * Usage: cp4-mqtt HOST PORT USER PASSFILE SERIAL
 * Minimal MQTT 3.1.1 client. No TLS. Static build, no dependencies.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "commands.h"
#include "contract.h"
#include "events.h"
#include "mqtt_codec.h"
#include "platform.h"
#include "state.h"
#include "wake_count.h"

/* Times in ms unless named otherwise. The host tests shorten them. */
#define KEEPALIVE_S 10                    /* the broker drops us ~15 s after power-down */
#ifndef TICK_MS
#define TICK_MS 500
#endif
#ifndef PUBACK_MS
#define PUBACK_MS 6000
#endif
/* The longest "awake" and the first state wait for the telemetry, counted from the
 * broker's CONNACK. 0 publishes both at once, with unknown values. */
#ifndef FIRST_STATE_DEADLINE_MS
#define FIRST_STATE_DEADLINE_MS 6000
#endif
/* Home Assistant loses a state that follows the very first discovery of a device
 * within 0.75 s. The camera cannot tell whether this one is the first. */
#ifndef DISCOVERY_SETTLE_MS
#define DISCOVERY_SETTLE_MS 1000
#endif
#ifndef NIGHT_SETTLE_MS
#define NIGHT_SETTLE_MS 2000              /* right after boot day/night briefly reads "day" */
#endif
#ifndef COMMAND_DEFAULT_MS
#define COMMAND_DEFAULT_MS 3000           /* no retained command by then: the default */
#endif
#ifndef EVENT_MAX_TRIES
#define EVENT_MAX_TRIES 2                 /* connections on which a wake event is sent */
#endif
#ifndef CONNECT_TRIES
#define CONNECT_TRIES 60                  /* Wi-Fi comes up a few seconds into the boot */
#endif
#ifndef CONNECT_RETRY_MS
#define CONNECT_RETRY_MS 500
#endif
#ifndef MEM_RETRY_MS
#define MEM_RETRY_MS 1000
#endif
#ifndef BAT_EVERY_MS
#define BAT_EVERY_MS 5000
#endif
#ifndef PING_EVERY_MS
#define PING_EVERY_MS 5000                /* nothing sent or heard for this long: PINGREQ */
#endif
#ifndef PINGRESP_MS
#define PINGRESP_MS 5000                  /* no answer by then: the connection is dead */
#endif
#define COUNTER_WAIT_MS 2000
#define PKT_CAP 16384                     /* one whole discovery document */
#define RX_CAP 512                        /* larger packets are read and dropped */

/* Addresses in the verified build of the vendor app (platform_linux.c). */
#define A_BAT 0x670454        /* int32 x4: level %, charge code, power source code, temp C */
#define A_BAT_TS 0x5eb768     /* int32 time of the last battery poll, -1 = none yet */
#define A_BELL_CNT 0x6161b8   /* int32 doorbell presses handled this boot */
#define A_DAY 0x5eb490        /* int32 1 day, 0 night (valid ~5 s after boot) */
#define A_SCREEN 0x6162c8     /* int32 0 never on this boot, 1 on, 2 off by timeout */
#define A_WIFI 0x616e3c       /* int32 Wi-Fi signal ~0..100, 0 = not measured yet */
#define A_RING_TIME 0x6161b4  /* int32 time of the last doorbell ring while awake */
#define A_SCREEN_OFF 0x6162d4 /* int32 set when the screen is switched off on request */
#define A_SLEEPING 0x670bd0   /* int32 1 once the app is going to sleep; that also
                                 turns the screen on */

/* Shared with cp4-video (tmpfs). */
#define TALK_STATE "/tmp/cp4-talk.state"          /* 1 talking, 0 not */
#define UPLOAD_STATUS "/tmp/cp4-upload"           /* "<outcome>[ <clip>]" */
#define NAS_CONF "/dav/cp4/nas.conf"              /* clip upload configured */
/* Own files. /tmp is gone on the next boot, the SD card is not. */
#define UPLOAD_KEPT "/mnt/mmc01/cp4-mqtt.upload"
#define EVENT_SENT "/tmp/cp4-mqtt.event-sent"
#define EVENT_TRIES "/tmp/cp4-mqtt.event-tries"
#define BELL_SENT "/tmp/cp4-mqtt.bell-sent"       /* presses reported this boot */
#define BELL_TRIES "/tmp/cp4-mqtt.bell-tries"     /* press number * 100 + unacknowledged sends */
#define COUNTED "/tmp/cp4-mqtt.wake-counted"

#define SRC_HOME 1
#define SRC_BELL 2
#define SRC_LAN 3
#define SRC_PIR 4

static int sock = -1;
static int lost;                          /* the connection is unusable */
static uint16_t next_id = 1;
static uint64_t last_tx, last_rx;
static uint64_t ping_sent;                /* 0 = no PINGREQ waiting for an answer */

static uint8_t tx[PKT_CAP];
static uint8_t rx[RX_CAP];
static size_t rx_len;

/* ---------- commands: the receive path only records ---------- */

struct control {
    const char *set_topic, *state_topic, *file;
    int lo, hi, fallback;
    int value, known;
    int pending, pending_value;           /* accepted, not yet applied */
    int republish;                        /* rejected: tell the current state again */
};

static struct control controls[] = {
    { T_SET("talk_volume"), T_CTL_STATE("talk_volume"), "/tmp/cp4-talk-volume", 0, 100, 60,
      0, 0, 0, 0, 0 },
    { T_SET("talk_voice_threshold"), T_CTL_STATE("talk_voice_threshold"), "/tmp/cp4-talk-vad",
      -70, -20, -42, 0, 0, 0, 0, 0 },
};
#define CONTROLS (sizeof controls / sizeof controls[0])

static struct {
    int waiting, suback, found;
    uint16_t id;
    struct wake_count stored;
} counter;

static void handle_inbound(uint8_t type) {
    if ((type & 0xf0) == 0x90 && rx_len >= 2 && ((rx[0] << 8) | rx[1]) == counter.id)
        counter.suback = 1;
    if ((type & 0xf0) != 0x30) return;
    struct mq_message m;
    if (mq_parse_publish(type, rx, rx_len, &m)) return;
    for (size_t i = 0; i < CONTROLS; i++) {
        int v = 0;
        switch (command_parse(&m, controls[i].set_topic, controls[i].lo, controls[i].hi, &v)) {
        case CMD_ACCEPTED: controls[i].pending = 1; controls[i].pending_value = v; break;
        case CMD_REJECTED: controls[i].republish = 1; break;
        default: break;
        }
    }
    if (counter.waiting && m.topic_len == strlen(T_WAKE_COUNT) &&
        !memcmp(m.topic, T_WAKE_COUNT, m.topic_len)) {
        counter.found = !wake_count_parse((const char *)m.payload, m.payload_len, &counter.stored);
        counter.waiting = 0;
    }
}

/* ---------- socket ---------- */

static int send_bytes(const uint8_t *b, size_t n) {
    if (lost || !n) return -1;
    while (n) {
        ssize_t w = write(sock, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            lost = 1;
            return -1;
        }
        b += w;
        n -= (size_t)w;
    }
    last_tx = plat_now_ms();
    return 0;
}

/* 0 ok, 1 nothing within timeout_ms, -1 closed or failed. */
static int read_some(uint8_t *b, size_t n, int timeout_ms) {
    while (n) {
        struct pollfd f = { sock, POLLIN, 0 };
        int r = poll(&f, 1, timeout_ms);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) return 1;
        if (r < 0) return -1;
        ssize_t got = read(sock, b, n);
        if (got <= 0) return -1;
        b += got;
        n -= (size_t)got;
    }
    return 0;
}

/* Reads one packet into rx and handles it. Returns its first byte, 0 if there was
 * none within timeout_ms (or it was too large and was dropped), -1 if the
 * connection is gone. */
static int receive(int timeout_ms) {
    uint8_t type, length[4];
    size_t n = 0, size = 0, used = 0;
    if (lost) return -1;
    int r = read_some(&type, 1, timeout_ms);
    if (r == 1) return 0;
    if (r) goto gone;
    last_rx = plat_now_ms();
    ping_sent = 0;                        /* anything from the broker proves the path */
    do {
        if (read_some(length + n, 1, 2000)) goto gone;
        r = mq_remaining_length(length, ++n, &size, &used);
    } while (!r);
    if (r < 0) goto gone;
    if (size > RX_CAP) {
        while (size) {
            size_t part = size < RX_CAP ? size : RX_CAP;
            if (read_some(rx, part, 2000)) goto gone;
            size -= part;
        }
        return 0;
    }
    if (size && read_some(rx, size, 2000)) goto gone;
    rx_len = size;
    handle_inbound(type);
    return type;
gone:
    lost = 1;
    return -1;
}

static uint16_t new_id(void) {
    uint16_t id = next_id++;
    if (!next_id) next_id = 1;
    return id;
}

static int publish(const char *topic, const char *payload, int retain) {
    return send_bytes(tx, mq_publish_packet(tx, sizeof tx, topic, payload, strlen(payload),
                                            0, retain, 0));
}

/* QoS 1. 0 acknowledged, 1 sent but not acknowledged, -1 not sent. Never sent twice
 * on one connection: the broker forwards every copy, which would be a second press. */
static int publish_acked(const char *topic, const char *payload, int retain) {
    uint16_t id = new_id();
    if (send_bytes(tx, mq_publish_packet(tx, sizeof tx, topic, payload, strlen(payload),
                                         1, retain, id))) return -1;
    uint64_t deadline = plat_now_ms() + PUBACK_MS;
    for (;;) {
        uint64_t now = plat_now_ms();
        if (now >= deadline) return 1;
        int type = receive((int)(deadline - now));
        if (type < 0) return 1;
        if (type && mq_is_puback((uint8_t)type, rx, rx_len, id)) return 0;
    }
}

static int tcp_connect(const char *host, int port) {
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct timeval tv = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&a, sizeof a)) {
        close(s);
        return -1;
    }
    return s;
}

/* 0 connected, -1 failed, -2 refused by the broker. */
static int mqtt_connect(const char *user, const char *pass) {
    struct mq_connect c = { CP4_SLUG, user, pass, T_AWAKE, "OFF", 1, 1, KEEPALIVE_S };
    lost = 0;
    if (send_bytes(tx, mq_connect_packet(tx, sizeof tx, &c))) return -1;
    if (receive(5000) != 0x20 || rx_len != 2) return -1;
    if (rx[1]) {
        plat_log("CONNACK refused, code %d", rx[1]);
        return -2;
    }
    return 0;
}

/* ---------- state ---------- */

static struct cp4_state state;

static struct {
    int nas;                              /* clip upload configured */
    int restored;                         /* the outcome kept on the SD card is settled */
    char upload_line[64];                 /* last seen from cp4-video */
    char kept_line[64];                   /* last written to the SD card */
    int mem;                              /* VENDOR_MEM_* or a descriptor */
    uint64_t next_mem_try, next_battery;
    int32_t day_candidate;
    uint64_t day_since;
} telemetry = { .mem = VENDOR_MEM_NOT_YET, .day_candidate = -1 };

static void sample_upload(void) {
    char line[64];
    if (!telemetry.nas) return;
    if (!telemetry.restored && plat_read_line(UPLOAD_KEPT, line, sizeof line) >= 0) {
        telemetry.restored = 1;           /* the SD card may be mounted late */
        state_restore_upload(&state, line);
        snprintf(telemetry.kept_line, sizeof telemetry.kept_line, "%s", line);
        telemetry.upload_line[0] = 0;     /* what this boot reported is newer */
    }
    if (plat_read_line(UPLOAD_STATUS, line, sizeof line) >= 0 &&
        strcmp(line, telemetry.upload_line)) {
        strcpy(telemetry.upload_line, line);
        state_set_upload(&state, line);
    }
}

/* The outcome lives in tmpfs: keep a copy for the next boots. */
static void keep_upload(void) {
    char line[64];
    if (!state_upload_line(line, sizeof line, &state) || !strcmp(line, telemetry.kept_line)) return;
    telemetry.restored = 1;
    strcpy(telemetry.kept_line, line);    /* also on failure: no write on every tick */
    if (plat_write_line_atomic(UPLOAD_KEPT, line)) plat_log("cannot write %s", UPLOAD_KEPT);
}

static void sample_battery(uint64_t now) {
    int32_t polled, words[4];
    if (state.battery != ST_NULL && now < telemetry.next_battery) return;
    if (plat_peek32(telemetry.mem, A_BAT_TS, &polled, 1) ||
        plat_peek32(telemetry.mem, A_BAT, words, 4)) {
        state.battery = state.temperature = ST_NULL;
        state.charging = state.charger_connected = TRI_NULL;
        state.charge_state = state.power_source = NULL;
        return;
    }
    if (polled == -1 || polled == 0) return;
    state_set_battery(&state, words);
    telemetry.next_battery = now + BAT_EVERY_MS;
}

/* Reads everything the state document holds. Returns 1 once the vendor app is going
 * to sleep; the memory values are then left as they were. */
static int sample(uint64_t now) {
    state.talking = plat_read_long(TALK_STATE, 0) == 1 ? TRI_ON : TRI_OFF;
    sample_upload();
    if (telemetry.mem == VENDOR_MEM_NOT_YET && now >= telemetry.next_mem_try) {
        telemetry.next_mem_try = now + MEM_RETRY_MS;
        telemetry.mem = plat_open_vendor_mem();
        state.unsupported = telemetry.mem == VENDOR_MEM_OTHER_BUILD;
        if (telemetry.mem >= 0) plat_log("telemetry on");
    }
    if (telemetry.mem < 0) return 0;
    int32_t v;
    if (!plat_peek32(telemetry.mem, A_SLEEPING, &v, 1) && v == 1) return 1;
    sample_battery(now);
    if (plat_uptime_s() >= 5.0) {
        if (plat_peek32(telemetry.mem, A_DAY, &v, 1) || (v != 0 && v != 1)) {
            state.night_mode = TRI_NULL;
            telemetry.day_candidate = -1;
        } else if (v != telemetry.day_candidate) {      /* two equal reads, apart */
            telemetry.day_candidate = v;
            telemetry.day_since = now;
        } else if (now - telemetry.day_since >= NIGHT_SETTLE_MS) {
            state.night_mode = v ? TRI_OFF : TRI_ON;
        }
    }
    if (plat_peek32(telemetry.mem, A_SCREEN, &v, 1) || v < 0 || v > 2) state.screen = TRI_NULL;
    else state.screen = v == 1 ? TRI_ON : TRI_OFF;
    if (plat_peek32(telemetry.mem, A_WIFI, &v, 1) || v <= 0 || v > 100) state.wifi_signal = ST_NULL;
    else state.wifi_signal = v;
    return 0;
}

/* ---------- events ---------- */

/* Sends doorbell press number n of this boot. 0 done: acknowledged, or given up after
 * EVENT_MAX_TRIES connections without an acknowledgement. -1: the connection is to be
 * dropped, and the restarted service sends the press again. */
static int send_press(int32_t n) {
    int rc = publish_acked(T_EVENT("doorbell"), EV_RING, 0);
    if (rc > 0) {
        long kept = plat_read_long(BELL_TRIES, 0);
        long tries = (kept / 100 == n ? kept % 100 : 0) + 1;
        plat_write_long(BELL_TRIES, n * 100L + tries);
        if (tries < EVENT_MAX_TRIES) return -1;
        plat_log("doorbell press given up after %ld tries", tries);
    } else if (rc < 0) {
        return -1;                        /* not sent: does not count as a try */
    }
    plat_write_long(BELL_SENT, n);
    return rc ? -1 : 0;
}

/* Presses while awake. Returns -1 if the connection is to be dropped: a doorbell
 * press that is not marked as reported is sent by the restarted service. */
static int report_presses(struct ev_state *events, uint64_t now) {
    struct ev_input in = { .bell_count = -1, .sleeping = 1, .now_s = plat_time_s(), .now_ms = now };
    struct ev_output out;
    int32_t v;
    if (telemetry.mem < 0) return 0;
    if (!plat_peek32(telemetry.mem, A_BELL_CNT, &v, 1) && v >= 0) in.bell_count = v;
    if (!plat_peek32(telemetry.mem, A_SLEEPING, &v, 1)) in.sleeping = v != 0;
    in.screen_ok = !plat_peek32(telemetry.mem, A_SCREEN, &in.screen, 1) &&
                   !plat_peek32(telemetry.mem, A_SCREEN_OFF, &in.off_request, 1) &&
                   !plat_peek32(telemetry.mem, A_RING_TIME, &in.ring_time, 1);
    ev_step(events, &in, &out);
    if (out.screen_changed)
        plat_log("screen %d off-request %d sleeping %d (uptime %.1f)", (int)in.screen,
                 (int)in.off_request, in.sleeping, plat_uptime_s());

    if (out.bell_resync) {
        plat_log("doorbell counter %d implausible: resync", (int)out.bell_base);
        plat_write_long(BELL_SENT, out.bell_base);
    }
    for (int left = out.doorbell_presses - 1; left >= 0; left--) {
        plat_log("doorbell press");
        if (send_press(out.bell_base - left)) return -1;
    }
    for (int i = 0; i < out.home_presses; i++) {
        plat_log("home button");
        publish_acked(T_EVENT("home_button"), EV_PRESS, 0);
    }
    return 0;
}

/* The event of whatever woke the camera, once per boot. 0 done, -1 try again on a
 * new connection. */
static int report_wake(int source) {
    const char *event = source == SRC_BELL ? EV_RING : source == SRC_PIR ? EV_DETECTED : EV_PRESS;
    const char *topic = source == SRC_BELL ? T_EVENT("doorbell") :
                        source == SRC_HOME ? T_EVENT("home_button") :
                        source == SRC_PIR ? T_EVENT("motion") : NULL;
    if (topic) {
        long tries = plat_read_long(EVENT_TRIES, 0);
        if (tries >= EVENT_MAX_TRIES) {
            plat_log("wake event given up after %ld tries", tries);
        } else {
            plat_write_long(EVENT_TRIES, tries + 1);
            if (publish_acked(topic, event, 0)) return -1;
        }
    }
    plat_marker_create(EVENT_SENT);
    return 0;
}

/* ---------- network wake budget ----------
 * The Wi-Fi module ignores network wakes after 99 a day. Its counter cannot be read,
 * so we count the network wakes that booted Linux, in our own retained topic: read
 * it, add one, publish it back. */
static void count_network_wake(void) {
    if (plat_exists(COUNTED)) return;
    counter.id = new_id();
    counter.waiting = 1;
    counter.suback = counter.found = 0;
    if (send_bytes(tx, mq_subscribe_packet(tx, sizeof tx, T_WAKE_COUNT, counter.id))) return;
    uint64_t deadline = plat_now_ms() + COUNTER_WAIT_MS;
    int shortened = 0;
    while (counter.waiting) {
        uint64_t now = plat_now_ms();
        if (counter.suback && !shortened && deadline > now + 500) {
            deadline = now + 500;                  /* the retained value follows at once */
            shortened = 1;
        }
        if (now >= deadline || receive((int)(deadline - now)) < 0) break;
    }
    counter.waiting = 0;
    send_bytes(tx, mq_unsubscribe_packet(tx, sizeof tx, T_WAKE_COUNT, new_id()));
    if (!counter.suback) {
        plat_log("wake counter not read: left as it is");
        return;
    }
    long now_s = plat_time_s();
    long today = now_s >= 1735689600 ? now_s / 86400 : -1;    /* 2025-01-01: clock is set */
    struct wake_count w = wake_count_next(counter.found ? &counter.stored : NULL, today);
    char json[96];
    if (wake_count_json(json, sizeof json, &w) < 0) return;
    if (!publish_acked(T_WAKE_COUNT, json, 1)) plat_marker_create(COUNTED);
    plat_log("network wakes today %ld (previous day %ld)", w.count, w.prev);
}

/* ---------- main ---------- */

static void apply_commands(uint64_t now, uint64_t default_at) {
    for (size_t i = 0; i < CONTROLS; i++) {
        struct control *c = &controls[i];
        int tell = 0;
        if (c->pending) {
            c->pending = 0;
            c->value = c->pending_value;
            c->known = tell = 1;
            plat_write_long(c->file, c->value);
        } else if (!c->known && now >= default_at) {
            c->value = c->fallback;
            c->known = tell = 1;
        }
        if (c->republish && c->known) tell = 1;
        c->republish = 0;
        if (tell) {
            char v[12];
            snprintf(v, sizeof v, "%d", c->value);
            publish(c->state_topic, v, 1);
        }
    }
}

static void log_first_state(uint64_t after_ms) {
    char missing[48] = "";
    if (state.battery == ST_NULL) strcat(missing, " battery");
    if (state.night_mode == TRI_NULL) strcat(missing, " night_mode");
    if (state.screen == TRI_NULL) strcat(missing, " screen");
    if (state.wifi_signal == ST_NULL) strcat(missing, " wifi_signal");
    plat_log("first state after %llu ms, missing:%s", (unsigned long long)after_ms,
             missing[0] ? missing : " none");
}

static int publish_state(struct cp4_state *sent, uint64_t *sent_ms) {
    char document[512];
    if (state_build(document, sizeof document, &state) < 0) return -1;
    if (publish(T_STATE, document, 0)) return -1;
    *sent = state;
    *sent_ms = plat_now_ms();
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr, "usage: %s HOST PORT USER PASSFILE SERIAL\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    char pass[128] = "";
    FILE *f = fopen(argv[4], "r");
    if (f) {
        if (fgets(pass, sizeof pass, f)) pass[strcspn(pass, "\r\n")] = 0;
        fclose(f);
    }
    if (!pass[0]) {
        plat_log("no password in %s", argv[4]);
        return 2;
    }
    /* The kernel hostname is unset on this camera; the serial names the unit. */
    const char *serial = argv[5];
    if (!serial[0] || strlen(serial) >= 64 || strspn(serial,
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(serial)) {
        plat_log("bad serial");
        return 2;
    }

    int source = plat_wake_source();
    plat_log("wake source %d (%s)", source, wake_reason_name(source));
    state_init(&state, wake_reason_name(source));
    telemetry.nas = plat_exists(NAS_CONF);

    /* Telemetry is read between the tries, so that it is there early. */
    int rc = -1;
    for (int i = 0; i < CONNECT_TRIES; i++) {
        sock = tcp_connect(argv[1], atoi(argv[2]));
        if (sock >= 0) {
            rc = mqtt_connect(argv[3], pass);
            if (!rc) break;
            close(sock);
            sock = -1;
            if (rc == -2) return 1;               /* refused: do not hammer */
        }
        sample(plat_now_ms());
        usleep(CONNECT_RETRY_MS * 1000);
    }
    if (rc) {
        plat_log("broker unreachable");
        return 1;
    }
    uint64_t connected_at = plat_now_ms();

    /* The event first: it is what the user waits for. Discovery is retained, so
     * Home Assistant knows the entity from the first boot on. */
    int first_run = !plat_exists(EVENT_SENT);
    if (!first_run) {
        plat_log("restart: wake event already handled this boot");
    } else if (report_wake(source)) {
        plat_log("wake event not acknowledged");
        return 1;
    }

    static char discovery[PKT_CAP];
    if (discovery_build(discovery, sizeof discovery, serial, telemetry.nas) < 0 ||
        publish(T_DISCOVERY, discovery, 1)) {
        plat_log("discovery publish failed");
        return 1;
    }
    uint64_t discovery_at = plat_now_ms();

    for (size_t i = 0; i < CONTROLS; i++)
        send_bytes(tx, mq_subscribe_packet(tx, sizeof tx, controls[i].set_topic, new_id()));
    uint64_t default_at = plat_now_ms() + COMMAND_DEFAULT_MS;
    if (source == SRC_LAN) count_network_wake();

    struct ev_state events;
    ev_init(&events, source, first_run, (int32_t)plat_read_long(BELL_SENT, 0));
    struct cp4_state sent = state;
    uint64_t sent_ms = 0;
    int first_sent = 0, asleep = 0;

    while (receive(TICK_MS) >= 0) {
        uint64_t now = plat_now_ms();
        apply_commands(now, default_at);
        if (report_presses(&events, now)) break;

        int sleeping = sample(now);
        keep_upload();
        if (!asleep && sleeping) {
            asleep = 1;
            state_clear_live(&state);
            if (!first_sent) log_first_state(now - connected_at);
            publish_state(&sent, &sent_ms);
            publish(T_AWAKE, "OFF", 1);
            plat_log("going to sleep");
        } else if (!asleep && !first_sent) {
            int settled = now - discovery_at >= DISCOVERY_SETTLE_MS;
            if (now - connected_at >= FIRST_STATE_DEADLINE_MS ||
                (settled && (state_ready(&state) || telemetry.mem == VENDOR_MEM_OTHER_BUILD))) {
                log_first_state(now - connected_at);
                if (!publish_state(&sent, &sent_ms) && !publish(T_AWAKE, "ON", 1)) first_sent = 1;
            }
        } else if (!asleep && state_due(&state, &sent, now, sent_ms)) {
            publish_state(&sent, &sent_ms);
        }

        /* A dead Wi-Fi path swallows writes without an error: ask for an answer. */
        now = plat_now_ms();
        if (ping_sent) {
            if (now - ping_sent >= PINGRESP_MS) {
                plat_log("no answer to PINGREQ");
                break;
            }
        } else if (now - last_tx >= PING_EVERY_MS || now - last_rx >= PING_EVERY_MS) {
            if (!send_bytes(tx, mq_pingreq_packet(tx, sizeof tx))) ping_sent = now;
        }
        if (lost) break;
    }
    plat_log("connection lost");
    return 1;
}

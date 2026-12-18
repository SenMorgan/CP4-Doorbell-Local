/*
 * cp4-mqtt: report EZVIZ CP4 doorbell state to Home Assistant over MQTT.
 *
 * Runs once per Linux boot (the camera powers Linux down when it sleeps).
 * initrun.sh restarts it if it exits; the wake event is sent only once per
 * boot (marker in tmpfs /tmp), so a restart does not repeat a doorbell press.
 *  - Wake reason from the kernel command line (WAKEUP_SOURCE=N):
 *      1 home button (under the screen), 2 doorbell button, 3 network wake,
 *      4 motion (PIR); anything else is reported as "other".
 *  - While awake, reads (read-only, via /proc/<pid>/mem) state that the
 *    unmodified ezapp keeps in RAM: doorbell press counter (presses while the
 *    camera is already awake) and battery/charging/temperature from the MCU.
 *    Addresses are for ezapp V5.3.3 build 251118 only; the exe MD5 is checked
 *    first and telemetry is skipped on any other build.
 *  - Publishes Home Assistant MQTT discovery (retained), events and retained
 *    state; stays connected so HA sees "awake" until the broker's last will
 *    fires after power-down.
 *  - Talk (cp4-video POST /<key>/talk): reports whether a session is active
 *    and passes the "Talk volume" number from HA to cp4-video. HA publishes
 *    that command retained, so every boot gets the last value.
 *
 * Usage: cp4-mqtt HOST PORT USER PASSFILE SERIAL
 * Minimal MQTT 3.1.1 client (CONNECT with will/user/pass, PUBLISH QoS0/1,
 * SUBSCRIBE QoS0, PINGREQ). No TLS. Static build, no dependencies.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define KEEPALIVE 10          /* s; broker drops us ~15 s after power-down */
#define TICK_MS 500           /* doorbell counter poll interval */
#define BAT_EVERY_MS 5000     /* battery poll interval */
#define BAT_REPUBLISH_MS 60000

#define SRC_HOME 1
#define SRC_BELL 2
#define SRC_LAN 3
#define SRC_PIR 4

/* ezapp V5.3.3 build 251118 (read-only addresses) */
#define EZAPP_MD5 "8a4f3c1bf4f850318a17fae01305c20b"
#define A_BAT 0x670454        /* int32 x4: level %, charge state, power source, temp C */
#define A_BAT_TS 0x5eb768     /* int32 time_t of last MCU battery poll, -1 = none yet */
#define A_BELL_CNT 0x6161b8   /* int32 doorbell presses handled by ezapp this boot */
#define A_ICR 0x5eb490        /* int32 IR-cut filter: 1 day, 0 night (valid after ~5 s uptime) */
#define A_SCREEN 0x6162c8     /* int32 0 never on this boot, 1 on, 2 off by timeout */
#define A_WIFI 0x616e3c       /* int32 Wi-Fi signal ~0..100, 0 = not measured yet */
#define A_RING_TIME 0x6161b4  /* int32 time_t of the last doorbell ring handled while awake */
#define A_SCREEN_OFF 0x6162d4 /* int32 screen off-request: set when the screen is switched
                                 off on request, e.g. the home button pressed while the screen
                                 is on; cleared on screen-on */
#define A_SLEEPING 0x670bd0   /* int32 set to 1 when ezapp starts going to sleep (never
                                 cleared: Linux powers off); going to sleep turns the screen on */
#define STATE_EVERY_MS 2000

#define FW_VERSION "local-19"
/* Shared with cp4-video (tmpfs). */
#define TALK_STATE "/tmp/cp4-talk.state"      /* 1 talking, 0 not */
#define TALK_VOLUME "/tmp/cp4-talk-volume"    /* 0..100 */
#define TALK_VOLUME_DEFAULT 60
#define UPLOAD "/tmp/cp4-upload"           /* cp4-video: "<state>[ <clip>]" */
#define NAS_CONF "/dav/cp4/nas.conf"        /* clip upload configured */
#define TALK_VAD "/tmp/cp4-talk-vad"          /* voice threshold, dBFS */
#define TALK_VAD_DEFAULT (-42)
/* Doorbell presses already sent this boot (tmpfs): a restart neither repeats
 * nor loses presses, and presses before telemetry started are not lost. */
#define BELL_MARK "/tmp/cp4-mqtt.bell-sent"
#define COUNT_MARK "/tmp/cp4-mqtt.wake-counted"
#define WAKE_LIMIT 99          /* Wi-Fi module drops network wakes after 99 a day */
/* Created once the wake event was acknowledged; /tmp is tmpfs, so it is gone
 * on the next boot. Present = this is a restart within the same boot. */
#define EVENT_MARK "/tmp/cp4-mqtt.event-sent"

static char serial[64];
static char base[96];         /* cp4/<serial> */
static int sock = -1;
static uint16_t next_id = 1;
static uint64_t last_tx;

static uint64_t now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void logf_(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "cp4-mqtt: "); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    fflush(stderr); fsync(2);   /* rare lines; keep them if power goes off (sleep) */
    va_end(ap);
}

/* ---------- MQTT ---------- */

static int write_all(const void *p, size_t n) {
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(sock, b, n);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        b += w; n -= (size_t)w;
    }
    last_tx = now_ms();
    return 0;
}

static int read_all(void *p, size_t n, int timeout_ms) {
    uint8_t *b = p;
    while (n) {
        struct pollfd f = { sock, POLLIN, 0 };
        int r = poll(&f, 1, timeout_ms);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) return -1;                    /* timeout */
        if (r < 0) return -2;
        ssize_t got = read(sock, b, n);
        if (got <= 0) return -2;                  /* closed / error */
        b += got; n -= (size_t)got;
    }
    return 0;
}

static uint8_t pkt[4096];
static size_t plen;
static void put8(uint8_t v) { if (plen < sizeof pkt) pkt[plen++] = v; }
static void put16(uint16_t v) { put8(v >> 8); put8(v & 0xff); }
static void putstr(const char *s) {
    size_t n = strlen(s); put16((uint16_t)n);
    for (size_t i = 0; i < n; i++) put8((uint8_t)s[i]);
}

static int send_packet(uint8_t type_flags) {
    uint8_t hdr[5]; size_t h = 0, rem = plen;
    if (plen >= sizeof pkt) return -1;
    hdr[h++] = type_flags;
    do { uint8_t d = rem % 128; rem /= 128; if (rem) d |= 0x80; hdr[h++] = d; } while (rem);
    if (write_all(hdr, h)) return -1;
    return write_all(pkt, plen);
}

/* Returns packet type byte, -1 on timeout (nothing read), -2 on error. */
static int read_packet(uint8_t *body, size_t cap, size_t *len, int timeout_ms) {
    uint8_t t, d; size_t rem = 0, mul = 1;
    int r = read_all(&t, 1, timeout_ms);
    if (r) return r;
    do {
        if (read_all(&d, 1, 2000)) return -2;
        rem += (d & 0x7f) * mul; mul *= 128;
    } while ((d & 0x80) && mul < 128 * 128 * 128);
    if (rem > cap) return -2;
    if (rem && read_all(body, rem, 2000)) return -2;
    *len = rem;
    return t;
}

static int tcp_connect(const char *host, int port) {
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) return -1;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct timeval tv = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&a, sizeof a)) { close(s); return -1; }
    return s;
}

static int mqtt_connect(const char *user, const char *pass) {
    char will_topic[128]; snprintf(will_topic, sizeof will_topic, "%s/status", base);
    char cid[96]; snprintf(cid, sizeof cid, "cp4-%s", serial);
    plen = 0;
    putstr("MQTT"); put8(4);                       /* protocol level 3.1.1 */
    put8(0x80 | 0x40 | 0x20 | 0x04 | 0x02);        /* user, pass, will retain, will, clean */
    put16(KEEPALIVE);
    putstr(cid); putstr(will_topic); putstr("offline"); putstr(user); putstr(pass);
    if (send_packet(0x10)) return -1;
    uint8_t b[8]; size_t n;
    int t = read_packet(b, sizeof b, &n, 5000);
    if (t != 0x20 || n != 2) return -1;
    if (b[1] != 0) { logf_("CONNACK refused, code %d", b[1]); return -2; }
    return 0;
}

/* Incoming PUBLISH (any packet loop may receive one). */
static void on_publish(uint8_t type, uint8_t *b, size_t n);

/* qos 0 or 1; retained flag. A QoS1 message is sent once and we wait up to
 * PUBACK_MS for its PUBACK. It is never resent on the same connection: TCP
 * already retransmits, and the broker forwards every QoS1 copy it receives
 * (QoS1 has no duplicate removal), so a resend reached Home Assistant as a
 * second doorbell press. MQTT 3.1.1 resends only after a reconnect. */
#define PUBACK_MS 6000
static int publish(const char *topic, const char *payload, int qos, int retain) {
    uint16_t id = 0;
    plen = 0; putstr(topic);
    if (qos) { id = next_id++; if (!next_id) next_id = 1; put16(id); }
    for (const char *p = payload; *p; p++) put8((uint8_t)*p);
    uint8_t flags = 0x30 | (qos ? 0x02 : 0) | (retain ? 0x01 : 0);
    if (send_packet(flags)) return -1;
    if (!qos) return 0;
    uint64_t deadline = now_ms() + PUBACK_MS;
    uint8_t b[256]; size_t n;
    for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline) return -1;
        int t = read_packet(b, sizeof b, &n, (int)(deadline - now));
        if (t < 0) return -1;                     /* timeout or connection error */
        if ((t & 0xf0) == 0x40 && n == 2 && ((b[0] << 8) | b[1]) == id) return 0;
        if ((t & 0xf0) == 0x30) on_publish((uint8_t)t, b, n);
    }
}

static int pub_sub(const char *sub, const char *payload, int qos, int retain) {
    char t[160]; snprintf(t, sizeof t, "%s/%s", base, sub);
    return publish(t, payload, qos, retain);
}

/* ---------- device state ---------- */

static int wake_source(void) {
    char buf[2048] = { 0 };
    int f = open("/proc/cmdline", O_RDONLY);
    if (f < 0) return -1;
    ssize_t n = read(f, buf, sizeof buf - 1); close(f);
    if (n <= 0) return -1;
    char *p = strstr(buf, "WAKEUP_SOURCE=");
    return p ? atoi(p + 14) : -1;
}

static const char *reason_name(int s) {
    switch (s) {
    case SRC_HOME: return "home";
    case SRC_BELL: return "doorbell";
    case SRC_LAN: return "network";
    case SRC_PIR: return "motion";
    default: return "other";
    }
}

static int find_ezapp(void) {
    DIR *d = opendir("/proc"); struct dirent *e; int pid = -1;
    if (!d) return -1;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[64], cmd[64] = { 0 };
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        int f = open(path, O_RDONLY); if (f < 0) continue;
        ssize_t n = read(f, cmd, sizeof cmd - 1); close(f);
        if (n > 0 && !strcmp(cmd, "/dav/ezapp")) { pid = atoi(e->d_name); break; }
    }
    closedir(d);
    return pid;
}

/* Read-only handle on ezapp memory, only for the exact verified build. */
static int open_ezapp_mem(void) {
    int pid = find_ezapp();
    if (pid <= 0) return -1;
    char cmd[64], hash[80] = { 0 };
    snprintf(cmd, sizeof cmd, "md5sum /proc/%d/exe", pid);
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    if (!fgets(hash, sizeof hash, fp)) hash[0] = 0;
    pclose(fp);
    if (strncmp(hash, EZAPP_MD5, 32)) { logf_("unexpected ezapp build; telemetry off"); return -2; }
    char path[64]; snprintf(path, sizeof path, "/proc/%d/mem", pid);
    return open(path, O_RDONLY);
}

static int peek32(int mem, uint32_t addr, int32_t *out, int count) {
    size_t n = sizeof(int32_t) * (size_t)count;
    return pread(mem, out, n, addr) == (ssize_t)n ? 0 : -1;
}

/* ---------- discovery ---------- */

static char dev[384];

static int disc(const char *component, const char *obj, const char *fields) {
    char t[192], p[1200];
    snprintf(t, sizeof t, "homeassistant/%s/cp4_%s/%s/config", component, serial, obj);
    snprintf(p, sizeof p, "{\"unique_id\":\"cp4_%s_%s\",%s,%s}", serial, obj, fields, dev);
    return publish(t, p, 1, 1);
}

static int discovery(void) {
    char f[700];
    int rc = 0;
    snprintf(dev, sizeof dev,
        "\"device\":{\"identifiers\":[\"cp4_%s\"],\"name\":\"CP4 Doorbell\","
        "\"manufacturer\":\"EZVIZ\",\"model\":\"CS-CP4-R100\",\"serial_number\":\"%s\","
        "\"sw_version\":\"%s\"},\"origin\":{\"name\":\"cp4-mqtt\"}", serial, serial, FW_VERSION);

    snprintf(f, sizeof f, "\"name\":\"Doorbell\",\"device_class\":\"doorbell\","
        "\"event_types\":[\"press\"],\"state_topic\":\"%s/doorbell\"", base);
    rc |= disc("event", "doorbell", f);

    snprintf(f, sizeof f, "\"name\":\"Home button\",\"device_class\":\"button\","
        "\"event_types\":[\"press\"],\"state_topic\":\"%s/home_button\"", base);
    rc |= disc("event", "home_button", f);

    snprintf(f, sizeof f, "\"name\":\"Motion\",\"device_class\":\"motion\","
        "\"state_topic\":\"%s/motion\",\"off_delay\":30", base);
    rc |= disc("binary_sensor", "motion", f);

    snprintf(f, sizeof f, "\"name\":\"Awake\",\"device_class\":\"running\","
        "\"entity_category\":\"diagnostic\",\"state_topic\":\"%s/status\","
        "\"payload_on\":\"online\",\"payload_off\":\"offline\"", base);
    rc |= disc("binary_sensor", "awake", f);

    snprintf(f, sizeof f, "\"name\":\"Wake reason\",\"entity_category\":\"diagnostic\","
        "\"device_class\":\"enum\",\"options\":[\"home\",\"doorbell\",\"network\",\"motion\",\"other\"],"
        "\"icon\":\"mdi:power-sleep\",\"state_topic\":\"%s/wake\","
        "\"value_template\":\"{{ value_json.reason }}\",\"json_attributes_topic\":\"%s/wake\"", base, base);
    rc |= disc("sensor", "wake_reason", f);

    snprintf(f, sizeof f, "\"name\":\"Network wakes today\",\"entity_category\":\"diagnostic\","
        "\"state_class\":\"total_increasing\",\"unit_of_measurement\":\"wakes\","
        "\"icon\":\"mdi:wifi-arrow-up-down\",\"state_topic\":\"%s/wake_count\","
        "\"value_template\":\"{{ value_json.count }}\",\"json_attributes_topic\":\"%s/wake_count\"", base, base);
    rc |= disc("sensor", "network_wakes", f);

    snprintf(f, sizeof f, "\"name\":\"Battery\",\"device_class\":\"battery\",\"unit_of_measurement\":\"%%\","
        "\"state_class\":\"measurement\",\"state_topic\":\"%s/battery\","
        "\"value_template\":\"{{ value_json.level }}\",\"json_attributes_topic\":\"%s/battery\"", base, base);
    rc |= disc("sensor", "battery", f);

    snprintf(f, sizeof f, "\"name\":\"Temperature\",\"device_class\":\"temperature\","
        "\"unit_of_measurement\":\"\\u00b0C\",\"state_class\":\"measurement\",\"entity_category\":\"diagnostic\","
        "\"state_topic\":\"%s/battery\",\"value_template\":\"{{ value_json.temp }}\"", base);
    rc |= disc("sensor", "temperature", f);

    snprintf(f, sizeof f, "\"name\":\"Charging\",\"device_class\":\"battery_charging\","
        "\"state_topic\":\"%s/battery\",\"value_template\":\"{{ 'ON' if value_json.status == 'charging' else 'OFF' }}\"", base);
    rc |= disc("binary_sensor", "charging", f);

    snprintf(f, sizeof f, "\"name\":\"Charger connected\",\"device_class\":\"plug\","
        "\"state_topic\":\"%s/battery\",\"value_template\":\"{{ 'ON' if value_json.source == 'usb' else 'OFF' }}\"", base);
    rc |= disc("binary_sensor", "charger", f);

    snprintf(f, sizeof f, "\"name\":\"Power source\",\"device_class\":\"enum\","
        "\"options\":[\"battery\",\"usb\",\"unknown\"],\"entity_category\":\"diagnostic\","
        "\"state_topic\":\"%s/battery\",\"value_template\":\"{{ value_json.source }}\"", base);
    rc |= disc("sensor", "power_source", f);

    snprintf(f, sizeof f, "\"name\":\"Night mode\",\"icon\":\"mdi:weather-night\","
        "\"state_topic\":\"%s/night\"", base);
    rc |= disc("binary_sensor", "night_mode", f);

    /* Meaningful only while Linux is up: unavailable while the camera sleeps. */
    snprintf(f, sizeof f, "\"name\":\"Screen\",\"icon\":\"mdi:monitor\",\"state_topic\":\"%s/screen\","
        "\"availability_topic\":\"%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\"",
        base, base);
    rc |= disc("binary_sensor", "screen", f);

    snprintf(f, sizeof f, "\"name\":\"Wi-Fi signal\",\"icon\":\"mdi:wifi\",\"unit_of_measurement\":\"%%\","
        "\"state_class\":\"measurement\",\"entity_category\":\"diagnostic\",\"state_topic\":\"%s/wifi\","
        "\"availability_topic\":\"%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\"",
        base, base);
    rc |= disc("sensor", "wifi_signal", f);

    snprintf(f, sizeof f, "\"name\":\"Charge state\",\"device_class\":\"enum\","
        "\"options\":[\"not_charging\",\"charging\",\"charged\",\"unknown\"],\"entity_category\":\"diagnostic\","
        "\"state_topic\":\"%s/battery\",\"value_template\":\"{{ value_json.status }}\"", base);
    rc |= disc("sensor", "charge_state", f);

    snprintf(f, sizeof f, "\"name\":\"Talking\",\"icon\":\"mdi:account-voice\",\"state_topic\":\"%s/talking\","
        "\"availability_topic\":\"%s/status\",\"payload_available\":\"online\",\"payload_not_available\":\"offline\"",
        base, base);
    rc |= disc("binary_sensor", "talking", f);

    /* retain: the command is kept by the broker and read again after each boot. */
    snprintf(f, sizeof f, "\"name\":\"Talk volume\",\"icon\":\"mdi:volume-high\",\"entity_category\":\"config\","
        "\"min\":0,\"max\":100,\"step\":1,\"mode\":\"slider\",\"unit_of_measurement\":\"%%\",\"retain\":true,"
        "\"command_topic\":\"%s/talk_volume/set\",\"state_topic\":\"%s/talk_volume\"", base, base);
    rc |= disc("number", "talk_volume", f);

    /* Half duplex by voice: talk audio above this level mutes the camera microphone. */
    snprintf(f, sizeof f, "\"name\":\"Talk voice threshold\",\"icon\":\"mdi:account-voice\",\"entity_category\":\"config\","
        "\"min\":-70,\"max\":-20,\"step\":1,\"mode\":\"slider\",\"unit_of_measurement\":\"dBFS\",\"retain\":true,"
        "\"command_topic\":\"%s/talk_vad/set\",\"state_topic\":\"%s/talk_vad\"", base, base);
    rc |= disc("number", "talk_vad", f);

    if (access(NAS_CONF, F_OK) == 0) {   /* clip upload by cp4-video */
        snprintf(f, sizeof f, "\"name\":\"Clip upload\",\"device_class\":\"enum\","
            "\"options\":[\"ok\",\"skipped\",\"unreachable\",\"refused\"],\"entity_category\":\"diagnostic\","
            "\"icon\":\"mdi:cloud-upload\",\"state_topic\":\"%s/upload\"", base);
        rc |= disc("sensor", "upload", f);
        snprintf(f, sizeof f, "\"name\":\"Last clip\",\"icon\":\"mdi:filmstrip\","
            "\"entity_category\":\"diagnostic\",\"state_topic\":\"%s/upload_clip\"", base);
        rc |= disc("sensor", "upload_clip", f);
    }
    return rc;
}

/* ---------- main ---------- */

static void read_secret(const char *path, char *out, size_t cap) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)cap, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

static const char *charge_name(int s) {
    switch (s) { case 0: return "not_charging"; case 1: return "charging"; case 3: return "charged"; default: return "unknown"; }
}

static const char *source_name(int t) {
    switch (t) { case 2: return "battery"; case 3: return "usb"; default: return "unknown"; }
}

static double uptime_s(void) {
    char b[64] = { 0 };
    int f = open("/proc/uptime", O_RDONLY);
    if (f < 0) return 0;
    ssize_t n = read(f, b, sizeof b - 1); close(f);
    return n > 0 ? atof(b) : 0;
}

static int32_t read_int_file(const char *path, int32_t dflt) {
    char b[32] = { 0 };
    int f = open(path, O_RDONLY);
    if (f < 0) return dflt;
    ssize_t n = read(f, b, sizeof b - 1); close(f);
    return n > 0 ? (int32_t)atol(b) : dflt;
}

static void write_int_file(const char *path, long v) {
    char b[32]; int n = snprintf(b, sizeof b, "%ld\n", v);
    int f = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (f < 0) return;
    if (write(f, b, (size_t)n) != n) logf_("cannot write %s", path);
    close(f);
}

/* ---------- talk ---------- */
static int talk_volume = -1;                       /* -1: no command seen yet */
static int talk_volume_published = -1;
static int talk_vad = 1, talk_vad_published = 1;    /* 1: none yet (valid values are <= -20) */
static char up_last[64];                           /* last published upload line */

/* A retained number command: "<base>/<name>/set" -> value in [lo, hi]. */
static int number_command(uint8_t type, uint8_t *b, size_t n, const char *name, int lo, int hi, int *out) {
    char want[160]; snprintf(want, sizeof want, "%s/%s/set", base, name);
    if (n < 2) return 0;
    size_t tl = ((size_t)b[0] << 8) | b[1], pos = 2 + tl + (((type >> 1) & 3) ? 2 : 0);
    if (pos > n || tl != strlen(want) || memcmp(b + 2, want, tl)) return 0;
    char v[16]; size_t vl = n - pos; if (vl >= sizeof v) return 1;
    memcpy(v, b + pos, vl); v[vl] = 0;
    char *end; double d = strtod(v, &end);          /* HA may send "70" or "70.0" */
    while (*end == ' ' || *end == '\r' || *end == '\n') end++;
    if (end == v || *end || !(d >= lo && d <= hi)) return 1;   /* also rejects nan */
    *out = (int)(d < 0 ? d - 0.5 : d + 0.5);
    return 1;
}

static void on_publish(uint8_t type, uint8_t *b, size_t n) {
    int v = -1;
    if (number_command(type, b, n, "talk_volume", 0, 100, &v) && v >= 0) {
        talk_volume = v; write_int_file(TALK_VOLUME, v);
    }
    v = 1;
    if (number_command(type, b, n, "talk_vad", -70, -20, &v) && v <= -20) {
        talk_vad = v; write_int_file(TALK_VAD, v);
    }
}

/* ---------- network wake budget ----------
 * The Wi-Fi module ignores network wakes after 99 per day (and all day if the
 * previous day had more than 199). The module's counter cannot be read, so we
 * count network wakes that booted Linux. The count lives in our own retained
 * topic on the broker: read it once at boot, add one, publish it back. */
static int sub_unsub(uint8_t type, const char *topic, uint16_t id) {
    plen = 0; put16(id); putstr(topic);
    if (type == 0x82) put8(0);                     /* SUBSCRIBE: QoS 0 */
    return send_packet(type);
}

static uint16_t new_id(void) { uint16_t id = next_id++; if (!next_id) next_id = 1; return id; }

/* 0: stored counter read; -1: none (or unreadable). */
static int read_wake_count(const char *topic, long *day, long *count, long *prev) {
    if (sub_unsub(0x82, topic, new_id())) return -1;
    int got = -1; uint8_t b[512]; size_t n;
    uint64_t deadline = now_ms() + 2000;
    for (;;) {
        uint64_t now = now_ms();
        if (now >= deadline) break;
        int t = read_packet(b, sizeof b - 1, &n, (int)(deadline - now));
        if (t < 0) break;
        if ((t & 0xf0) == 0x90 && deadline > now + 500) deadline = now + 500;   /* SUBACK: retained follows */
        if ((t & 0xf0) == 0x30 && n >= 2) {
            size_t tl = ((size_t)b[0] << 8) | b[1], pos = 2 + tl + (((t >> 1) & 3) ? 2 : 0);
            if (pos <= n && tl == strlen(topic) && !memcmp(b + 2, topic, tl)) {
                b[n] = 0;
                const char *j = (const char *)b + pos, *k1 = strstr(j, "\"day\":"), *k2 = strstr(j, "\"count\":"), *k3 = strstr(j, "\"prev\":");
                if (k1 && k2 && k3) { *day = strtol(k1 + 6, NULL, 10); *count = strtol(k2 + 8, NULL, 10); *prev = strtol(k3 + 7, NULL, 10); got = 0; }
                break;
            }
            on_publish((uint8_t)t, b, n);
        }
    }
    sub_unsub(0xA2, topic, new_id());              /* UNSUBSCRIBE before we publish to it */
    return got;
}

static void count_network_wake(void) {
    if (access(COUNT_MARK, F_OK) == 0) return;     /* already counted this boot */
    char topic[160]; snprintf(topic, sizeof topic, "%s/wake_count", base);
    long day = -1, count = 0, prev = 0;
    if (read_wake_count(topic, &day, &count, &prev)) { day = -1; count = 0; prev = 0; }
    time_t t = time(NULL);
    int clock_ok = t >= 1735689600;                /* 2025-01-01: clock is set */
    long today = clock_ok ? (long)(t / 86400) : day;
    if (day == today) count++;
    else { prev = (day >= 0 && today == day + 1) ? count : 0; count = 1; }
    char date[16] = "unknown";
    if (clock_ok) {                                /* civil date from days (UTC), no libc time zone code */
        long z = (long)(t / 86400) + 719468, era = z / 146097, doe = z - era * 146097;
        long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
        snprintf(date, sizeof date, "%04ld-%02ld-%02ld", yoe + era * 400 + (m <= 2), m, d);
    }
    char p[256];
    snprintf(p, sizeof p, "{\"day\":%ld,\"count\":%ld,\"prev\":%ld,\"date_utc\":\"%s\",\"limit\":%d,"
        "\"remaining\":%ld,\"blocked_today\":%s}", today, count, prev, date, WAKE_LIMIT,
        count >= WAKE_LIMIT ? 0 : WAKE_LIMIT - count, prev > 199 ? "true" : "false");
    if (!pub_sub("wake_count", p, 1, 1)) write_int_file(COUNT_MARK, count);
    logf_("network wakes today %ld (previous day %ld)", count, prev);
}

int main(int argc, char **argv) {
    if (argc != 6) { fprintf(stderr, "usage: %s HOST PORT USER PASSFILE SERIAL\n", argv[0]); return 2; }
    signal(SIGPIPE, SIG_IGN);
    char pass[128]; read_secret(argv[4], pass, sizeof pass);
    if (!pass[0]) { logf_("no password in %s", argv[4]); return 2; }
    /* The kernel hostname is unset on this camera; the serial names the device. */
    if (!argv[5][0] || strlen(argv[5]) >= sizeof serial ||
        strspn(argv[5], "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(argv[5])) {
        logf_("bad serial"); return 2;
    }
    strcpy(serial, argv[5]);
    snprintf(base, sizeof base, "cp4/%s", serial);
    int src = wake_source();
    logf_("wake source %d (%s)", src, reason_name(src));

    /* Wi-Fi comes up a few seconds into boot: retry for up to 30 s. */
    int rc = -1;
    for (int i = 0; i < 60; i++) {
        sock = tcp_connect(argv[1], atoi(argv[2]));
        if (sock >= 0) {
            rc = mqtt_connect(argv[3], pass);
            if (rc == 0) break;
            close(sock); sock = -1;
            if (rc == -2) return 1;               /* auth refused: do not hammer */
        }
        usleep(500000);
    }
    if (rc) { logf_("broker unreachable"); return 1; }

    /* The event first when the button woke us: it is what the user waits for.
     * Discovery is retained, so HA already knows the entity after first boot. */
    int first_run = access(EVENT_MARK, F_OK) != 0;   /* first start in this boot */
    if (!first_run) {
        logf_("restart: wake event already sent this boot");
    } else {
        int sent = 0;                     /* 0 = acknowledged (QoS 1) or nothing to send */
        if (src == SRC_BELL) sent = pub_sub("doorbell", "{\"event_type\":\"press\"}", 1, 0);
        if (src == SRC_HOME) sent = pub_sub("home_button", "{\"event_type\":\"press\"}", 1, 0);
        if (src == SRC_PIR) sent = pub_sub("motion", "ON", 1, 0);
        if (sent == 0) {
            int f = open(EVENT_MARK, O_WRONLY | O_CREAT, 0600);
            if (f >= 0) close(f);
        }
    }
    if (discovery()) logf_("discovery publish failed");
    pub_sub("status", "online", 1, 1);
    char p[256];
    snprintf(p, sizeof p, "{\"source\":%d,\"reason\":\"%s\",\"time\":%ld}", src, reason_name(src), (long)time(NULL));
    pub_sub("wake", p, 1, 1);
    if (src == SRC_LAN) count_network_wake();
    pub_sub("talking", read_int_file(TALK_STATE, 0) == 1 ? "ON" : "OFF", 1, 1);
    int last_talking = read_int_file(TALK_STATE, 0) == 1;
    {   /* the retained volume command arrives right after SUBACK */
        char t[160]; snprintf(t, sizeof t, "%s/talk_volume/set", base);
        if (sub_unsub(0x82, t, new_id())) logf_("talk volume subscribe failed");
        snprintf(t, sizeof t, "%s/talk_vad/set", base);
        if (sub_unsub(0x82, t, new_id())) logf_("talk threshold subscribe failed");
    }
    uint64_t volume_default_at = now_ms() + 3000;
    logf_("published; watching");

    int mem = -1;                       /* -1 not yet, -2 disabled */
    /* ezapp's counter starts at 0 each boot and does not include a press that
     * woke the camera, so 0 is the right base even for presses made before we
     * could read it. After a restart, continue from what was already sent. */
    int32_t bell_base = read_int_file(BELL_MARK, 0);
    int32_t last_bat[4] = { -1, -1, -1, -1 };
    uint64_t next_bat = 0, bat_published = 0, next_mem_try = 0, next_state = 0, wifi_published = 0;
    int32_t last_icr = -1, last_wifi = -1;
    int last_screen = -1;
    /* Home button while awake: no counter exists, so it is inferred from the
     * screen. (B) off-request rising while the screen is on = press that turns
     * it off. (A) screen 0/2 -> 1 not caused by a ring = press that turns it on;
     * the first screen-on after a button wake is the boot GUI, not a press. */
    int32_t prev_scr = -1, prev_off = -1, icr_seen = -1;
    int boot_skip = (src == SRC_HOME || src == SRC_BELL), bell_changed = 0;
    uint64_t home_due = 0; int home_pending = 0;
    uint8_t b[512]; size_t n;

    for (;;) {
        int r = read_packet(b, sizeof b, &n, TICK_MS);
        if (r == -2) break;                      /* broker closed the session */
        if (r >= 0 && (r & 0xf0) == 0x30) on_publish((uint8_t)r, b, n);
        uint64_t now = now_ms();

        if (talk_volume < 0 && now >= volume_default_at) talk_volume = TALK_VOLUME_DEFAULT;
        if (talk_volume >= 0 && talk_volume != talk_volume_published) {
            char v[8]; snprintf(v, sizeof v, "%d", talk_volume);
            if (!pub_sub("talk_volume", v, 1, 1)) talk_volume_published = talk_volume;
        }
        if (talk_vad > 0 && now >= volume_default_at) talk_vad = TALK_VAD_DEFAULT;
        if (talk_vad <= 0 && talk_vad != talk_vad_published) {
            char v[8]; snprintf(v, sizeof v, "%d", talk_vad);
            if (!pub_sub("talk_vad", v, 1, 1)) talk_vad_published = talk_vad;
        }
        int talking = read_int_file(TALK_STATE, 0) == 1;
        if (talking != last_talking && !pub_sub("talking", talking ? "ON" : "OFF", 1, 1)) last_talking = talking;
        {   /* clip upload outcome, retained: "ok 2026-12-18/075150.ts" -> upload, upload_clip */
            char u[64] = { 0 }; int f = open(UPLOAD, O_RDONLY);
            if (f >= 0) {
                ssize_t k = read(f, u, sizeof u - 1); close(f);
                if (k > 0 && u[k - 1] == '\n' && strcmp(u, up_last)) {
                    char *clip = strchr(u, ' '); u[k - 1] = 0;
                    if (clip) *clip++ = 0;
                    if ((!clip || strcmp(u, "ok") || !pub_sub("upload_clip", clip, 1, 1)) && !pub_sub("upload", u, 1, 1))
                        { u[k - 1] = '\n'; if (clip) clip[-1] = ' '; memcpy(up_last, u, sizeof up_last); }
                }
            }
        }

        if (mem == -1 && now >= next_mem_try) {  /* ezapp may still be starting */
            int m = open_ezapp_mem();
            if (m >= 0) { mem = m; logf_("telemetry on"); }
            else if (m == -2) mem = -2;
            else next_mem_try = now + 1000;
        }
        if (mem >= 0) {
            int32_t cnt;
            if (!peek32(mem, A_BELL_CNT, &cnt, 1) && cnt >= 0) {
                if (cnt < bell_base || cnt - bell_base > 10) {   /* implausible: resync, send nothing */
                    logf_("doorbell counter %d, base %d: resync", (int)cnt, (int)bell_base);
                    bell_base = cnt; write_int_file(BELL_MARK, cnt);
                } else if (cnt > bell_base) {
                    bell_changed = 1;
                    for (int32_t k = bell_base; k < cnt; k++) {
                        logf_("doorbell press");
                        pub_sub("doorbell", "{\"event_type\":\"press\"}", 1, 0);
                    }
                    bell_base = cnt; write_int_file(BELL_MARK, cnt);
                }
            }
            int32_t sc, off, lr, zz = 1;
            if (peek32(mem, A_SLEEPING, &zz, 1)) zz = 1;          /* unreadable: assume sleeping */
            if (zz) { home_due = 0; home_pending = 0; }
            if (!peek32(mem, A_SCREEN, &sc, 1) && !peek32(mem, A_SCREEN_OFF, &off, 1) &&
                !peek32(mem, A_RING_TIME, &lr, 1)) {
                if (sc != prev_scr || off != prev_off)
                    logf_("screen %d off-request %d sleeping %d (uptime %.1f)", (int)sc, (int)off, (int)zz, uptime_s());
                if (prev_scr >= 0 && (prev_scr == 0 || prev_scr == 2) && sc == 1) {
                    long age = (long)time(NULL) - (long)lr;
                    int ring = bell_changed || (lr > 0 && age >= -3 && age <= 3);
                    if (boot_skip) boot_skip = 0;
                    else if (!ring && !zz) {
                        if (!home_pending) home_due = now + 600;   /* one more poll: sleep check */
                        home_pending++;
                    }
                } else if (prev_scr < 0 && (sc == 1 || sc == 2)) {
                    /* First look at the screen. A PIR or network wake does not turn
                     * it on, so a screen already on (or on and off again) means a
                     * press before telemetry started: a ring or the home button. */
                    long age = (long)time(NULL) - (long)lr;
                    int ring = bell_changed || bell_base > 0 || (lr > 0 && age >= -30 && age <= 3);
                    if (first_run && !boot_skip && !ring && !zz) {
                        logf_("home button before telemetry (screen %d)", (int)sc);
                        if (!home_pending) home_due = now + 600;
                        home_pending++;
                    }
                    boot_skip = 0;
                }
                /* The screen may already be off by the next poll. */
                if (prev_off == 0 && off == 1 && prev_scr == 1 && !zz) {
                    logf_("home button (screen off)");
                    pub_sub("home_button", "{\"event_type\":\"press\"}", 1, 0);
                }
                prev_scr = sc; prev_off = off;
            }
            bell_changed = 0;
            if (home_due && now >= home_due) {
                home_due = 0;
                for (; home_pending > 0; home_pending--) if (!zz) {
                    logf_("home button (screen on)");
                    pub_sub("home_button", "{\"event_type\":\"press\"}", 1, 0);
                }
            }
            if (now >= next_bat) {
                next_bat = now + BAT_EVERY_MS;
                int32_t ts, bat[4];
                if (!peek32(mem, A_BAT_TS, &ts, 1) && ts != -1 && ts != 0 &&
                    !peek32(mem, A_BAT, bat, 4) && bat[0] >= 0 && bat[0] <= 100) {
                    if (memcmp(bat, last_bat, sizeof bat) || now - bat_published >= BAT_REPUBLISH_MS) {
                        snprintf(p, sizeof p,
                            "{\"level\":%d,\"status\":\"%s\",\"source\":\"%s\",\"status_code\":%d,\"source_code\":%d,"
                            "\"temp\":%d,\"updated\":%ld}",
                            (int)bat[0], charge_name(bat[1]), source_name(bat[2]), (int)bat[1], (int)bat[2], (int)bat[3], (long)ts);
                        if (!pub_sub("battery", p, 1, 1)) { memcpy(last_bat, bat, sizeof bat); bat_published = now; }
                    }
                }
            }
        }
        if (mem >= 0 && now >= next_state) {
            next_state = now + STATE_EVERY_MS;
            int32_t v;
            /* Publish day/night only once two reads agree: right after boot the
             * IR-cut value briefly reads "day" before the first measurement. */
            if (uptime_s() >= 5.0 && !peek32(mem, A_ICR, &v, 1) && (v == 0 || v == 1)) {
                if (v == icr_seen && v != last_icr && !pub_sub("night", v ? "OFF" : "ON", 1, 1)) last_icr = v;
                icr_seen = v;
            }
            if (!peek32(mem, A_SCREEN, &v, 1) && v >= 0 && v <= 2) {
                int on = v == 1;
                if (on != last_screen && !pub_sub("screen", on ? "ON" : "OFF", 1, 1)) last_screen = on;
            }
            if (!peek32(mem, A_WIFI, &v, 1) && v > 0 && v <= 100 &&
                v != last_wifi && now - wifi_published >= 10000) {
                char w[16]; snprintf(w, sizeof w, "%d", (int)v);
                if (!pub_sub("wifi", w, 1, 1)) { last_wifi = v; wifi_published = now; }
            }
        }
        if (now - last_tx >= KEEPALIVE * 1000 / 2) {
            plen = 0;
            if (send_packet(0xC0)) break;        /* PINGREQ */
        }
    }
    logf_("connection lost");
    return 1;
}

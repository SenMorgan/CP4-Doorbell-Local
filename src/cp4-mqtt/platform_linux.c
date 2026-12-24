#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "platform.h"

/* The verified build of the vendor app (V5.3.3 build 251118). */
#ifndef VENDOR_MD5
#define VENDOR_MD5 "8a4f3c1bf4f850318a17fae01305c20b"
#endif
#define VENDOR_PROGRAM "/dav/ezapp"

const char *plat_path(const char *absolute) {
#ifdef CP4_HOST_TEST
    static char buf[4][512];
    static int next;
    const char *root = getenv("CP4_TEST_ROOT");
    if (!root) abort();                       /* a test must never touch the host's files */
    next = (next + 1) % 4;
    snprintf(buf[next], sizeof buf[next], "%s%s", root, absolute);
    return buf[next];
#else
    return absolute;
#endif
}

uint64_t plat_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

long plat_time_s(void) {
    return (long)time(NULL);
}

void plat_log(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fprintf(stderr, "cp4-mqtt: ");
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
    fflush(stderr);
    fsync(2);                     /* rare lines; keep them if power goes off (sleep) */
}

/* At most cap - 1 bytes, NUL terminated. Returns the count, or -1. */
static int read_file(const char *path, char *out, size_t cap) {
    out[0] = 0;
    int f = open(plat_path(path), O_RDONLY);
    if (f < 0) return -1;
    ssize_t n = read(f, out, cap - 1);
    close(f);
    if (n < 0) return -1;
    out[n] = 0;
    return (int)n;
}

double plat_uptime_s(void) {
    char b[64];
    return read_file("/proc/uptime", b, sizeof b) > 0 ? atof(b) : 0;
}

int plat_wake_source(void) {
    char b[2048];
    if (read_file("/proc/cmdline", b, sizeof b) <= 0) return -1;
    const char *p = strstr(b, "WAKEUP_SOURCE=");
    return p ? atoi(p + 14) : -1;
}

static int find_vendor_app(void) {
    DIR *d = opendir(plat_path("/proc"));
    struct dirent *e;
    int pid = -1;
    if (!d) return -1;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[300], cmd[64];
        snprintf(path, sizeof path, "/proc/%s/cmdline", e->d_name);
        if (read_file(path, cmd, sizeof cmd) > 0 && !strcmp(cmd, VENDOR_PROGRAM)) {
            pid = atoi(e->d_name);
            break;
        }
    }
    closedir(d);
    return pid;
}

int plat_open_vendor_mem(void) {
    int pid = find_vendor_app();
    if (pid <= 0) return VENDOR_MEM_NOT_YET;
    char path[64], command[600], hash[80] = { 0 };
    snprintf(path, sizeof path, "/proc/%d/exe", pid);
    snprintf(command, sizeof command, "md5sum %s", plat_path(path));
    FILE *p = popen(command, "r");
    if (!p) return VENDOR_MEM_NOT_YET;
    if (!fgets(hash, sizeof hash, p)) hash[0] = 0;
    pclose(p);
    if (!hash[0]) return VENDOR_MEM_NOT_YET;
    if (strncmp(hash, VENDOR_MD5, 32)) {
        plat_log("unexpected vendor app build; telemetry off");
        return VENDOR_MEM_OTHER_BUILD;
    }
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    int fd = open(plat_path(path), O_RDONLY);
    return fd < 0 ? VENDOR_MEM_NOT_YET : fd;
}

int plat_peek32(int mem, uint32_t address, int32_t *out, int count) {
    size_t n = sizeof(int32_t) * (size_t)count;
    return pread(mem, out, n, (off_t)address) == (ssize_t)n ? 0 : -1;
}

int plat_read_line(const char *path, char *out, size_t cap) {
    char b[256];
    int n = read_file(path, b, sizeof b);
    if (n <= 0) return -1;
    char *end = strchr(b, '\n');
    if (!end || (size_t)(end - b) >= cap) return -1;
    *end = 0;
    memcpy(out, b, (size_t)(end - b) + 1);
    return (int)(end - b);
}

int plat_write_line_atomic(const char *path, const char *line) {
    char fresh[600], text[256];
    int n = snprintf(text, sizeof text, "%s\n", line);
    if (n < 0 || (size_t)n >= sizeof text) return -1;
    const char *target = plat_path(path);
    snprintf(fresh, sizeof fresh, "%s.new", target);
    int f = open(fresh, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (f < 0) return -1;
    int ok = write(f, text, (size_t)n) == n && !fsync(f);
    close(f);
    if (!ok || rename(fresh, target)) {
        unlink(fresh);
        return -1;
    }
    return 0;
}

long plat_read_long(const char *path, long fallback) {
    char b[32];
    return read_file(path, b, sizeof b) > 0 ? atol(b) : fallback;
}

int plat_write_long(const char *path, long value) {
    char b[24];
    snprintf(b, sizeof b, "%ld", value);
    int rc = plat_write_line_atomic(path, b);
    if (rc) plat_log("cannot write %s", path);
    return rc;
}

int plat_exists(const char *path) {
    return access(plat_path(path), F_OK) == 0;
}

void plat_marker_create(const char *path) {
    int f = open(plat_path(path), O_WRONLY | O_CREAT, 0600);
    if (f >= 0) close(f);
}

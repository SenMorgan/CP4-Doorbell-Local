/* Everything that touches the camera's Linux: files, /proc, the vendor app's memory
 * (read only) and the clock. In the host test build (CP4_HOST_TEST) every absolute
 * path is looked up below $CP4_TEST_ROOT. */
#ifndef CP4_PLATFORM_H
#define CP4_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

/* The result stays valid for the next three calls. */
const char *plat_path(const char *absolute);

uint64_t plat_now_ms(void);                      /* monotonic */
long plat_time_s(void);                          /* camera clock */
double plat_uptime_s(void);
void plat_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

int plat_wake_source(void);                      /* from the kernel command line; -1 unknown */

#define VENDOR_MEM_NOT_YET (-1)                  /* the vendor app is still starting */
#define VENDOR_MEM_OTHER_BUILD (-2)              /* not the verified build: never read it */
int plat_open_vendor_mem(void);                  /* a read-only descriptor, or one of the above */
/* count int32 words at a fixed address. 0 ok, -1 failed. */
int plat_peek32(int mem, uint32_t address, int32_t *out, int count);

/* The first line of a file without its line feed. Returns its length, or -1 if the file
 * is absent, longer than cap or has no final line feed (half written). */
int plat_read_line(const char *path, char *out, size_t cap);
/* Writes "<line>\n" to <path>.new, syncs and renames: whole or not at all. 0 ok. */
int plat_write_line_atomic(const char *path, const char *line);
long plat_read_long(const char *path, long fallback);
int plat_write_long(const char *path, long value);
int plat_exists(const char *path);
void plat_marker_create(const char *path);

#endif

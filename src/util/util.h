#ifndef RAPL_UTIL_H
#define RAPL_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RAPL_VERSION "0.1.0"

/* Exit codes of rapl itself; other codes come from the measured command. */
#define EXIT_TIMEOUT 124
#define EXIT_RAPL 125
#define EXIT_NOT_EXECUTABLE 126
#define EXIT_NOT_FOUND 127

void warn(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Resolve a kernel path. Only test builds can redirect it to a fake tree. */
bool kernel_path(char *out, size_t size, const char *format, ...) __attribute__((format(printf, 3, 4)));

/* Test build override; the constant NULL in release builds, so the names do not even get compiled in. */
#ifdef RAPL_TESTING
const char *test_setting(const char *name);
#else
#define test_setting(name) ((const char *)NULL)
#endif

/* Read the whole content at offset 0 as a string; false on error or if it does not fit. */
bool read_fd(int fd, char *out, size_t size);
bool read_file(const char *path, char *out, size_t size);
bool read_u64_fd(int fd, uint64_t *value);

/* Decimal digits only, optionally followed by one newline. */
bool parse_u64(const char *text, uint64_t *value);

/* "0-1,4" style CPU list; calls add() for every CPU. */
bool parse_cpu_list(const char *text, void (*add)(unsigned cpu, void *context), void *context);

bool monotonic_ns(uint64_t *ns);

#endif

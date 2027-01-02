#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void warn(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fputs("rapl: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

#ifdef RAPL_TESTING
const char *test_setting(const char *name) {
    const char *value = getenv(name);
    return value != NULL && value[0] != '\0' ? value : NULL;
}
#endif

bool kernel_path(char *out, size_t size, const char *format, ...) {
    const char *root = "";
#ifdef RAPL_TESTING
    const char *fake = test_setting("RAPL_TEST_ROOT");
    if (fake != NULL) {
        root = fake;
    }
#endif
    int used = snprintf(out, size, "%s", root);
    if (used < 0 || (size_t)used >= size) {
        return false;
    }
    va_list args;
    va_start(args, format);
    int more = vsnprintf(out + used, size - (size_t)used, format, args);
    va_end(args);
    return more >= 0 && (size_t)more < size - (size_t)used;
}

bool read_fd(int fd, char *out, size_t size) {
    size_t used = 0;
    while (used < size) {
        ssize_t got = pread(fd, out + used, size - used, (off_t)used);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0) {
            return false;
        }
        if (got == 0) {
            out[used] = '\0';
            return true;
        }
        used += (size_t)got;
    }
    errno = EOVERFLOW;
    return false;
}

bool read_file(const char *path, char *out, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = read_fd(fd, out, size);
    int saved = errno;
    close(fd);
    errno = saved;
    return ok;
}

bool parse_u64(const char *text, uint64_t *value) {
    uint64_t result = 0;
    const char *at = text;
    for (; *at >= '0' && *at <= '9'; at++) {
        uint64_t digit = (uint64_t)(*at - '0');
        if (result > (UINT64_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    if (at == text || (*at != '\0' && strcmp(at, "\n") != 0)) {
        return false;
    }
    *value = result;
    return true;
}

bool read_u64_fd(int fd, uint64_t *value) {
    char text[32];
    return read_fd(fd, text, sizeof text) && parse_u64(text, value);
}

bool parse_cpu_list(const char *text, void (*add)(unsigned cpu, void *context), void *context) {
    const char *at = text;
    while (*at != '\0' && *at != '\n') {
        unsigned range[2] = {0, 0};
        int parts = 0;
        do {
            if (*at < '0' || *at > '9') {
                return false;
            }
            unsigned number = 0;
            for (; *at >= '0' && *at <= '9'; at++) {
                number = number * 10 + (unsigned)(*at - '0');
                if (number >= CPU_SETSIZE) {
                    return false;
                }
            }
            range[parts++] = number;
        } while (parts < 2 && *at == '-' && at++);
        unsigned last = parts == 2 ? range[1] : range[0];
        for (unsigned cpu = range[0]; cpu <= last; cpu++) {
            add(cpu, context);
        }
        if (*at == ',') {
            at++;
        } else if (*at != '\0' && *at != '\n') {
            return false;
        }
    }
    return true;
}

bool monotonic_ns(uint64_t *ns) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return false;
    }
    *ns = (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
    return true;
}

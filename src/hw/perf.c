#include "hw.h"

#include "../util/util.h"

#include <errno.h>
#include <linux/perf_event.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

bool perf_open(struct perf *perf, int cgroup) {
    cpu_set_t online;
    perf->count = 0;
    if (test_setting("RAPL_TEST_CACHE_MISSES") != NULL) {
        return true;
    }
    if (!online_cpus(&online)) {
        return false;
    }
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof attr);
    attr.size = sizeof attr;
    attr.type = PERF_TYPE_HARDWARE;
    attr.config = PERF_COUNT_HW_CACHE_MISSES;
    attr.disabled = 1;
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
    for (int cpu = 0; cpu < HW_MAX_CPUS; cpu++) {
        if (!CPU_ISSET((size_t)cpu, &online)) {
            continue;
        }
        long fd = syscall(SYS_perf_event_open, &attr, cgroup, cpu, -1,
                          (unsigned long)(PERF_FLAG_PID_CGROUP | PERF_FLAG_FD_CLOEXEC));
        if (fd < 0) {
            warn("cannot count cache misses on CPU %d: %s", cpu, strerror(errno));
            return false;
        }
        perf->fd[perf->count++] = (int)fd;
    }
    return true;
}

bool perf_enable(const struct perf *perf) {
    for (size_t i = 0; i < perf->count; i++) {
        if (ioctl(perf->fd[i], PERF_EVENT_IOC_ENABLE, 0) != 0) {
            warn("cannot start the cache miss counter: %s", strerror(errno));
            return false;
        }
    }
    return true;
}

bool perf_finish(const struct perf *perf, uint64_t *cache_misses) {
    const char *fake = test_setting("RAPL_TEST_CACHE_MISSES");
    if (fake != NULL) {
        return parse_u64(fake, cache_misses);
    }
    uint64_t total = 0;
    for (size_t i = 0; i < perf->count; i++) {
        uint64_t value[3]; /* count, time enabled, time running */
        if (ioctl(perf->fd[i], PERF_EVENT_IOC_DISABLE, 0) != 0 ||
            read(perf->fd[i], value, sizeof value) != (ssize_t)sizeof value) {
            warn("cannot read the cache miss counter: %s", strerror(errno));
            return false;
        }
        if (value[2] < value[1]) {
            warn("the cache miss counter was multiplexed; the count would only be an estimate");
            return false;
        }
        total += value[0];
    }
    *cache_misses = total;
    return true;
}

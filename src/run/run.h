#ifndef RAPL_RUN_H
#define RAPL_RUN_H

#include "../cgroup/cgroup.h"
#include "../energy/energy.h"
#include "../hw/hw.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

struct run_config {
    char **command; /* argument vector, terminated by NULL; never passed to a shell */
    uint64_t timeout_ns;
    uint64_t interval_ns;
    int cpu; /* -1: no restriction */
    sigset_t mask; /* signal mask of the caller, restored for the command */
};

struct run_result {
    struct timespec started;
    bool single;
    cpu_set_t cpus; /* CPUs the command was allowed to use when it started */
    uint64_t duration_ns;
    uint64_t cpu_time_us;
    uint64_t memory_peak;
    uint64_t memory_average;
    uint64_t cache_misses;
    uint64_t samples;
};

/* The signals that end a run. */
void run_signals(sigset_t *set);

/*
 * Run and measure the command. Returns 0 for a valid measurement, otherwise the exit code of
 * rapl; no result may be written then.
 */
int run_measured(const struct run_config *config, const struct cgroup *cgroup, struct energy *energy,
                 struct sensors *sensors, const struct perf *perf, struct run_result *result);

#endif

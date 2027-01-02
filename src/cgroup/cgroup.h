#ifndef RAPL_CGROUP_H
#define RAPL_CGROUP_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

struct cgroup {
    int directory; /* the run's cgroup, for perf events */
    int procs;
    int kill;
    int events;
    int cpu_stat;
    int memory_current;
    int memory_peak;
    int janitor_pipe;
    pid_t janitor;
};

/*
 * Create an isolated cgroup and start a janitor process that keeps the privileges only to remove
 * it again, even if rapl dies. cpu >= 0 restricts the cgroup to that CPU (cpuset).
 * Everything needed later is opened here, so it keeps working after the privileges are dropped.
 */
bool cgroup_create(struct cgroup *cgroup, int cpu);
bool cgroup_populated(const struct cgroup *cgroup, bool *populated);
bool cgroup_kill(const struct cgroup *cgroup);
bool cgroup_cpu_usage_us(const struct cgroup *cgroup, uint64_t *usage);
/* Kill what is left and remove the cgroup. */
bool cgroup_destroy(struct cgroup *cgroup);

#endif

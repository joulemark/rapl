#ifndef RAPL_CGROUP_H
#define RAPL_CGROUP_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* Fixed limits of a run on a machine with 14 GiB; swap is always off. */
#define RAPL_MEMORY_MAX "8589934592" /* 8 GiB */
#define RAPL_PIDS_MAX "4096"

/* After the timeout of the run plus this time the janitor kills everything. */
#define JANITOR_GRACE_MS 30000u

struct cgroup {
    int directory; /* the run's cgroup, for perf events */
    int procs;
    int kill;
    int events;
    int memory_events;
    int pids_events;
    int cpu_stat;
    int memory_current;
    int memory_peak;
    int janitor_pipe;
    pid_t janitor;
};

/*
 * Create an isolated, limited cgroup and start a janitor process that keeps the privileges only to remove
 * it again, even if rapl dies. cpu >= 0 restricts the cgroup to that CPU (cpuset).
 * The janitor keeps the lock descriptor until the cgroup is gone.
 * Everything needed later is opened here, so it keeps working after the privileges are dropped.
 */
bool cgroup_create(struct cgroup *cgroup, int cpu, uint64_t timeout_ns, int lock);
bool cgroup_populated(const struct cgroup *cgroup, bool *populated);
bool cgroup_kill(const struct cgroup *cgroup);
/* False, with a message, if the run reached one of its limits. */
bool cgroup_within_limits(const struct cgroup *cgroup);
bool cgroup_cpu_usage_us(const struct cgroup *cgroup, uint64_t *usage);
/* Kill what is left and remove the cgroup. */
bool cgroup_destroy(struct cgroup *cgroup);

#endif

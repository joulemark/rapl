#ifndef RAPL_HW_H
#define RAPL_HW_H

#include <sched.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lengths of the result schema are in characters; the buffers allow four bytes each. */
struct machine {
    char cpu_model[128 * 4 + 1];
    char microcode[32 * 4 + 1];
    char kernel[128 * 4 + 1];
};

#define HW_MAX_CPUS CPU_SETSIZE

struct sensors {
    int temperature;
    int frequency[HW_MAX_CPUS];
    size_t frequencies;
    uint64_t temperature_sum;
    uint64_t frequency_sum;
    uint64_t samples;
};

struct perf {
    int fd[HW_MAX_CPUS];
    size_t count;
};

bool machine_read(struct machine *machine);

/* cpu >= 0 records only the frequency of that CPU, otherwise the mean of all online CPUs. */
bool sensors_open(struct sensors *sensors, int cpu);
bool sensors_sample(struct sensors *sensors);

/* Cache misses of one cgroup on all online CPUs. Needs root on real hardware. */
bool perf_open(struct perf *perf, int cgroup);
bool perf_enable(const struct perf *perf);
bool perf_finish(const struct perf *perf, uint64_t *cache_misses);

bool online_cpus(cpu_set_t *set);
/* All CPUs of the core that contains cpu, including cpu itself. */
bool core_cpus(int cpu, cpu_set_t *set);

#endif

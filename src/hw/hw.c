#include "hw.h"

#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

/* Value of the first "key<tab>: value" line. */
static bool cpuinfo_value(const char *line, const char *key, char *out, size_t size) {
    size_t length = strlen(key);
    if (out[0] != '\0' || strncmp(line, key, length) != 0) {
        return true;
    }
    const char *at = line + length;
    at += strspn(at, " \t");
    if (*at != ':') {
        return true;
    }
    at++;
    at += strspn(at, " \t");
    size_t value = strcspn(at, "\n");
    if (value >= size) {
        return false;
    }
    memcpy(out, at, value);
    out[value] = '\0';
    return true;
}

bool machine_read(struct machine *machine) {
    char path[PATH_MAX];
    char line[8192];
    struct utsname system;
    memset(machine, 0, sizeof *machine);
    if (!kernel_path(path, sizeof path, "/proc/cpuinfo")) {
        return false;
    }
    FILE *file = fopen(path, "re");
    if (file == NULL) {
        warn("cannot open %s: %s", path, strerror(errno));
        return false;
    }
    bool ok = true;
    while (ok && (machine->cpu_model[0] == '\0' || machine->microcode[0] == '\0') &&
           fgets(line, sizeof line, file) != NULL) {
        ok = cpuinfo_value(line, "model name", machine->cpu_model, sizeof machine->cpu_model) &&
             cpuinfo_value(line, "microcode", machine->microcode, sizeof machine->microcode);
    }
    ok = !ferror(file) && ok;
    fclose(file);
    if (!ok || machine->cpu_model[0] == '\0' || machine->microcode[0] == '\0') {
        warn("cannot read CPU model and microcode");
        return false;
    }
    if (uname(&system) != 0 || strlen(system.release) >= sizeof machine->kernel) {
        warn("cannot read the kernel version");
        return false;
    }
    memcpy(machine->kernel, system.release, strlen(system.release) + 1);
    return true;
}

static void add_cpu(unsigned cpu, void *context) {
    CPU_SET((size_t)cpu, (cpu_set_t *)context);
}

static bool read_cpu_list(const char *path, cpu_set_t *set) {
    char text[4096];
    CPU_ZERO(set);
    if (!read_file(path, text, sizeof text) || !parse_cpu_list(text, add_cpu, set) || CPU_COUNT(set) == 0) {
        warn("cannot read the CPU list %s", path);
        return false;
    }
    return true;
}

bool online_cpus(cpu_set_t *set) {
    char path[PATH_MAX];
    return kernel_path(path, sizeof path, "/sys/devices/system/cpu/online") && read_cpu_list(path, set);
}

bool core_cpus(int cpu, cpu_set_t *set) {
    char path[PATH_MAX];
    return kernel_path(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu) &&
           read_cpu_list(path, set);
}

/* The CPU temperature: k10temp "Tctl" (AMD) or coretemp "Package id 0" (Intel). */
static int open_temperature(void) {
    static const char *const drivers[][2] = {{"k10temp", "Tctl"}, {"coretemp", "Package id 0"}};
    for (int hwmon = 0; hwmon < 128; hwmon++) {
        char path[PATH_MAX];
        char text[64];
        if (!kernel_path(path, sizeof path, "/sys/class/hwmon/hwmon%d/name", hwmon) ||
            !read_file(path, text, sizeof text)) {
            continue;
        }
        text[strcspn(text, "\n")] = '\0';
        for (size_t driver = 0; driver < sizeof drivers / sizeof drivers[0]; driver++) {
            if (strcmp(text, drivers[driver][0]) != 0) {
                continue;
            }
            for (int sensor = 1; sensor < 64; sensor++) {
                char label[64];
                if (!kernel_path(path, sizeof path, "/sys/class/hwmon/hwmon%d/temp%d_label", hwmon, sensor) ||
                    !read_file(path, label, sizeof label)) {
                    continue;
                }
                label[strcspn(label, "\n")] = '\0';
                if (strcmp(label, drivers[driver][1]) == 0 &&
                    kernel_path(path, sizeof path, "/sys/class/hwmon/hwmon%d/temp%d_input", hwmon, sensor)) {
                    return open(path, O_RDONLY | O_CLOEXEC);
                }
            }
        }
    }
    return -1;
}

bool sensors_open(struct sensors *sensors, int cpu) {
    cpu_set_t online;
    memset(sensors, 0, sizeof *sensors);
    sensors->temperature = open_temperature();
    if (sensors->temperature < 0) {
        warn("no CPU temperature sensor found (k10temp or coretemp)");
        return false;
    }
    if (!online_cpus(&online)) {
        return false;
    }
    for (int at = 0; at < HW_MAX_CPUS; at++) {
        if (!CPU_ISSET((size_t)at, &online) || (cpu >= 0 && at != cpu)) {
            continue;
        }
        char path[PATH_MAX];
        if (!kernel_path(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", at)) {
            return false;
        }
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            warn("cannot open %s: %s", path, strerror(errno));
            return false;
        }
        sensors->frequency[sensors->frequencies++] = fd;
    }
    if (sensors->frequencies == 0) {
        warn("no CPU clock frequency available");
        return false;
    }
    return true;
}

bool sensors_sample(struct sensors *sensors) {
    uint64_t temperature;
    uint64_t total = 0;
    if (!read_u64_fd(sensors->temperature, &temperature) || temperature > 1000000) {
        warn("cannot read the CPU temperature");
        return false;
    }
    for (size_t i = 0; i < sensors->frequencies; i++) {
        uint64_t frequency;
        if (!read_u64_fd(sensors->frequency[i], &frequency) || frequency == 0 || frequency > 100000000) {
            warn("cannot read the CPU frequency");
            return false;
        }
        total += frequency;
    }
    sensors->temperature_sum += temperature;
    sensors->frequency_sum += total / sensors->frequencies;
    sensors->samples++;
    return true;
}

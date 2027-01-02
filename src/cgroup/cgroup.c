#include "cgroup.h"

#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void pause_ms(long milliseconds) {
    struct timespec wait = {milliseconds / 1000, (milliseconds % 1000) * 1000000};
    nanosleep(&wait, NULL);
}

static bool write_text(int fd, const char *text) {
    size_t length = strlen(text);
    return write(fd, text, length) == (ssize_t)length;
}

/*
 * Runs with the original privileges. Its only input is the end of the pipe. The descriptors it
 * duplicates to fixed numbers stay open until _exit, which the analyzer reports as leaks.
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
static _Noreturn void janitor(int pipe_read, int parent, const char *name) {
    setsid();
    for (int number = 1; number < NSIG; number++) {
        if (number != SIGCHLD) {
            signal(number, SIG_IGN);
        }
    }
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(pipe_read, 3) < 0 || dup2(parent, 4) < 0 ||
        close_range(5, ~0U, 0) != 0) {
        _exit(1);
    }
    char byte;
    ssize_t got;
    do {
        got = read(3, &byte, 1);
    } while (got > 0 || (got < 0 && errno == EINTR));

    int group = openat(4, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (group >= 0) {
        int killer = openat(group, "cgroup.kill", O_WRONLY | O_CLOEXEC);
        if (killer >= 0) {
            (void)!write_text(killer, "1");
            close(killer);
        }
        close(group);
    }
    for (int attempt = 0; attempt < 500; attempt++) {
        if (unlinkat(4, name, AT_REMOVEDIR) == 0 || errno == ENOENT) {
            _exit(0);
        }
        pause_ms(10);
    }
    warn("cannot remove the cgroup %s: %s", name, strerror(errno));
    _exit(1);
}

#pragma GCC diagnostic pop

static int open_in(int directory, const char *name, int flags) {
    int fd = openat(directory, name, flags | O_CLOEXEC);
    if (fd < 0) {
        warn("cannot open %s in the cgroup: %s", name, strerror(errno));
    }
    return fd;
}

static bool restrict_to_cpu(int parent, int directory, int cpu) {
    char text[16];
    if (faccessat(directory, "cpuset.cpus", F_OK, 0) != 0) {
        /* The controller is not yet delegated to children of the parent cgroup. */
        int control = openat(parent, "cgroup.subtree_control", O_WRONLY | O_CLOEXEC);
        bool enabled = control >= 0 && write_text(control, "+cpuset");
        if (control >= 0) {
            close(control);
        }
        if (!enabled || faccessat(directory, "cpuset.cpus", F_OK, 0) != 0) {
            if (test_setting("RAPL_TEST_AFFINITY_ONLY") != NULL) {
                return true;
            }
            warn("the cpuset controller is not available; cannot enforce the single CPU");
            return false;
        }
    }
    snprintf(text, sizeof text, "%d", cpu);
    int cpus = open_in(directory, "cpuset.cpus", O_WRONLY);
    bool ok = cpus >= 0 && write_text(cpus, text);
    if (cpus >= 0) {
        close(cpus);
    }
    char effective[64] = "";
    char wanted[18];
    snprintf(wanted, sizeof wanted, "%d\n", cpu);
    int check = ok ? open_in(directory, "cpuset.cpus.effective", O_RDONLY) : -1;
    ok = check >= 0 && read_fd(check, effective, sizeof effective) && strcmp(effective, wanted) == 0;
    if (check >= 0) {
        close(check);
    }
    if (!ok) {
        warn("cannot restrict the cgroup to CPU %d", cpu);
    }
    return ok;
}

bool cgroup_create(struct cgroup *cgroup, int cpu) {
    const char *base = "/sys/fs/cgroup";
    const char *override = test_setting("RAPL_TEST_CGROUP");
    if (override != NULL) {
        base = override;
    }
    int parent = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0) {
        warn("cannot open %s: %s", base, strerror(errno));
        return false;
    }
    char name[32];
    snprintf(name, sizeof name, "rapl-%ld", (long)getpid());
    if (mkdirat(parent, name, 0755) != 0) {
        warn("cannot create a cgroup below %s: %s", base, strerror(errno));
        close(parent);
        return false;
    }

    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) {
        warn("pipe: %s", strerror(errno));
        unlinkat(parent, name, AT_REMOVEDIR);
        close(parent);
        return false;
    }
    cgroup->janitor = fork();
    if (cgroup->janitor < 0) {
        warn("fork: %s", strerror(errno));
        unlinkat(parent, name, AT_REMOVEDIR);
        close(parent);
        close(ends[0]);
        close(ends[1]);
        return false;
    }
    if (cgroup->janitor == 0) {
        close(ends[1]);
        janitor(ends[0], parent, name);
    }
    close(ends[0]);
    cgroup->janitor_pipe = ends[1];

    /* From here on the janitor removes the cgroup when rapl exits. */
    cgroup->directory = openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = cgroup->directory >= 0 && (cpu < 0 || restrict_to_cpu(parent, cgroup->directory, cpu));
    close(parent);
    if (!ok) {
        return false;
    }
    cgroup->procs = open_in(cgroup->directory, "cgroup.procs", O_WRONLY);
    cgroup->kill = open_in(cgroup->directory, "cgroup.kill", O_WRONLY);
    cgroup->events = open_in(cgroup->directory, "cgroup.events", O_RDONLY);
    cgroup->cpu_stat = open_in(cgroup->directory, "cpu.stat", O_RDONLY);
    cgroup->memory_current = open_in(cgroup->directory, "memory.current", O_RDONLY);
    if (cgroup->memory_current < 0) {
        warn("the cgroup memory controller is not enabled below %s", base);
        return false;
    }
    cgroup->memory_peak = open_in(cgroup->directory, "memory.peak", O_RDONLY);
    if (cgroup->memory_peak < 0) {
        warn("this kernel has no memory.peak (Linux 5.19 or later is required)");
        return false;
    }
    return cgroup->procs >= 0 && cgroup->kill >= 0 && cgroup->events >= 0 && cgroup->cpu_stat >= 0;
}

static bool find_value(const char *text, const char *key, uint64_t *value) {
    size_t length = strlen(key);
    for (const char *line = text; line != NULL && *line != '\0';) {
        const char *end = strchr(line, '\n');
        if (strncmp(line, key, length) == 0 && line[length] == ' ') {
            char number[32];
            size_t size = end != NULL ? (size_t)(end - line) - length - 1 : strlen(line + length + 1);
            if (size >= sizeof number) {
                return false;
            }
            memcpy(number, line + length + 1, size);
            number[size] = '\0';
            return parse_u64(number, value);
        }
        line = end != NULL ? end + 1 : NULL;
    }
    return false;
}

bool cgroup_populated(const struct cgroup *cgroup, bool *populated) {
    char text[256];
    uint64_t value;
    if (!read_fd(cgroup->events, text, sizeof text) || !find_value(text, "populated", &value)) {
        warn("cannot read cgroup.events");
        return false;
    }
    *populated = value != 0;
    return true;
}

bool cgroup_kill(const struct cgroup *cgroup) {
    if (pwrite(cgroup->kill, "1", 1, 0) != 1) {
        warn("cannot kill the cgroup: %s", strerror(errno));
        return false;
    }
    return true;
}

bool cgroup_cpu_usage_us(const struct cgroup *cgroup, uint64_t *usage) {
    char text[2048];
    if (!read_fd(cgroup->cpu_stat, text, sizeof text) || !find_value(text, "usage_usec", usage)) {
        warn("cannot read cpu.stat");
        return false;
    }
    return true;
}

bool cgroup_destroy(struct cgroup *cgroup) {
    int status = 0;
    close(cgroup->janitor_pipe);
    pid_t waited;
    do {
        waited = waitpid(cgroup->janitor, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == cgroup->janitor && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

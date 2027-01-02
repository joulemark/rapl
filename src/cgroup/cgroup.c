#include "cgroup.h"

#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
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

static bool write_in(int directory, const char *name, const char *text) {
    int fd = openat(directory, name, O_WRONLY | O_CLOEXEC);
    bool ok = fd >= 0 && write_text(fd, text);
    if (fd >= 0) {
        close(fd);
    }
    return ok;
}

struct janitor {
    int pipe;  /* EOF when rapl is done or gone */
    int ready; /* tells rapl that the janitor is in place */
    int parent;
    int home; /* the cgroup the janitor moves to */
    int lock; /* held until the run cgroup is gone */
    pid_t rapl;
    uint64_t deadline_ns;
    char name[32];
};

/* True if the deadline passed before the pipe was closed. */
static bool wait_for_end(int pipe_read, uint64_t deadline_ns) {
    for (;;) {
        uint64_t now;
        if (!monotonic_ns(&now) || now >= deadline_ns) {
            return true;
        }
        struct pollfd wanted = {pipe_read, POLLIN, 0};
        uint64_t left = (deadline_ns - now) / 1000000 + 1;
        if (poll(&wanted, 1, left > INT_MAX ? INT_MAX : (int)left) > 0) {
            char byte;
            ssize_t got = read(pipe_read, &byte, 1);
            if (got == 0 || (got < 0 && errno != EINTR)) {
                return false;
            }
        }
    }
}

/*
 * Runs with the original privileges and all signals blocked. Its only input is the end of the pipe.
 * It leaves the cgroup of rapl, so that stopping that cgroup does not stop the clean-up, and it
 * enforces a hard deadline in case rapl is stopped. The descriptors it duplicates to fixed numbers
 * stay open until _exit, which the analyzer reports as leaks.
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
static _Noreturn void janitor(const struct janitor *setup) {
    setsid();
    bool moved = write_in(setup->home, "cgroup.procs", "0");
    if (!moved) {
        warn("the janitor cannot leave the cgroup of rapl: %s", strerror(errno));
    }
    int rapl = (int)syscall(SYS_pidfd_open, setup->rapl, 0);
    int null = open("/dev/null", O_RDWR);
    /* Move out of the way first, so no dup2 below overwrites a descriptor that is still needed. */
    int pipe_read = fcntl(setup->pipe, F_DUPFD, 16);
    int parent = fcntl(setup->parent, F_DUPFD, 16);
    int ready = fcntl(setup->ready, F_DUPFD, 16);
    int watched = rapl < 0 ? -1 : fcntl(rapl, F_DUPFD, 16);
    int lock = fcntl(setup->lock, F_DUPFD, 16);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(pipe_read, 3) < 0 || dup2(parent, 4) < 0 ||
        dup2(ready, 5) < 0 || dup2(watched, 6) < 0 || dup2(lock, 7) < 0 ||
        close_range(8, ~0U, 0) != 0) {
        unlinkat(setup->parent, setup->name, AT_REMOVEDIR);
        _exit(1);
    }
    if (!moved || write(5, "r", 1) != 1) {
        unlinkat(4, setup->name, AT_REMOVEDIR);
        _exit(1);
    }
    close(5);
    bool expired = wait_for_end(3, setup->deadline_ns);

    int group = openat(4, setup->name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (group >= 0) {
        (void)!write_in(group, "cgroup.kill", "1");
        close(group);
    }
    if (expired) {
        warn("hard deadline exceeded; killing the run and rapl");
        syscall(SYS_pidfd_send_signal, 6, SIGKILL, NULL, 0);
    }
    for (int attempt = 0; attempt < 500; attempt++) {
        if (unlinkat(4, setup->name, AT_REMOVEDIR) == 0 || errno == ENOENT) {
            _exit(0);
        }
        pause_ms(10);
    }
    warn("cannot remove the cgroup %s: %s", setup->name, strerror(errno));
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

/* Fork the janitor with all signals blocked and wait until it has left the cgroup of rapl. */
static bool start_janitor(struct cgroup *cgroup, struct janitor *setup) {
    int ends[2], ready[2];
    if (pipe2(ends, O_CLOEXEC) != 0) {
        warn("pipe: %s", strerror(errno));
        return false;
    }
    if (pipe2(ready, O_CLOEXEC) != 0) {
        warn("pipe: %s", strerror(errno));
        close(ends[0]);
        close(ends[1]);
        return false;
    }
    setup->pipe = ends[0];
    setup->ready = ready[1];

    sigset_t all, old;
    sigfillset(&all);
    pid_t pid = -1;
    if (sigprocmask(SIG_SETMASK, &all, &old) == 0) {
        pid = fork();
        if (pid == 0) {
            close(ends[1]);
            close(ready[0]);
            janitor(setup);
        }
        if (sigprocmask(SIG_SETMASK, &old, NULL) != 0) {
            warn("cannot restore the signal mask");
        }
    }
    close(ends[0]);
    close(ready[1]);
    char byte;
    ssize_t got = -1;
    if (pid > 0) {
        do {
            got = read(ready[0], &byte, 1);
        } while (got < 0 && errno == EINTR);
    }
    close(ready[0]);
    if (got != 1) {
        warn("cannot start the janitor");
        close(ends[1]);
        if (pid > 0) {
            waitpid(pid, NULL, 0);
        }
        return false;
    }
    cgroup->janitor = pid;
    cgroup->janitor_pipe = ends[1];
    return true;
}

/* Fixed limits of every run, so a command cannot take down the machine. Not taken from arguments. */
static bool set_limits(int directory) {
    const char *memory = RAPL_MEMORY_MAX;
    const char *pids = RAPL_PIDS_MAX;
    if (test_setting("RAPL_TEST_MEMORY_MAX") != NULL) {
        memory = test_setting("RAPL_TEST_MEMORY_MAX");
    }
    if (test_setting("RAPL_TEST_PIDS_MAX") != NULL) {
        pids = test_setting("RAPL_TEST_PIDS_MAX");
    }
    if (!write_in(directory, "memory.max", memory) || !write_in(directory, "memory.swap.max", "0") ||
        !write_in(directory, "pids.max", pids)) {
        warn("cannot set the limits of the cgroup (memory and pids controllers, swap accounting): %s",
             strerror(errno));
        return false;
    }
    return true;
}

bool cgroup_create(struct cgroup *cgroup, int cpu, uint64_t timeout_ns, int lock) {
    const char *base = "/sys/fs/cgroup";
    if (test_setting("RAPL_TEST_CGROUP") != NULL) {
        base = test_setting("RAPL_TEST_CGROUP");
    }
    const char *home = base;
    if (test_setting("RAPL_TEST_JANITOR_CGROUP") != NULL) {
        home = test_setting("RAPL_TEST_JANITOR_CGROUP");
    }
    uint64_t grace_ms = JANITOR_GRACE_MS;
    if (test_setting("RAPL_TEST_JANITOR_GRACE_MS") != NULL &&
        !parse_u64(test_setting("RAPL_TEST_JANITOR_GRACE_MS"), &grace_ms)) {
        return false;
    }
    struct janitor setup = {.rapl = getpid(), .lock = lock};
    if (!monotonic_ns(&setup.deadline_ns)) {
        return false;
    }
    setup.deadline_ns += timeout_ns + grace_ms * 1000000u;

    setup.parent = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    setup.home = open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (setup.parent < 0 || setup.home < 0) {
        warn("cannot open %s: %s", base, strerror(errno));
        return false;
    }
    snprintf(setup.name, sizeof setup.name, "rapl-%ld", (long)setup.rapl);
    if (mkdirat(setup.parent, setup.name, 0755) != 0) {
        warn("cannot create a cgroup below %s: %s", base, strerror(errno));
        return false;
    }
    if (!start_janitor(cgroup, &setup)) {
        unlinkat(setup.parent, setup.name, AT_REMOVEDIR);
        return false;
    }
    close(setup.home);

    /* From here on the janitor removes the cgroup when rapl exits. */
    cgroup->directory = openat(setup.parent, setup.name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = cgroup->directory >= 0 && (cpu < 0 || restrict_to_cpu(setup.parent, cgroup->directory, cpu));
    close(setup.parent);
    if (!ok || !set_limits(cgroup->directory)) {
        return false;
    }
    cgroup->procs = open_in(cgroup->directory, "cgroup.procs", O_WRONLY);
    cgroup->kill = open_in(cgroup->directory, "cgroup.kill", O_WRONLY);
    cgroup->events = open_in(cgroup->directory, "cgroup.events", O_RDONLY);
    cgroup->memory_events = open_in(cgroup->directory, "memory.events", O_RDONLY);
    cgroup->pids_events = open_in(cgroup->directory, "pids.events", O_RDONLY);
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
    return cgroup->procs >= 0 && cgroup->kill >= 0 && cgroup->events >= 0 && cgroup->memory_events >= 0 &&
           cgroup->pids_events >= 0 && cgroup->cpu_stat >= 0;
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

static bool event_count(int fd, const char *key, uint64_t *count) {
    char text[512];
    return read_fd(fd, text, sizeof text) && find_value(text, key, count);
}

bool cgroup_within_limits(const struct cgroup *cgroup) {
    uint64_t memory, oom, pids;
    if (!event_count(cgroup->memory_events, "max", &memory) ||
        !event_count(cgroup->memory_events, "oom_kill", &oom) || !event_count(cgroup->pids_events, "max", &pids)) {
        warn("cannot read the events of the cgroup");
        return false;
    }
    if (memory != 0 || oom != 0) {
        warn("the command reached the memory limit of the run");
    }
    if (pids != 0) {
        warn("the command reached the process limit of the run");
    }
    return memory == 0 && oom == 0 && pids == 0;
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

#include "run.h"

#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/close_range.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define KILL_GRACE_NS 2000000000ull
#define SLOW_SAMPLE_EVERY 10

enum stage { STAGE_CGROUP, STAGE_AFFINITY, STAGE_FIND, STAGE_EXEC, STAGE_READY };

struct message {
    int stage;
    int error;
};

/* Search PATH without the shell fallback of execvp. Only absolute PATH entries are used. */
static bool find_command(const char *name, char *out, size_t size) {
    if (strchr(name, '/') != NULL) {
        return strlen(name) < size && (memcpy(out, name, strlen(name) + 1), true);
    }
    const char *path = getenv("PATH");
    int error = ENOENT;
    while (path != NULL && *path != '\0') {
        size_t length = strcspn(path, ":");
        struct stat info;
        if (path[0] == '/') {
            int used = snprintf(out, size, "%.*s/%s", (int)length, path, name);
            if (used > 0 && (size_t)used < size && stat(out, &info) == 0 && S_ISREG(info.st_mode)) {
                if (access(out, X_OK) == 0) {
                    return true;
                }
                error = EACCES;
            }
        }
        path += length;
        path += *path == ':';
    }
    errno = error;
    return false;
}

static _Noreturn void report(int fd, int stage, int error) {
    struct message message = {stage, error};
    (void)!write(fd, &message, sizeof message);
    _exit(error == ENOENT ? EXIT_NOT_FOUND : EXIT_NOT_EXECUTABLE);
}

static _Noreturn void child(const struct run_config *config, const struct cgroup *cgroup, int status, int go) {
    if (sigprocmask(SIG_SETMASK, &config->mask, NULL) != 0 || signal(SIGPIPE, SIG_DFL) == SIG_ERR ||
        write(cgroup->procs, "0", 1) != 1) {
        report(status, STAGE_CGROUP, errno);
    }
    if (config->cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET((size_t)config->cpu, &set);
        if (sched_setaffinity(0, sizeof set, &set) != 0) {
            report(status, STAGE_AFFINITY, errno);
        }
    }
    /* The command gets the standard streams only. */
    if (close_range(3, ~0U, CLOSE_RANGE_CLOEXEC) != 0) {
        report(status, STAGE_CGROUP, errno);
    }
    char path[PATH_MAX];
    if (!find_command(config->command[0], path, sizeof path)) {
        report(status, STAGE_FIND, errno);
    }
    struct message ready = {STAGE_READY, 0};
    char byte;
    if (write(status, &ready, sizeof ready) != (ssize_t)sizeof ready || read(go, &byte, 1) != 1) {
        _exit(EXIT_RAPL);
    }
    execv(path, config->command);
    report(status, STAGE_EXEC, errno);
}

struct sampler {
    const struct cgroup *cgroup;
    struct energy *energy;
    struct sensors *sensors;
    uint64_t previous;
    long double weighted;
    long double weight;
    uint64_t count;
};

/* read_energy is false after the end of the measured interval. */
static bool sample(struct sampler *sampler, bool read_energy) {
    uint64_t now, current;
    if (!read_u64_fd(sampler->cgroup->memory_current, &current) || !monotonic_ns(&now)) {
        warn("cannot sample the memory usage");
        return false;
    }
    uint64_t span = now > sampler->previous ? now - sampler->previous : 1;
    sampler->weighted += (long double)current * (long double)span;
    sampler->weight += (long double)span;
    sampler->previous = now;
    if (sampler->count++ % SLOW_SAMPLE_EVERY == 0) {
        return (!read_energy || energy_update(sampler->energy)) && sensors_sample(sampler->sensors);
    }
    return true;
}

static void explain(const struct message *message, const char *command) {
    static const char *const what[] = {"cannot join the cgroup", "cannot pin to the CPU", "cannot run", "cannot run"};
    warn("%s%s%s: %s", what[message->stage], message->stage >= STAGE_FIND ? " " : "",
         message->stage >= STAGE_FIND ? command : "", strerror(message->error));
}

static bool read_message(int fd, struct message *message, bool *closed) {
    ssize_t got;
    do {
        got = read(fd, message, sizeof *message);
    } while (got < 0 && errno == EINTR);
    *closed = got == 0;
    return got == 0 || (got == (ssize_t)sizeof *message && message->stage >= 0 && message->stage <= STAGE_READY);
}

/* Wait until the cgroup is empty, at most for the given time. */
static bool wait_empty(const struct cgroup *cgroup, int attempts, bool *populated) {
    for (int i = 0;; i++) {
        if (!cgroup_populated(cgroup, populated)) {
            return false;
        }
        if (!*populated || i >= attempts) {
            return true;
        }
        poll(NULL, 0, 1);
    }
}

static void stop_all(const struct cgroup *cgroup, pid_t pid) {
    bool populated;
    cgroup_kill(cgroup);
    /* Only signal the child while it is not reaped, so its id cannot belong to another process. */
    if (waitpid(pid, NULL, WNOHANG) == 0) {
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }
    wait_empty(cgroup, 2000, &populated);
}

static int measure(const struct run_config *config, struct sampler *sampler, const struct perf *perf,
                   pid_t pid, int pidfd, int signals, int status, int go, struct run_result *result) {
    const struct cgroup *cgroup = sampler->cgroup;
    struct message message;
    bool closed;
    uint64_t start, now, end;

    if (!read_message(status, &message, &closed) || closed) {
        warn("the child process failed before the start");
        return EXIT_RAPL;
    }
    if (message.stage != STAGE_READY) {
        explain(&message, config->command[0]);
        if (message.stage == STAGE_FIND) {
            return message.error == ENOENT ? EXIT_NOT_FOUND : EXIT_NOT_EXECUTABLE;
        }
        return EXIT_RAPL;
    }

    result->single = config->cpu >= 0;
    if (sched_getaffinity(pid, sizeof result->cpus, &result->cpus) != 0 ||
        clock_gettime(CLOCK_REALTIME, &result->started) != 0 || !perf_enable(perf) ||
        !energy_start(sampler->energy) || !monotonic_ns(&start) || write(go, "g", 1) != 1) {
        warn("cannot start the measurement");
        return EXIT_RAPL;
    }
    sampler->previous = start;

    int received = 0;
    uint64_t deadline = start + config->timeout_ns;
    uint64_t kill_at = 0;
    uint64_t next = start + config->interval_ns;
    struct pollfd fds[] = {{pidfd, POLLIN, 0}, {signals, POLLIN, 0}, {status, POLLIN, 0}};
    for (;;) {
        if (!monotonic_ns(&now)) {
            return EXIT_RAPL;
        }
        uint64_t wake = next < deadline ? next : deadline;
        int wait = wake > now ? (int)((wake - now + 999999) / 1000000) : 0;
        if (poll(fds, 3, wait) < 0 && errno != EINTR) {
            warn("poll: %s", strerror(errno));
            return EXIT_RAPL;
        }
        if (fds[0].revents != 0) {
            break;
        }
        if (fds[2].revents != 0) {
            if (!read_message(status, &message, &closed)) {
                return EXIT_RAPL;
            }
            if (!closed) {
                explain(&message, config->command[0]);
                return message.error == ENOENT ? EXIT_NOT_FOUND : EXIT_NOT_EXECUTABLE;
            }
            /* The command is loaded: take the first sample. */
            fds[2].fd = -1;
            if (!sample(sampler, true)) {
                return EXIT_RAPL;
            }
        }
        if (fds[1].revents != 0) {
            struct signalfd_siginfo info;
            if (read(signals, &info, sizeof info) == (ssize_t)sizeof info && received == 0) {
                received = (int)info.ssi_signo;
                kill(pid, received);
                kill_at = now + KILL_GRACE_NS;
                deadline = kill_at;
            }
        }
        if (!monotonic_ns(&now)) {
            return EXIT_RAPL;
        }
        if (now >= deadline) {
            if (received != 0 && now >= kill_at) {
                warn("interrupted by signal %d", received);
                return 128 + received;
            }
            warn("timeout");
            return EXIT_TIMEOUT;
        }
        if (now >= next) {
            if (fds[2].fd < 0 && !sample(sampler, true)) {
                return EXIT_RAPL;
            }
            next = now + config->interval_ns;
        }
    }

    if (!monotonic_ns(&end) || !energy_update(sampler->energy) || !perf_finish(perf, &result->cache_misses)) {
        return EXIT_RAPL;
    }
    int exit_status;
    pid_t waited;
    do {
        waited = waitpid(pid, &exit_status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited != pid) {
        warn("waitpid: %s", strerror(errno));
        return EXIT_RAPL;
    }
    if (received != 0) {
        warn("interrupted by signal %d", received);
        return 128 + received;
    }
    /* A very fast command can exit before the loop saw the exec. */
    if (fds[2].fd >= 0) {
        if (!read_message(status, &message, &closed)) {
            return EXIT_RAPL;
        }
        if (!closed) {
            explain(&message, config->command[0]);
            return message.error == ENOENT ? EXIT_NOT_FOUND : EXIT_NOT_EXECUTABLE;
        }
        if (!sample(sampler, false)) {
            return EXIT_RAPL;
        }
    }
    /* Also explains a command that was killed because of a limit. */
    bool within_limits = cgroup_within_limits(cgroup);
    if (WIFSIGNALED(exit_status)) {
        warn("the command was killed by signal %d", WTERMSIG(exit_status));
        return 128 + WTERMSIG(exit_status);
    }
    if (WEXITSTATUS(exit_status) != 0) {
        warn("the command failed with exit status %d", WEXITSTATUS(exit_status));
        return WEXITSTATUS(exit_status);
    }

    bool populated;
    if (!within_limits || !wait_empty(cgroup, 100, &populated)) {
        return EXIT_RAPL;
    }
    if (populated) {
        warn("the command left processes behind; they were killed and the measurement is invalid");
        return EXIT_RAPL;
    }
    if (!cgroup_cpu_usage_us(cgroup, &result->cpu_time_us) ||
        !read_u64_fd(cgroup->memory_peak, &result->memory_peak)) {
        warn("cannot read the results of the cgroup");
        return EXIT_RAPL;
    }
    result->duration_ns = end > start ? end - start : 1;
    result->memory_average = (uint64_t)(sampler->weighted / sampler->weight);
    result->samples = sampler->count;
    return 0;
}

void run_signals(sigset_t *set) {
    sigemptyset(set);
    sigaddset(set, SIGINT);
    sigaddset(set, SIGTERM);
    sigaddset(set, SIGHUP);
    sigaddset(set, SIGQUIT);
}

int run_measured(const struct run_config *config, const struct cgroup *cgroup, struct energy *energy,
                 struct sensors *sensors, const struct perf *perf, struct run_result *result) {
    /* The caller has blocked these signals; they are read from the descriptor. */
    sigset_t block;
    run_signals(&block);
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        warn("cannot prepare the signals: %s", strerror(errno));
        return EXIT_RAPL;
    }
    /* Do not even start the command if a signal arrived during the setup. */
    sigset_t pending;
    if (sigpending(&pending) != 0) {
        return EXIT_RAPL;
    }
    for (int number = 1; number < NSIG; number++) {
        if (sigismember(&block, number) == 1 && sigismember(&pending, number) == 1) {
            warn("interrupted by signal %d", number);
            return 128 + number;
        }
    }
    int status[2], go[2];
    if (pipe2(status, O_CLOEXEC) != 0) {
        warn("pipe: %s", strerror(errno));
        return EXIT_RAPL;
    }
    if (pipe2(go, O_CLOEXEC) != 0) {
        warn("pipe: %s", strerror(errno));
        close(status[0]);
        close(status[1]);
        return EXIT_RAPL;
    }
    int signals = signalfd(-1, &block, SFD_CLOEXEC);
    pid_t pid = signals < 0 ? -1 : fork();
    if (pid < 0) {
        warn("cannot start the process: %s", strerror(errno));
        if (signals >= 0) {
            close(signals);
        }
        close(status[0]);
        close(status[1]);
        close(go[0]);
        close(go[1]);
        return EXIT_RAPL;
    }
    if (pid == 0) {
        close(status[0]);
        close(go[1]);
        child(config, cgroup, status[1], go[0]);
    }
    close(status[1]);
    close(go[0]);

    struct sampler sampler = {.cgroup = cgroup, .energy = energy, .sensors = sensors};
    int code = EXIT_RAPL;
    int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (pidfd < 0) {
        warn("pidfd_open: %s", strerror(errno));
    } else {
        code = measure(config, &sampler, perf, pid, pidfd, signals, status[0], go[1], result);
        close(pidfd);
    }
    close(status[0]);
    close(go[1]);
    close(signals);
    /* Nothing of the command may survive, whatever happened. */
    bool populated = false;
    if (code != 0 || (cgroup_populated(cgroup, &populated) && populated)) {
        stop_all(cgroup, pid);
    }
    return code;
}

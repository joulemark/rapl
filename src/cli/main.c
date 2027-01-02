#include "cli.h"

#include "../output/output.h"
#include "../run/lock.h"
#include "../run/privileges.h"
#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Too large for the stack together. */
static struct energy energy;
static struct sensors sensors;
static struct perf perf;
static struct machine machine;

/* Opened only after the privileges are gone, so rapl never creates files as root. */
static bool write_result(const struct options *options, const struct run_result *result) {
    int fd = open(options->output, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    FILE *file = fd < 0 ? NULL : fdopen(fd, "w");
    if (file == NULL) {
        warn("cannot create %s: %s", options->output, strerror(errno));
        if (fd >= 0) {
            close(fd);
        }
        return false;
    }
    bool ok = output_write(file, &machine, &energy, &sensors, result, options->order);
    ok = fclose(file) == 0 && ok;
    if (!ok) {
        warn("cannot write the result");
        unlink(options->output);
    }
    return ok;
}

/* rapl samples on other cores, so the SMT sibling of the measured CPU stays idle. */
static bool keep_off_core(int cpu) {
    cpu_set_t mine, core;
    if (sched_getaffinity(0, sizeof mine, &mine) != 0 || !core_cpus(cpu, &core)) {
        return false;
    }
    if (!CPU_ISSET((size_t)cpu, &core)) {
        return false;
    }
    for (int at = 0; at < HW_MAX_CPUS; at++) {
        if (CPU_ISSET((size_t)at, &core)) {
            CPU_CLR((size_t)at, &mine);
        }
    }
    if (CPU_COUNT(&mine) == 0) {
        warn("no CPU left outside the measured core; rapl samples on it");
        return true;
    }
    return sched_setaffinity(0, sizeof mine, &mine) == 0;
}

static int measure(const struct options *options, const struct identity *identity) {
    struct cgroup cgroup;
    struct run_result result = {0};
    struct stat info;
    int cpu = options->run.cpu;

    if (cpu >= 0) {
        cpu_set_t online;
        if (!online_cpus(&online)) {
            return EXIT_RAPL;
        }
        if (!CPU_ISSET((size_t)cpu, &online)) {
            warn("CPU %d is not online", cpu);
            return EXIT_RAPL;
        }
    }
    /* Everything that needs root is opened first. */
    if (!energy_open(&energy) || !machine_read(&machine) || !sensors_open(&sensors, cpu)) {
        return EXIT_RAPL;
    }
    /* From here on a signal must not end rapl before the run cgroup is cleaned up. */
    struct run_config config = options->run;
    sigset_t block;
    run_signals(&block);
    if (sigprocmask(SIG_BLOCK, &block, &config.mask) != 0) {
        warn("cannot block the signals: %s", strerror(errno));
        return EXIT_RAPL;
    }
    if (test_setting("RAPL_TEST_INTERRUPT_SETUP") != NULL) {
        raise(SIGTERM);
    }
    int lock = run_lock();
    if (lock < 0 || !cgroup_create(&cgroup, cpu, config.timeout_ns, lock)) {
        return EXIT_RAPL;
    }
    if (!perf_open(&perf, cgroup.directory) || !privileges_drop(identity)) {
        return EXIT_RAPL; /* the janitor removes the cgroup */
    }
    if (lstat(options->output, &info) == 0 || errno != ENOENT) {
        warn("%s exists already or cannot be checked", options->output);
        return EXIT_RAPL;
    }
    if (cpu >= 0 && !keep_off_core(cpu)) {
        warn("cannot keep rapl off the measured core");
        return EXIT_RAPL;
    }
    int code = run_measured(&config, &cgroup, &energy, &sensors, &perf, &result);
    if (!cgroup_destroy(&cgroup) && code == 0) {
        warn("cannot remove the cgroup");
        code = EXIT_RAPL;
    }
    if (code == 0 && !write_result(options, &result)) {
        code = EXIT_RAPL;
    }
    return code;
}

int main(int argc, char **argv) {
    struct options options;
    struct identity identity;

    /* Descriptors 0-2 must exist, so that no counter gets one of these numbers. */
    for (int fd = 0; fd <= 2; fd++) {
        if (fcntl(fd, F_GETFD) < 0 && open("/dev/null", O_RDWR) != fd) {
            return EXIT_RAPL;
        }
    }
    /* An ignored SIGCHLD would lose the exit status. */
    if (signal(SIGCHLD, SIG_DFL) == SIG_ERR) {
        return EXIT_RAPL;
    }
    switch (cli_parse(argc, argv, &options)) {
    case CLI_EXIT_OK:
        return fflush(stdout) == 0 ? 0 : EXIT_RAPL;
    case CLI_EXIT_USAGE:
        return EXIT_RAPL;
    case CLI_MEASURE:
        break;
    }
    if (!identity_resolve(&identity)) {
        return EXIT_RAPL;
    }
    return measure(&options, &identity);
}

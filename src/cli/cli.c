#include "cli.h"

#include "../util/util.h"

#include <sched.h>
#include <stdio.h>
#include <string.h>

static const char usage[] =
    "Usage: rapl --output FILE --order N --cores single|multi [--cpu N]\n"
    "            [--timeout SECONDS] [--interval-ms N] -- COMMAND [ARGUMENT...]\n"
    "\n"
    "Measure energy, CPU time, memory and cache misses of one run of COMMAND.\n"
    "\n"
    "  --output FILE      new file for the JSON result; never overwritten\n"
    "  --order N          position of this run in the randomized order (1 or more)\n"
    "  --cores MODE       single: pin all processes of COMMAND to one logical CPU\n"
    "                     multi: no restriction\n"
    "  --cpu N            the logical CPU for --cores single\n"
    "  --timeout SECONDS  kill the command after this time (1-86400, default 3600)\n"
    "  --interval-ms N    memory sampling interval (1-1000, default 10)\n"
    "  --version, --help\n"
    "\n"
    "Exit status: that of COMMAND; 124 timeout, 125 rapl failed, 126 not executable,\n"
    "127 not found, 128+N signal N. A result is written only for status 0.\n";

static bool number(const char *text, uint64_t lowest, uint64_t highest, uint64_t *value) {
    return strchr(text, '\n') == NULL && parse_u64(text, value) && *value >= lowest && *value <= highest;
}

enum cli_action cli_parse(int argc, char **argv, struct options *options) {
    const char *output = NULL, *order = NULL, *cores = NULL, *cpu = NULL, *timeout = NULL, *interval = NULL;
    struct {
        const char *name;
        const char **value;
    } const known[] = {{"--output", &output}, {"--order", &order},     {"--cores", &cores},
                       {"--cpu", &cpu},       {"--timeout", &timeout}, {"--interval-ms", &interval}};
    int at = 1;
    for (; at < argc && strcmp(argv[at], "--") != 0; at++) {
        if (strcmp(argv[at], "--help") == 0) {
            fputs(usage, stdout);
            return CLI_EXIT_OK;
        }
        if (strcmp(argv[at], "--version") == 0) {
            puts("rapl " RAPL_VERSION);
            return CLI_EXIT_OK;
        }
        size_t i = 0;
        while (i < sizeof known / sizeof known[0] && strcmp(argv[at], known[i].name) != 0) {
            i++;
        }
        if (i == sizeof known / sizeof known[0] || *known[i].value != NULL || at + 1 >= argc) {
            warn("unknown, repeated or incomplete option: %s (see --help)", argv[at]);
            return CLI_EXIT_USAGE;
        }
        *known[i].value = argv[++at];
    }
    if (at + 1 >= argc || output == NULL || order == NULL || cores == NULL || output[0] == '\0') {
        warn("--output, --order, --cores and '-- COMMAND' are required (see --help)");
        return CLI_EXIT_USAGE;
    }

    uint64_t value;
    *options = (struct options){.output = output, .run = {.command = argv + at + 1, .cpu = -1}};
    if (!number(order, 1, INT64_MAX, &options->order)) {
        warn("invalid --order");
        return CLI_EXIT_USAGE;
    }
    if (strcmp(cores, "single") == 0) {
        if (cpu == NULL || !number(cpu, 0, CPU_SETSIZE - 1, &value)) {
            warn("--cores single requires a valid --cpu");
            return CLI_EXIT_USAGE;
        }
        options->run.cpu = (int)value;
    } else if (strcmp(cores, "multi") != 0 || cpu != NULL) {
        warn("--cores must be single or multi; --cpu is only for single");
        return CLI_EXIT_USAGE;
    }
    value = 3600;
    if (timeout != NULL && !number(timeout, 1, 86400, &value)) {
        warn("invalid --timeout");
        return CLI_EXIT_USAGE;
    }
    options->run.timeout_ns = value * 1000000000u;
    value = 10;
    if (interval != NULL && !number(interval, 1, 1000, &value)) {
        warn("invalid --interval-ms");
        return CLI_EXIT_USAGE;
    }
    options->run.interval_ns = value * 1000000u;
    return CLI_MEASURE;
}

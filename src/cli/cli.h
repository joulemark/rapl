#ifndef RAPL_CLI_H
#define RAPL_CLI_H

#include "../run/run.h"

struct options {
    struct run_config run;
    const char *output;
    uint64_t order;
};

enum cli_action { CLI_MEASURE, CLI_EXIT_OK, CLI_EXIT_USAGE };

enum cli_action cli_parse(int argc, char **argv, struct options *options);

#endif

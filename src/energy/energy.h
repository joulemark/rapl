#ifndef RAPL_ENERGY_H
#define RAPL_ENERGY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ENERGY_MAX_DOMAINS 16
#define ENERGY_NAME_SIZE 33

/* Longest pause between two readings before a second wraparound could go unnoticed. */
#define ENERGY_MAX_GAP_NS (60ull * 1000000000ull)

struct energy_domain {
    char name[ENERGY_NAME_SIZE];
    int fd;
    uint64_t range; /* max_energy_range_uj */
    uint64_t last;
    uint64_t total;
};

struct energy {
    struct energy_domain domains[ENERGY_MAX_DOMAINS];
    size_t count;
    uint64_t last_ns;
};

/* Discover the domains and open their counters. Needs root on real hardware. */
bool energy_open(struct energy *energy);
bool energy_start(struct energy *energy);
/* Add the consumption since the previous reading. Call often enough to see every wraparound. */
bool energy_update(struct energy *energy);

/* Add one reading to the total; false for impossible values. */
bool energy_add(struct energy_domain *domain, uint64_t current);

#endif

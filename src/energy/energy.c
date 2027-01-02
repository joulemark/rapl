#include "energy.h"

#include "../util/util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool energy_add(struct energy_domain *domain, uint64_t current) {
    if (current > domain->range || domain->last > domain->range) {
        return false;
    }
    uint64_t delta = current >= domain->last ? current - domain->last : domain->range - domain->last + current;
    if (domain->total > UINT64_MAX - delta) {
        return false;
    }
    domain->total += delta;
    domain->last = current;
    return true;
}

static bool valid_name(const char *name) {
    size_t length = strlen(name);
    if (length == 0 || length >= ENERGY_NAME_SIZE) {
        return false;
    }
    return strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-") == length;
}

static bool open_domain(struct energy *energy, const char *zone) {
    char path[PATH_MAX];
    char text[64];
    if (energy->count == ENERGY_MAX_DOMAINS) {
        warn("too many RAPL domains");
        return false;
    }
    struct energy_domain *domain = &energy->domains[energy->count];

    if (!kernel_path(path, sizeof path, "/sys/class/powercap/%s/name", zone) ||
        !read_file(path, text, sizeof text)) {
        warn("cannot read the name of %s: %s", zone, strerror(errno));
        return false;
    }
    text[strcspn(text, "\n")] = '\0';
    if (!valid_name(text)) {
        warn("unexpected domain name in %s", zone);
        return false;
    }
    for (size_t i = 0; i < energy->count; i++) {
        if (strcmp(energy->domains[i].name, text) == 0) {
            warn("domain name %s is not unique; multiple packages are not supported", text);
            return false;
        }
    }
    memcpy(domain->name, text, strlen(text) + 1);

    if (!kernel_path(path, sizeof path, "/sys/class/powercap/%s/max_energy_range_uj", zone) ||
        !read_file(path, text, sizeof text) || !parse_u64(text, &domain->range) || domain->range == 0) {
        warn("cannot read the counter range of %s", zone);
        return false;
    }
    if (!kernel_path(path, sizeof path, "/sys/class/powercap/%s/energy_uj", zone)) {
        return false;
    }
    domain->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (domain->fd < 0) {
        warn("cannot open %s: %s%s", path, strerror(errno),
             errno == EACCES ? " (energy counters are readable by root only; run rapl with sudo)" : "");
        return false;
    }
    energy->count++;
    return true;
}

static int by_name(const void *left, const void *right) {
    return strcmp(left, right);
}

bool energy_open(struct energy *energy) {
    char path[PATH_MAX];
    char zones[ENERGY_MAX_DOMAINS][64];
    size_t found = 0;
    energy->count = 0;

    if (!kernel_path(path, sizeof path, "/sys/class/powercap")) {
        return false;
    }
    DIR *directory = opendir(path);
    if (directory == NULL) {
        warn("cannot open %s: %s", path, strerror(errno));
        return false;
    }
    for (struct dirent *entry; (entry = readdir(directory)) != NULL;) {
        /* Only the MSR based zones; intel-rapl-mmio would count the same energy twice. */
        if (strncmp(entry->d_name, "intel-rapl:", 11) != 0) {
            continue;
        }
        if (found == ENERGY_MAX_DOMAINS || strlen(entry->d_name) >= sizeof zones[0]) {
            warn("unexpected powercap zones");
            closedir(directory);
            return false;
        }
        memcpy(zones[found++], entry->d_name, strlen(entry->d_name) + 1);
    }
    closedir(directory);
    qsort(zones, found, sizeof zones[0], by_name);

    for (size_t i = 0; i < found; i++) {
        if (!open_domain(energy, zones[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < energy->count; i++) {
        if (strcmp(energy->domains[i].name, "package-0") == 0) {
            return true;
        }
    }
    warn("no RAPL package-0 domain found; is the intel_rapl driver loaded?");
    return false;
}

bool energy_start(struct energy *energy) {
    for (size_t i = 0; i < energy->count; i++) {
        struct energy_domain *domain = &energy->domains[i];
        if (!read_u64_fd(domain->fd, &domain->last) || domain->last > domain->range) {
            warn("cannot read the energy of %s", domain->name);
            return false;
        }
        domain->total = 0;
    }
    return monotonic_ns(&energy->last_ns);
}

bool energy_update(struct energy *energy) {
    uint64_t now;
    for (size_t i = 0; i < energy->count; i++) {
        struct energy_domain *domain = &energy->domains[i];
        uint64_t current;
        if (!read_u64_fd(domain->fd, &current) || !energy_add(domain, current)) {
            warn("cannot read the energy of %s", domain->name);
            return false;
        }
    }
    if (!monotonic_ns(&now)) {
        return false;
    }
    if (now - energy->last_ns > ENERGY_MAX_GAP_NS) {
        warn("energy readings were too far apart; a counter wraparound may be lost");
        return false;
    }
    energy->last_ns = now;
    return true;
}

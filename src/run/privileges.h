#ifndef RAPL_PRIVILEGES_H
#define RAPL_PRIVILEGES_H

#include <stdbool.h>
#include <sys/types.h>

struct identity {
    uid_t uid;
    gid_t gid;
    bool change; /* started as root, so the ids must be switched */
};

/*
 * Who the command runs as. Root (sudo) switches to SUDO_UID and SUDO_GID; otherwise all ids must
 * already be equal. Setuid installations and running the command as root are refused.
 */
bool identity_resolve(struct identity *identity);

/* Give up all privileges for good and verify that they cannot be regained. */
bool privileges_drop(const struct identity *identity);

#endif

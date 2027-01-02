#include "privileges.h"

#include "../util/util.h"

#include <errno.h>
#include <grp.h>
#include <linux/capability.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

static bool sudo_id(const char *name, uint64_t *value) {
    const char *text = getenv(name);
    if (text == NULL || strchr(text, '\n') != NULL || !parse_u64(text, value) || *value == 0 ||
        *value >= UINT32_MAX) {
        warn("%s must name an unprivileged id; run rapl with sudo from an unprivileged user", name);
        return false;
    }
    return true;
}

bool identity_resolve(struct identity *identity) {
    /* Set by the kernel for set-user-ID, set-group-ID, and file capability executables. */
    if (getauxval(AT_SECURE) != 0) {
        warn("setuid, setgid, and file capability installations are not supported; use sudo");
        return false;
    }
    uid_t real, effective, saved;
    gid_t real_group, effective_group, saved_group;
    if (getresuid(&real, &effective, &saved) != 0 || getresgid(&real_group, &effective_group, &saved_group) != 0) {
        warn("cannot read the process ids: %s", strerror(errno));
        return false;
    }
    if (real == 0 && effective == 0 && saved == 0) {
        uint64_t uid, gid;
        if (!sudo_id("SUDO_UID", &uid) || !sudo_id("SUDO_GID", &gid)) {
            return false;
        }
        *identity = (struct identity){(uid_t)uid, (gid_t)gid, true};
        return true;
    }
    if (real == 0 || effective == 0 || saved == 0 || real != effective || real != saved ||
        real_group != effective_group || real_group != saved_group) {
        warn("setuid and setgid installations are not supported; use sudo");
        return false;
    }
    *identity = (struct identity){real, real_group, false};
    return true;
}

/* The measured command must not inherit the HOME of root. */
static bool user_environment(uid_t uid) {
    FILE *file = fopen("/etc/passwd", "re");
    if (file == NULL) {
        warn("cannot open /etc/passwd: %s", strerror(errno));
        return false;
    }
    bool ok = false;
    for (struct passwd *entry; (entry = fgetpwent(file)) != NULL;) {
        if (entry->pw_uid == uid) {
            ok = setenv("HOME", entry->pw_dir, 1) == 0 && setenv("USER", entry->pw_name, 1) == 0 &&
                 setenv("LOGNAME", entry->pw_name, 1) == 0;
            break;
        }
    }
    fclose(file);
    if (!ok) {
        warn("no local account for uid %lu", (unsigned long)uid);
    }
    return ok;
}

static bool clear_capabilities(void) {
    struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
    struct __user_cap_data_struct data[_LINUX_CAPABILITY_U32S_3];
    memset(data, 0, sizeof data);
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0L, 0L, 0L) != 0 ||
        syscall(SYS_capset, &header, data) != 0 || syscall(SYS_capget, &header, data) != 0) {
        return false;
    }
    for (int i = 0; i < _LINUX_CAPABILITY_U32S_3; i++) {
        if (data[i].effective != 0 || data[i].permitted != 0 || data[i].inheritable != 0) {
            return false;
        }
    }
    return true;
}

static bool verify(const struct identity *identity) {
    uid_t real, effective, saved;
    gid_t real_group, effective_group, saved_group;
    if (getresuid(&real, &effective, &saved) != 0 || getresgid(&real_group, &effective_group, &saved_group) != 0) {
        return false;
    }
    if (real != identity->uid || effective != identity->uid || saved != identity->uid ||
        real_group != identity->gid || effective_group != identity->gid || saved_group != identity->gid) {
        return false;
    }
    if (identity->change && getgroups(0, NULL) != 0) {
        return false;
    }
    /* None of these may succeed anymore. */
    return setuid(0) != 0 && seteuid(0) != 0 && setgid(0) != 0 && setegid(0) != 0;
}

bool privileges_drop(const struct identity *identity) {
    if (identity->change) {
        if (!user_environment(identity->uid)) {
            return false;
        }
        if (setgroups(0, NULL) != 0 || setresgid(identity->gid, identity->gid, identity->gid) != 0 ||
            setresuid(identity->uid, identity->uid, identity->uid) != 0) {
            warn("cannot drop the privileges: %s", strerror(errno));
            return false;
        }
    }
    /*
     * no_new_privs: execve grants nothing anymore (set-user-ID, set-group-ID, file capabilities).
     * It does not stop the command from asking an already privileged service to act for it.
     * Not dumpable: other processes of this user cannot trace rapl or open its descriptors
     * through /proc.
     */
    if (!clear_capabilities() || prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) != 0 ||
        prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) != 0 || !verify(identity)) {
        warn("cannot drop the privileges completely");
        return false;
    }
    return true;
}

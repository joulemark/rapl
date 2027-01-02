#include "lock.h"

#include "../util/util.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

int run_lock(void) {
    const char *path = "/run/rapl.lock";
    if (test_setting("RAPL_TEST_LOCK") != NULL) {
        path = test_setting("RAPL_TEST_LOCK");
    }
    int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        warn("cannot open the lock file %s: %s", path, strerror(errno));
        return -1;
    }
    struct stat info;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 077) != 0) {
        warn("%s is not a private file of this user", path);
    } else if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        warn("%s", errno == EWOULDBLOCK ? "another run is active" : strerror(errno));
    } else {
        return fd;
    }
    close(fd);
    return -1;
}

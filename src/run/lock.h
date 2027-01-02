#ifndef RAPL_LOCK_H
#define RAPL_LOCK_H

/*
 * Allow one active run: runs in parallel would measure each other. Returns the descriptor that
 * holds the lock until every process that has it is gone, or -1 with a message. The lock file
 * belongs to root, so no one else can hold the lock.
 */
int run_lock(void);

#endif

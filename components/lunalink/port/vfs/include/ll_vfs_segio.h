#ifndef LL_VFS_SEGIO_H
#define LL_VFS_SEGIO_H

#include "lunalink/ll_dq.h"

/*
 * Segment storage for the durable outbox on top of POSIX files in one directory: seg00000001.lbq, ...
 * Used on ESP-IDF with a LittleFS partition mounted into the VFS, and on the host (tests, demo_host).
 */
typedef struct {
    char dir[96];
} ll_vfs_segio_t;

/** Creates the directory if needed. `v` must outlive the returned interface. Returns an interface whose list fails if the directory is unusable. */
ll_seg_io_t ll_vfs_segio_init(ll_vfs_segio_t *v, const char *dir);

#endif

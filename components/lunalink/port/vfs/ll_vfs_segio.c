#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ll_vfs_segio.h"

#define PREFIX "seg"
#define SUFFIX ".lbq"

static void seg_path(const ll_vfs_segio_t *v, uint32_t id, char *out, size_t cap)
{
    snprintf(out, cap, "%s/" PREFIX "%08u" SUFFIX, v->dir, (unsigned)id);
}

static bool vfs_list(void *ctx, uint32_t *ids, size_t cap, size_t *count)
{
    const ll_vfs_segio_t *v = ctx;
    DIR *d = opendir(v->dir);
    if (!d) return false;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        unsigned id;
        char tail[8];
        if (sscanf(e->d_name, PREFIX "%8u%7s", &id, tail) != 2 || strcmp(tail, SUFFIX) != 0) continue;
        if (n < cap) {
            size_t i = n++;   /* insertion sort keeps the ids ascending */
            while (i > 0 && ids[i - 1] > id) { ids[i] = ids[i - 1]; i--; }
            ids[i] = id;
        } else {
            n++;
        }
    }
    closedir(d);
    *count = n;
    return true;
}

static uint32_t vfs_size(void *ctx, uint32_t id)
{
    char path[160];
    struct stat st;
    seg_path(ctx, id, path, sizeof path);
    return stat(path, &st) == 0 && st.st_size > 0 ? (uint32_t)st.st_size : 0;
}

static int vfs_read(void *ctx, uint32_t id, uint32_t offset, uint8_t *buf, size_t len)
{
    char path[160];
    seg_path(ctx, id, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int got = -1;
    if (fseek(f, (long)offset, SEEK_SET) == 0) {
        size_t n = fread(buf, 1, len, f);
        got = ferror(f) ? -1 : (int)n;
    }
    fclose(f);
    return got;
}

static bool vfs_append(void *ctx, uint32_t id, const uint8_t *data, size_t len)
{
    char path[160];
    seg_path(ctx, id, path, sizeof path);
    FILE *f = fopen(path, "ab");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    return fclose(f) == 0 && ok;
}

static bool vfs_remove(void *ctx, uint32_t id)
{
    char path[160];
    seg_path(ctx, id, path, sizeof path);
    return remove(path) == 0 || errno == ENOENT;
}

ll_seg_io_t ll_vfs_segio_init(ll_vfs_segio_t *v, const char *dir)
{
    snprintf(v->dir, sizeof v->dir, "%s", dir);
    mkdir(v->dir, 0775);   /* exists already after the first boot */
    return (ll_seg_io_t){vfs_list, vfs_size, vfs_read, vfs_append, vfs_remove, v};
}

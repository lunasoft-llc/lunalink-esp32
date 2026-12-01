#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include "ll_host_port.h"

/* File-backed stores standing in for NVS. Files are rewritten atomically via rename. */

#define CMD_SLOTS 16

static char s_seq_path[256];
static char s_cmd_path[256];

static bool write_atomic(const char *path, const char *text)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0;
    ok = (fclose(f) == 0) && ok;
    return ok && rename(tmp, path) == 0;
}

static bool seq_load(void *ctx, uint64_t *hwm)
{
    (void)ctx;
    FILE *f = fopen(s_seq_path, "r");
    if (!f) return false;
    unsigned long long v = 0;
    bool ok = fscanf(f, "%llu", &v) == 1;
    fclose(f);
    *hwm = v;
    return ok;
}

static bool seq_save(void *ctx, uint64_t hwm)
{
    (void)ctx;
    char text[32];
    snprintf(text, sizeof text, "%llu\n", (unsigned long long)hwm);
    return write_atomic(s_seq_path, text);
}

ll_seq_store_t ll_host_seq_store(const char *path)
{
    snprintf(s_seq_path, sizeof s_seq_path, "%s", path);
    return (ll_seq_store_t){seq_load, seq_save, NULL};
}

typedef struct { char id[40]; unsigned status; } cmd_t;

static int cmd_read(cmd_t *out)
{
    FILE *f = fopen(s_cmd_path, "r");
    if (!f) return 0;
    int n = 0;
    while (n < CMD_SLOTS && fscanf(f, "%39s %u", out[n].id, &out[n].status) == 2) n++;
    fclose(f);
    return n;
}

static bool cmd_find(void *ctx, const char *id, uint8_t *status)
{
    (void)ctx;
    cmd_t cmds[CMD_SLOTS];
    int n = cmd_read(cmds);
    for (int i = 0; i < n; i++)
        if (strcmp(cmds[i].id, id) == 0) { *status = (uint8_t)cmds[i].status; return true; }
    return false;
}

/* Keeps the 16 most recent commands; the oldest entry is evicted. */
static bool cmd_put(void *ctx, const char *id, uint8_t status)
{
    (void)ctx;
    cmd_t cmds[CMD_SLOTS];
    int n = cmd_read(cmds), found = -1;
    for (int i = 0; i < n; i++) if (strcmp(cmds[i].id, id) == 0) found = i;
    if (found < 0) {
        if (n == CMD_SLOTS) { memmove(cmds, cmds + 1, sizeof(cmd_t) * (CMD_SLOTS - 1)); n--; }
        found = n++;
        snprintf(cmds[found].id, sizeof cmds[found].id, "%s", id);
    }
    cmds[found].status = status;
    char text[CMD_SLOTS * 48] = "";
    for (int i = 0; i < n; i++) {
        char line[48];
        snprintf(line, sizeof line, "%s %u\n", cmds[i].id, cmds[i].status);
        strcat(text, line);
    }
    return write_atomic(s_cmd_path, text);
}

ll_cmd_store_t ll_host_cmd_store(const char *path)
{
    snprintf(s_cmd_path, sizeof s_cmd_path, "%s", path);
    return (ll_cmd_store_t){cmd_find, cmd_put, NULL};
}

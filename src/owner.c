// SPDX-License-Identifier: AGPL-3.0-or-later
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "owner.h"
#include "tg_backpack_contract.h"

static int g_lock = -1;

int owner_flock(int fd, int ms) {
    for (int waited = 0; flock(fd, LOCK_EX | LOCK_NB); waited += 20) {
        if ((errno != EWOULDBLOCK && errno != EINTR) || waited >= ms) return -1;
        usleep(20000);
    }
    return 0;
}

int owner_take(const char *run, int ms) {
    char p[256];
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_LOCK_FILE, run);
    if (g_lock < 0) g_lock = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (g_lock < 0) return -1;
    if (owner_flock(g_lock, ms) == 0) return 0;
    owner_give();
    return OWNER_HELD;
}

size_t owner_boot_id(char *out, size_t n) {
    const int fd = open(TG_BACKPACK_RADIO_BOOT_ID, O_RDONLY | O_CLOEXEC);
    const ssize_t k = fd < 0 ? -1 : read(fd, out, n - 1);
    if (fd >= 0) close(fd);
    out[k > 0 ? k : 0] = 0;
    return strlen(out);
}

int owner_mark(int changed) {
    char id[64];
    if (g_lock < 0 || ftruncate(g_lock, 0)) return -1;
    if (!changed) return 0;
    const size_t n = owner_boot_id(id, sizeof id);
    return n && pwrite(g_lock, id, n, 0) == (ssize_t)n ? 0 : -1;
}

int owner_marked(void) {
    char id[64], text[64];
    if (g_lock < 0) return 0;
    const ssize_t k = pread(g_lock, text, sizeof text - 1, 0);
    text[k > 0 ? k : 0] = 0;
    return owner_boot_id(id, sizeof id) && !strcmp(text, id);
}

static void record_path(const char *run, char *p, size_t n) { snprintf(p, n, "%s/" TG_BACKPACK_RADIO_RESTORE_FILE, run); }

int owner_record_save(const char *run, const owner_record_t *r) {
    char p[256], tmp[264], id[64], text[160];
    if (!owner_boot_id(id, sizeof id)) return -1;
    id[strcspn(id, "\n")] = 0;
    int n = snprintf(text, sizeof text, "boot=%s\nstock=%d\n", id, r->stock ? 1 : 0);
    if (r->has_mac)
        snprintf(text + n, sizeof text - (size_t)n, "mac=%02x%02x%02x%02x%02x%02x\n", r->mac[0], r->mac[1], r->mac[2], r->mac[3],
                 r->mac[4], r->mac[5]);
    record_path(run, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const size_t len = strlen(text);
    const int ok = write(fd, text, len) == (ssize_t)len && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp, p)) { unlink(tmp); return -1; }
    return 0;
}

int owner_record_load(const char *run, owner_record_t *r) {
    char p[256], text[200], id[64];
    memset(r, 0, sizeof *r);
    r->stock = 1;                               /* not known: DJI's driver goes back, which harms nothing */
    record_path(run, p, sizeof p);
    const int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t k = read(fd, text, sizeof text - 1);
    close(fd);
    text[k > 0 ? k : 0] = 0;
    owner_boot_id(id, sizeof id);
    const char *b = strstr(text, "boot="), *s = strstr(text, "stock="), *m = strstr(text, "mac=");
    const size_t idn = strcspn(id, "\n");
    if (!b || !*id || strncmp(b + 5, id, idn) || b[5 + idn] != '\n') return -1;     /* another boot's */
    if (s) r->stock = s[6] == '1';
    if (m) {
        unsigned v[6];
        if (sscanf(m + 4, "%2x%2x%2x%2x%2x%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) {
            for (int i = 0; i < 6; i++) r->mac[i] = (uint8_t)v[i];
            r->has_mac = 1;
        }
    }
    return 0;
}

void owner_record_drop(const char *run) {
    char p[256];
    record_path(run, p, sizeof p);
    unlink(p);
}

owner_left_t owner_left(int free_now, int network_coming, int own_address) {
    if (free_now) return LEFT_ALL;
    return network_coming && !own_address ? LEFT_INTERFACE : LEFT_WAIT;
}

void owner_give(void) {
    if (g_lock >= 0) close(g_lock);
    g_lock = -1;
}

#ifndef __NR_pidfd_open
#define __NR_pidfd_open 434             /* the same on every architecture; Linux 5.3, the goggles run 5.4 */
#endif

int owner_watch(pid_t pid) { return (int)syscall(__NR_pidfd_open, pid, 0); }     /* close-on-exec by itself */

int owner_ended(int pidfd, int ms) {
    struct pollfd p = { pidfd, POLLIN, 0 };
    return poll(&p, 1, ms) > 0;
}

/* The process has one of the names, once an execve it is inside of is done: the kernel keeps the open of its environ
 * waiting until then (cred_guard_mutex), and no longer */
static int is_one(const char *pid, const char *const *names) {
    char path[64], name[32] = { 0 };
    snprintf(path, sizeof path, "/proc/%.20s/environ", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof path, "/proc/%.20s/comm", pid);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const ssize_t k = read(fd, name, sizeof name - 1);
    close(fd);
    name[k > 0 ? k : 0] = 0;
    name[strcspn(name, "\n")] = 0;
    for (; *names; names++) if (!strcmp(name, *names)) return 1;
    return 0;
}

/* From the last of /proc's, which lists them by number: one just started is among them, and is found in 2 ms where all
 * of them take 20. It has the radio in 80 */
int owner_process(const char *const *names) {
    struct dirent **all = NULL;
    int found = 0, n = scandir("/proc", &all, NULL, NULL);
    while (n > 0) {
        n--;
        if (!found && isdigit((unsigned char)all[n]->d_name[0])) found = is_one(all[n]->d_name, names);
        free(all[n]);
    }
    free(all);
    return found;
}

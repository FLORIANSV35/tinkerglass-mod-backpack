// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "remember.h"
#include "tg_backpack_contract.h"

/* A rename or an unlink is on the flash once its directory is */
static int settle(const char *dir) {
    const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    const int rc = fsync(fd);
    close(fd);
    return rc;
}

static int store(const char *dir, const char *name, const char *text) {
    char path[256], tmp[280];
    const size_t n = strlen(text);
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    const int ok = write(fd, text, n) == (ssize_t)n && fsync(fd) == 0;
    close(fd);
    if (!ok || rename(tmp, path)) { unlink(tmp); return -1; }
    return settle(dir);
}

/* 1 on, 0 off, -1 never switched; one that cannot be read is off */
static int last_state(const char *data) {
    char path[256], text[8];
    snprintf(path, sizeof path, "%s/" TG_BACKPACK_LAST_STATE_FILE, data);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? -1 : 0;
    const ssize_t k = read(fd, text, sizeof text - 1);
    close(fd);
    text[k > 0 ? k : 0] = 0;
    return !strcmp(text, "on\n");
}

int last_state_on(const char *data, const char *old) {
    const int now = last_state(data);
    return now < 0 ? old && !strcmp(old, "1") : now;
}

int last_state_save(const char *data, int on) { return store(data, TG_BACKPACK_LAST_STATE_FILE, on ? "on\n" : "off\n"); }

int starting_marked(const char *data) {
    char path[256];
    snprintf(path, sizeof path, "%s/" TG_BACKPACK_STARTING_FILE, data);
    return access(path, F_OK) == 0;
}

int starting_mark(const char *data, int on) {
    char path[256];
    if (on) return starting_marked(data) ? 0 : store(data, TG_BACKPACK_STARTING_FILE, "starting\n");
    snprintf(path, sizeof path, "%s/" TG_BACKPACK_STARTING_FILE, data);
    if (unlink(path)) return errno == ENOENT ? 0 : -1;
    return settle(data);
}

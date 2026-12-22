// SPDX-License-Identifier: AGPL-3.0-or-later
/* backpack toggle|up|down|autostart|recenter. Up, it stays: its pid is in the state file (the menu's switch follows it), and it
 * listens to the radio's backpack over the goggles' Wi-Fi until it is stopped or the session ends, sending it the
 * head's movement while the radio's HT switch is on (ht.c). recenter: straight ahead is where the head looks now. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "config.h"
#include "owner.h"
#include "radio.h"
#include "tg_status.h"

/* A run that lives and is not about to end: one sent SIGKILL a moment ago still names itself in the state file */
#define DYING_MS 300
static int up_already(void) {
    const pid_t pid = running();
    if (!pid) return 0;
    const int fd = owner_watch(pid);
    const int ended = running() != pid || (fd >= 0 && owner_ended(fd, DYING_MS));
    if (fd >= 0) close(fd);
    return !ended;
}

/* 0 once a run is up: its state file is written, and Home says how it goes from there. 1: it could not start */
static int up(void) {
    int told[2];                        /* the run's word that it is up; closed without one, it is not */
    if (up_already()) return 0;
    mkdir(g_run, 0755);
    if (pipe2(told, O_CLOEXEC)) { perror("backpack: pipe"); return 1; }
    const pid_t pid = fork();
    if (pid < 0) { perror("backpack: fork"); return 1; }
    if (pid) {
        char c;
        close(told[1]);
        ssize_t k;
        while ((k = read(told[0], &c, 1)) < 0 && errno == EINTR) {}
        if (k == 1) return 0;
        fprintf(stderr, "backpack: could not start in %s\n", g_run);
        return 1;
    }
    close(told[0]);
    setsid();
    const int null = open("/dev/null", O_RDWR);
    if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); if (null > 2) close(null); }
    const pid_t worker = fork();
    if (worker > 0) { close(told[1]); keep(worker); }   /* never returns; without a keeper (fork failed) `down` still gives back */
    signal(SIGPIPE, SIG_IGN);           /* whoever asked may be gone */
    char self[80];
    /* another one came up meanwhile: up all the same. One just killed lets go in a moment. Held until the end */
    if (run_lock(1000) < 0) _exit(running() && write(told[1], "", 1) == 1 ? 0 : 1);
    unlink(g_log);
    signal(SIGUSR1, SIG_IGN);           /* a Recenter before run() handles it must not end us */
    tg_status_self(self, sizeof self);
    if (tg_status_store(g_state, self)) _exit(1);
    if (write(told[1], "", 1) != 1) { /* nobody waits for it any more */ }
    close(told[1]);
    run();
    unlink(g_status);
    unlink(g_state);
    _exit(0);
}

static int down(void) {
    const pid_t pid = running();
    if (pid) {
        const int fd = owner_watch(pid);
        if (running() == pid) kill(pid, SIGTERM);
        if (fd >= 0) owner_ended(fd, 10000);            /* it unloads the driver */
        if (running() == pid) {
            kill(pid, SIGKILL);
            if (fd >= 0) owner_ended(fd, 2000);
            clean_up();
        }
        if (fd >= 0) close(fd);
    }
    radio_recover(g_run, 0);    /* what a run killed before giving the radio back left of it; nothing otherwise */
    unlink(g_status);
    unlink(g_state);
    return 0;
}

/* Switched off by hand: not started again by itself before the next power-on. run/ is on flash and outlives a power
 * cycle, so the mark holds the boot's id. The SIGTERM of a UI reload leaves no mark, so the mod comes back after it */
static void off_path(char *out, size_t n) { snprintf(out, n, "%s/switched-off", g_run); }

static void off_mark(int off) {
    char path[224], id[64];
    off_path(path, sizeof path);
    if (!off) { unlink(path); return; }
    if (!owner_boot_id(id, sizeof id)) return;
    mkdir(g_run, 0755);
    if (tg_status_store(path, id)) fprintf(stderr, "backpack: cannot write %s\n", path);
}

static int off_marked(void) {
    char path[224], id[64], was[64];
    off_path(path, sizeof path);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const ssize_t k = read(fd, was, sizeof was - 1);
    close(fd);
    was[k > 0 ? k : 0] = 0;
    return owner_boot_id(id, sizeof id) && !strcmp(id, was);
}

/* A start as any other: whatever the last run or another Wi-Fi left is up()'s, the run's and its keeper's business */
static int autostart(void) {
    char v[8];
    config_get(g_config, "start_at_power_on", "0", v, sizeof v);     /* config_on's default is on; this one's is off */
    return strcmp(v, "1") || off_marked() ? 0 : up();
}

static int toggle(void) {
    const int off = running() != 0;
    off_mark(off);
    return off ? down() : up();
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "";
    app_paths();
    if (!strcmp(cmd, "up")) return up();
    if (!strcmp(cmd, "down")) return down();
    if (!strcmp(cmd, "toggle")) return toggle();
    if (!strcmp(cmd, "autostart")) return autostart();
    if (!strcmp(cmd, "recenter")) {
        const pid_t pid = running();
        if (!pid) { fprintf(stderr, "backpack: not running\n"); return 1; }
        return kill(pid, SIGUSR1) ? 1 : 0;
    }
    if (!strcmp(cmd, "phy")) return radio_phy(stdout);
    fprintf(stderr, "usage: backpack up|down|toggle|autostart|recenter|phy\n");
    return 2;
}

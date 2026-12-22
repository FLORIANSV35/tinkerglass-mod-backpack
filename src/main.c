// SPDX-License-Identifier: AGPL-3.0-or-later
/* backpack toggle|up|down|autostart|recenter. Up, it stays: its pid is in the state file (the menu's switch follows
 * it), and it listens to the radio's backpack over the goggles' Wi-Fi until it is stopped or the session ends, sending
 * it the head's movement while the radio's HT switch is on (ht.c). recenter: straight ahead is where the head looks
 * now. */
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
#include "remember.h"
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

/* The last start never came to listen: one that takes the goggles down must not do so at every power-on. Home says so
 * until the next start or `down`; without a pid, as nobody runs who could stand for it */
static void not_again(void) {
    mkdir(g_run, 0755);
    say("not started: the last start failed. Switch the mod on to try again");
    tg_status_store(g_status, "tone=amber\nvalue=Not started\ndetail=Last start failed, switch it on\n");
}

/* At power-on, and after a reload of the UI: as the pilot left it. A start as any other: whatever the last run or
 * another Wi-Fi left is up()'s, the run's and its keeper's business */
static int autostart(void) {
    char old[8];
    config_get(g_config, LAST_STATE_WAS, "", old, sizeof old);
    if (!last_state_on(g_data, old) || up_already()) return 0;
    if (starting_marked(g_data)) { not_again(); return 0; }
    const int rc = up();
    if (rc && !running()) starting_mark(g_data, 1);
    return rc;
}

/* The pilot's hand, the only one that changes what is remembered: `up` and `down`, a signal, a crash do not */
static int toggle(void) {
    const int off = up_already();           /* as `up` sees it: a run that is just dying is not on */
    if (last_state_save(g_data, !off)) fprintf(stderr, "backpack: cannot write in %s\n", g_data);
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

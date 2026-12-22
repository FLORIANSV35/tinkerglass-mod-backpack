// SPDX-License-Identifier: AGPL-3.0-or-later
/* Who has the radio, on this mod's side: the lock a run holds while it has it, the mark that says the driver is the
 * copy, and what giving it back needs. A network mod may wait for the lock and read the mark; the published one does
 * not, and what this mod does about that is in netmod.h */
#ifndef BACKPACK_OWNER_H
#define BACKPACK_OWNER_H
#include <stdint.h>
#include <sys/types.h>

/* An exclusive flock on fd, waiting at most ms for it. 0, or -1 */
int owner_flock(int fd, int ms);

/* run: this mod's run directory. 0 the lock is ours, OWNER_HELD another process still has it after ms, -1 there is no
 * lock to take (the directory is gone) */
#define OWNER_HELD (-2)
int owner_take(const char *run, int ms);
void owner_give(void);
/* While the lock is held: that the driver is (1) or no longer is (0) our copy. It stays in the lock file, so the
 * network mod refuses a radio that a crash or a failed restore left changed; a reboot makes the mark stale */
int owner_mark(int changed);            /* -1: not written */
/* This power-on's id, one line without its end; 0 when it cannot be read */
size_t owner_boot_id(char *out, size_t n);

/* While the lock is held: the mark is this boot's, so the driver loaded now is the copy an earlier run left */
int owner_marked(void);

/* What giving the radio back needs, kept beside the lock since that boot, from before the first change until after the
 * last: whether DJI's driver was loaded before the copy, and the interface's address before the UID. Not in the lock
 * file, whose text is the network mod's to read */
typedef struct { int stock, has_mac; uint8_t mac[6]; } owner_record_t;
int owner_record_save(const char *run, const owner_record_t *r);
/* 0 and r, -1 none from this boot (r: stock 1, no address) */
int owner_record_load(const char *run, owner_record_t *r);
void owner_record_drop(const char *run);

/* What can be given back now of a radio that a run left changed (the mark is this boot's), while the lock is held.
 * free_now: no other Wi-Fi has it, nor can start meanwhile. network_coming: the network mod's link is starting and
 * its daemons do not run yet. own_address: the interface has its address back */
typedef enum {
    LEFT_WAIT,          /* another Wi-Fi runs on the copy: nothing, until it stops */
    LEFT_INTERFACE,     /* the interface only, before the network mod starts its daemons on it with the UID */
    LEFT_ALL            /* the interface and the driver */
} owner_left_t;
owner_left_t owner_left(int free_now, int network_coming, int own_address);

/* A process with one of these names (NULL ends them) lives. One that is just becoming it is waited for: the file it
 * runs is opened, which inotify tells, before the process has the name */
int owner_process(const char *const *names);

/* Waits at most ms for the process to end: 1 it has (its locks are free then), 0 it lives. A process that was just
 * sent SIGKILL still counts as alive, so whoever reads its pid somewhere asks this. The caller checks that the pid is
 * still the process it means after opening: pidfd, from owner_watch, does not follow a reused pid */
int owner_watch(pid_t pid);             /* a pidfd, readable once it has ended; -1: no such process, or no pidfd */
int owner_ended(int pidfd, int ms);
#endif

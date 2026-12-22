// SPDX-License-Identifier: AGPL-3.0-or-later
/* Sharing the radio with the network mod. This mod holds a lock while it has the radio and gives it back once that
 * mod's link starts; the network mod publishes its state before it waits for the lock, so one always sees the other
 * (mods/network/src/wifi.c). */
#ifndef BACKPACK_OWNER_H
#define BACKPACK_OWNER_H
#include <stdint.h>

/* run: this mod's run directory. 0 the lock is ours, -1 */
int owner_take(const char *run);
void owner_give(void);
/* While the lock is held: that the driver is (1) or no longer is (0) our copy. It stays in the lock file, so the
 * network mod refuses a radio that a crash or a failed restore left changed; a reboot makes the mark stale */
int owner_mark(int changed);            /* -1: not written */
/* While the lock is held: the mark is this boot's, so the driver loaded now is the copy an earlier run left */
int owner_marked(void);

/* What giving the radio back needs, kept beside the lock since that boot: whether DJI's driver was loaded before the
 * copy, and the interface's address before the UID. Not in the lock file, whose text is the network mod's to read */
typedef struct { int stock, has_mac; uint8_t mac[6]; } owner_record_t;
int owner_record_save(const char *run, const owner_record_t *r);
/* 0 and r, -1 none from this boot (r: stock 1, no address) */
int owner_record_load(const char *run, owner_record_t *r);
void owner_record_drop(const char *run);

/* The network mod's link is up, starting or stopping */
int owner_network(const char *run);
#endif

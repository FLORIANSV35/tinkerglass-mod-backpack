// SPDX-License-Identifier: AGPL-3.0-or-later
/* Everything this mod knows about the insides of the Network mod, and nothing else in the mod knows any of it.
 *
 * Source: tinkerglass-mod-network 0.3.2 (https://github.com/tinkerglass-org/tinkerglass-mod-network,
 * AGPL-3.0-or-later, as this mod). No code is copied; what is relied on:
 *  - its state file, run/network/network.state, whose pid= and start= name the living holder of the link (its README,
 *    "State file"), published before its `up` touches the radio;
 *  - its state lock, that path and ".lock", an flock its `up` and `down` wait for before they decide what the state
 *    means (the same section; lock_take in src/net_cli.c).
 *
 * Neither is a promise to other mods, so each has a fallback should a later Network change it:
 *  - no state file, or elsewhere: hostapd and wpa_supplicant say that a Wi-Fi runs (radio.c looks for them always, as
 *    it must for DJI's own); a Network that starts is then seen a moment later;
 *  - a state file that names no holder this mod can read: it counts as a link while a process named "network" lives;
 *  - a state file that cannot be opened: it counts as a link;
 *  - another lock, or none: holding this one stops nobody, and a start at the same moment is met by the guard alone;
 *  - the lock held for longer than the wait: the radio is Network's. The kernel drops an flock with its holder, so a
 *    lock that stays held has a living owner.
 *
 * That a Network starts is noticed as it happens (inotify, radio.c). That it has stopped is not yet: the run asks again
 * every retry_ms and the keeper too, and either takes the radio only after quiet_ms with nobody holding it
 * (contract.json). Asking is slower, never wrong: both look again under the locks before they change anything. The
 * events for it exist and are the next step: the end of the process that holds the link, hostapd or wpa_supplicant (a
 * pidfd, as owner_watch), and Network's state file going away (inotify). quiet_ms is another matter: DJI's Wi-Fi does
 * not say whether it is off or about to start again. */
#ifndef BACKPACK_NETMOD_H
#define BACKPACK_NETMOD_H
#include <stddef.h>

/* run: this mod's run directory, beside which Network's is */

/* Where Network publishes its state, for watching; it may not exist (Network not installed, or never started) */
void netmod_dir(const char *run, char *out, size_t n);
/* Network's link is up, starting or stopping */
int netmod_active(const char *run);
/* Hold Network's state lock, waiting up to ms, while the radio changes hands: a Network started meanwhile waits, then
 * finds the radio settled. 0 held, or nothing to hold (no Network); -1 Network is in the middle of its own up or down */
int netmod_hold(const char *run, int ms);
void netmod_release(void);
#endif

// SPDX-License-Identifier: AGPL-3.0-or-later
/* What outlives a power-off, in the mod's data directory. Written so that it is on the flash when the call returns: a
 * start that takes the goggles down must find its mark there afterwards */
#ifndef BACKPACK_REMEMBER_H
#define BACKPACK_REMEMBER_H

/* Whether the pilot last switched the mod on. old: the value of the setting that said so before (LAST_STATE_WAS; NULL
 * or "" when it was never set), which counts until the mod is first switched */
#define LAST_STATE_WAS "start_at_power_on"
int last_state_on(const char *data, const char *old);
/* By a switching by hand only, before it is done: nothing that merely ends a run changes it. 0, -1 not written */
int last_state_save(const char *data, int on);

/* The mark of a start under way: there from before a run changes anything until it listens, or is found to have
 * nothing to do but wait (no bind phrase, another Wi-Fi), or is stopped. One found later is of a start that failed,
 * crashed or took the goggles down */
int starting_marked(const char *data);
int starting_mark(const char *data, int on);        /* 0, or -1 not written; nothing is written when it is so already */
#endif

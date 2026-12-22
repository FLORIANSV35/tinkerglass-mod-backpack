// SPDX-License-Identifier: AGPL-3.0-or-later
/* The time the mod goes by, apart so that a test on a PC can bring its own */
#ifndef BACKPACK_CLOCK_H
#define BACKPACK_CLOCK_H

long long now_ms(void);         /* CLOCK_MONOTONIC */
void nap_ms(int ms);            /* a signal ends it */
#endif

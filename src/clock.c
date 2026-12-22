// SPDX-License-Identifier: AGPL-3.0-or-later
#include <time.h>
#include <unistd.h>

#include "clock.h"

long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

void nap_ms(int ms) { usleep(1000u * (unsigned)ms); }

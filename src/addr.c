#include "addr.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "tg_backpack_contract.h"

static void ask_anew(addr_t *a, long long now) {
    a->probes = 0;
    a->next = now < a->until ? a->until : now;     /* what still comes answers the one before */
}

void addr_start(addr_t *a, int broadcast, long long now) {
    memset(a, 0, sizeof *a);
    a->broadcast = broadcast ? 1 : 0;
    ask_anew(a, now);
}

int addr_probe(addr_t *a, long long now, int *bc) {
    if (a->probing && now >= a->until) {        /* nobody answered */
        a->probing = 0;
        if (a->probes >= TG_BACKPACK_ADDR_PROBES) { a->confirmed = 0; a->next = a->heard ? LLONG_MAX : now + TG_BACKPACK_ADDR_SLOW_MS; }
    }
    if (a->probing || now < a->next) return 0;
    a->probing = 1;
    /* twice to the UID, then once to everyone: a radio that takes both must not be sent to everyone for one lost frame */
    a->probe_bc = a->probes++ % 3 == 2;
    a->until = now + TG_BACKPACK_ADDR_WAIT_MS;
    a->next = now + TG_BACKPACK_ADDR_PROBE_MS;
    *bc = a->probe_bc;
    return 1;
}

int addr_heard(addr_t *a, long long now) {
    a->heard = 1;
    if (!a->probing || now >= a->until) return 0;      /* not an answer to an ask */
    const int changed = !a->confirmed || a->broadcast != a->probe_bc;
    a->broadcast = a->probe_bc;
    a->confirmed = 1;
    a->probing = 0;
    a->next = LLONG_MAX;
    return changed;
}

void addr_kick(addr_t *a, long long now) { ask_anew(a, now); }

int addr_load(const char *path, const uint8_t uid[6]) {
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    char hex[13], way[16], want[13];
    const int got = fscanf(f, "%12s %15s", hex, way);
    fclose(f);
    snprintf(want, sizeof want, "%02x%02x%02x%02x%02x%02x", uid[0], uid[1], uid[2], uid[3], uid[4], uid[5]);
    if (got != 2 || strcmp(hex, want)) return -1;
    if (!strcmp(way, "broadcast")) return 1;
    if (!strcmp(way, "unicast")) return 0;
    return -1;
}

int addr_save(const char *path, const uint8_t uid[6], int broadcast) {
    char tmp[300];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    const int w = fprintf(f, "%02x%02x%02x%02x%02x%02x %s\n", uid[0], uid[1], uid[2], uid[3], uid[4], uid[5],
                          broadcast ? "broadcast" : "unicast");
    if (fclose(f) || w < 0 || rename(tmp, path)) { remove(tmp); return -1; }
    return 0;
}

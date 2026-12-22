#include "addr.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "tg_backpack_contract.h"

void addr_start(addr_t *a, int broadcast, long long now) {
    memset(a, 0, sizeof *a);
    a->broadcast = broadcast ? 1 : 0;
    a->next = now;
}

int addr_probe(addr_t *a, long long now, int *bc) {
    if (a->probing && now >= a->until) {        /* nobody answered */
        a->probing = 0;
        a->probes++;
        if (a->confirmed && !a->broadcast) a->confirmed = 0;     /* the UID stopped answering: look again */
        if (!a->confirmed) a->broadcast = !a->probe_bc;          /* the other way next */
        /* as a VRx, which asks once a second for its first seconds and then waits for the radio: here until its HT
         * switch goes on (addr_kick), when it holds a state to answer with */
        a->next = a->confirmed ? now + TG_BACKPACK_ADDR_RECHECK_MS
                  : a->probes < TG_BACKPACK_ADDR_PROBES ? now + TG_BACKPACK_ADDR_PROBE_MS : LLONG_MAX;
    }
    if (a->probing || now < a->next) return 0;
    a->probing = 1;
    a->probe_bc = a->confirmed ? 0 : a->broadcast;      /* a recheck tries the standard way */
    a->until = now + TG_BACKPACK_ADDR_WAIT_MS;
    *bc = a->probe_bc;
    return 1;
}

int addr_heard(addr_t *a, long long now) {
    if (!a->probing || now >= a->until) return 0;      /* not an answer to an ask */
    const int changed = !a->confirmed || a->broadcast != a->probe_bc;
    a->broadcast = a->probe_bc;
    a->confirmed = 1;
    a->probing = 0;
    a->probes = 0;
    a->next = now + TG_BACKPACK_ADDR_RECHECK_MS;
    return changed;
}

void addr_kick(addr_t *a, long long now) {
    if (a->confirmed || a->probing) return;
    a->probes = 0;
    a->next = now;
}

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

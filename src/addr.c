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
        /* the way in use stopped answering (several asks in a row: one frame may be lost): look again. An unanswered
         * recheck to the UID while frames go to everyone changes nothing */
        if (a->confirmed && a->probe_bc == a->broadcast && ++a->misses >= TG_BACKPACK_ADDR_MISSES) a->confirmed = 0;
        if (!a->confirmed) { a->broadcast = !a->probe_bc; a->misses = 0; }   /* the other way next */
        /* as a VRx, which asks once a second for its first seconds and then waits for the radio: here until its HT
         * switch goes on (addr_kick), when it holds a state to answer with */
        a->next = a->confirmed ? now + TG_BACKPACK_ADDR_REFRESH_MS
                  : a->probes < TG_BACKPACK_ADDR_PROBES ? now + TG_BACKPACK_ADDR_PROBE_MS : LLONG_MAX;
    }
    if (a->probing || now < a->next) return 0;
    a->probing = 1;
    /* confirmed: an ask the way in use every refresh_ms (its answer is the radio's HT state again, should a change
     * have been lost), and every recheck_ms one to the UID, the standard way */
    const int recheck = a->confirmed && a->broadcast && now >= a->recheck;
    if (recheck) a->recheck = now + TG_BACKPACK_ADDR_RECHECK_MS;
    a->probe_bc = recheck ? 0 : a->broadcast;
    a->until = now + TG_BACKPACK_ADDR_WAIT_MS;
    *bc = a->probe_bc;
    return 1;
}

int addr_heard(addr_t *a, long long now) {
    if (!a->probing || now >= a->until) return 0;      /* not an answer to an ask */
    const int changed = !a->confirmed || a->broadcast != a->probe_bc;
    if (changed) a->recheck = now + TG_BACKPACK_ADDR_RECHECK_MS;
    a->broadcast = a->probe_bc;
    a->confirmed = 1;
    a->probing = 0;
    a->probes = a->misses = 0;
    a->next = now + TG_BACKPACK_ADDR_REFRESH_MS;
    return changed;
}

int addr_answering(const addr_t *a, long long now) { return a->probing && now < a->until; }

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

// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "app.h"
#include "clock.h"
#include "radio.h"
#include "tg_backpack_contract.h"

/* tgd kills what is left of a session 3 s after its SIGTERM: a stopped keeper has this long for a last try */
#define KEEPER_LAST_MS 2000

/* The run's parent, the one that sees to it that the radio is given back whatever becomes of the run. It ends with
 * the run when that left nothing, and otherwise once the driver is DJI's again. A run that was killed
 * or crashed leaves the UID as the interface's address and the copy of the driver loaded: given back at once, before
 * another Wi-Fi comes up on them. A run switched off while another Wi-Fi was on leaves it the copy: given back once
 * that Wi-Fi has stopped. A run started meanwhile takes the radio as it is, and has a keeper of its own. It holds no
 * lock while it waits. SIGTERM is for the end of the session: the run gets its own. A keeper killed too leaves the
 * mark (owner.h), and the next `up` or `down` goes on from there */
void keep(pid_t worker) {
    prctl(PR_SET_NAME, "backpack-keeper");
    stop_on_signals();
    int st = 0, rc = RADIO_BUSY, waited = 0;
    while (waitpid(worker, &st, 0) < 0 && errno == EINTR) {}
    const int killed = WIFSIGNALED(st);
    if (killed) {                           /* before the radio, which takes seconds */
        say("the run was killed (signal %d)", WTERMSIG(st));
        const int lock = run_lock(0);
        if (lock >= 0) { clean_up(); close(lock); }     /* else the files are a new run's already */
    }
    for (long long end = 0; !running() && (rc = radio_recover(g_run, !g_stop)) == RADIO_BUSY; waited = 1) {
        if (g_stop && !end) end = now_ms() + KEEPER_LAST_MS;
        if (end && now_ms() >= end) break;
        nap_ms(end ? 100 : TG_BACKPACK_RADIO_RETRY_MS);      /* a signal ends it */
    }
    if (rc == -1) say("could not give the Wi-Fi back");
    else if (rc == 0 && (killed || waited)) say("the Wi-Fi is given back");
    _exit(0);
}

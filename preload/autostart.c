// SPDX-License-Identifier: AGPL-3.0-or-later
/* The mod as the pilot left it: in dji_glasses, once the UI runs, asks core.menu to run the mod's hidden "autostart"
 * entry, which starts as a tap's does, if the mod was last switched on. The program decides the rest (a last start that
 * failed: src/main.c). Last switched off, nothing of this runs. Nothing here can fail the start: without the UI's call,
 * a thread or a request the mod just stays off.
 *
 * The UI runs when it calls a function posted to it (core.display's ui_post): no waiting for it, and no wait after it.
 * What the program needs beyond the UI it waits for itself (the head's movement, a Wi-Fi in use). An early start is
 * also the safer one: tinkerglass pauses its own start at power-on after a few that never became healthy, and a start
 * that takes the goggles down counts only until then. */
#include <pthread.h>
#include <string.h>

#include "tg.h"
#include "tg_request.h"
#include "../src/remember.h"

TG_MOD("backpack");

#define ENTRY "backpack.2"      /* its place in mod.json's menu, from 0 (test/backpack.test.ts) */

static const tg_host *H;

static void *ask(void *arg) {
    (void)arg;
    char path[TG_REQUEST_PATH];
    static const char line[] = ENTRY "\n";
    if (tg_request_put(TG_PATH_RUN "/" TG_FILE_LAUNCH, "backpack", line, sizeof line - 1, path, sizeof path))
        TG_LOG(H, TG_WARN, "start at power-on: cannot ask the menu");
    else TG_LOG(H, TG_INFO, "start at power-on: asked the menu");
    return NULL;
}

/* On the UI's thread, which must not wait for the flash */
static void ui_runs(void *arg) {
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, ask, arg)) TG_LOG(H, TG_WARN, "start at power-on: no thread");
    pthread_attr_destroy(&a);
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    char data[200], old[8] = "";
    if (H->path(TG_PATH_KIND_DATA, NULL, data, sizeof data) <= 0) return 0;
    if (H->cfg_get(NULL, LAST_STATE_WAS, old, sizeof old) <= 0) *old = 0;
    if (!last_state_on(data, old)) return 0;
    const tg_display_api *display = H->service_get(TG_SERVICE_DISPLAY, 2);      /* 2: ui_post */
    if (!display || display->ui_post(ui_runs, NULL)) TG_LOG(H, TG_WARN, "start at power-on: the UI cannot be asked");
    return 0;
}

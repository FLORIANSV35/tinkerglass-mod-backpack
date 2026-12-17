// SPDX-License-Identifier: AGPL-3.0-or-later
/* Start at power-on: in dji_glasses, once the UI draws, asks core.menu to run the mod's hidden "autostart" entry,
 * which starts as a tap's does. The program reads the rest (switched off by hand since power-on: src/main.c).
 * Nothing here can fail the start: without a thread or a request the mod just stays off. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tg.h"
#include "tg_request.h"

TG_MOD("backpack");

#define ENTRY "backpack.2"      /* its place in mod.json's menu, from 0 */
#define DRAW_WAIT_S 60
#define SETTLE_S 5

static const tg_host *H;
static const tg_display_api *g_display;

static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; g_display && i < DRAW_WAIT_S && !g_display->frames(); i++) sleep(1);
    sleep(SETTLE_S);
    char v[8] = "", path[TG_REQUEST_PATH];
    if (H->cfg_get(NULL, "start_at_power_on", v, sizeof v) <= 0 || strcmp(v, "1")) return NULL;
    static const char line[] = ENTRY "\n";
    if (tg_request_put(TG_PATH_RUN "/" TG_FILE_LAUNCH, "backpack", line, sizeof line - 1, path, sizeof path))
        TG_LOG(H, TG_WARN, "start at power-on: cannot ask the menu");
    else TG_LOG(H, TG_INFO, "start at power-on: asked the menu");
    return NULL;
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *host) {
    H = host;
    g_display = H->service_get(TG_SERVICE_DISPLAY, 1);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, worker, NULL)) TG_LOG(H, TG_WARN, "start at power-on: no thread");
    pthread_attr_destroy(&a);
    return 0;
}

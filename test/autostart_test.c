// SPDX-License-Identifier: AGPL-3.0-or-later
/* preload/autostart.c on a PC: what it asks of the menu, and when. The loader's host and core.display are pretended;
 * the request is a real file in a temporary directory. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdlib.h>

#include "tg_contract.h"
#undef TG_PATH_RUN
#define TG_PATH_RUN "run"               /* the test runs in its own directory */

/* the thread it starts, run at once: what is left to it is then checked without waiting */
#include <pthread.h>
static int threads, no_thread;
static int at_once(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    (void)t; (void)a;
    if (no_thread) return 11;
    threads++;
    fn(arg);
    return 0;
}
#define pthread_create at_once
#include "../preload/autostart.c"
#undef pthread_create
#include "../src/remember.c"

static int failed;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s (line %d)\n", what, __LINE__); failed = 1; } } while (0)

static const char *setting;             /* the one of earlier builds; NULL: never set */
static int version, full, warned;
static void (*posted)(void *);

static int cfg_get(const char *mod, const char *key, char *out, int n) {
    CHECK(!mod && !strcmp(key, "start_at_power_on"), "the setting of earlier builds");
    return setting ? snprintf(out, (size_t)n, "%s", setting) : -1;
}
static int no_path;
static int path(int kind, const char *mod, char *out, int n) {
    CHECK(kind == TG_PATH_KIND_DATA && !mod, "its own data directory");
    return no_path ? -1 : snprintf(out, (size_t)n, "data");
}
static int ui_post(void (*fn)(void *), void *arg) { (void)arg; if (full) return -1; posted = fn; return 0; }
static const tg_display_api display = { .ui_post = ui_post };
static const void *service_get(const char *name, int v) { return !strcmp(name, TG_SERVICE_DISPLAY) && version >= v ? &display : NULL; }
static void logged(char level, const char *mod, const char *fmt, ...) { (void)mod; (void)fmt; if (level == TG_WARN) warned++; }

/* the requests there are, taken as the menu does; the last one's text */
static char text[64];
static int requests(void) {
    char paths[TG_REQUEST_MAX][TG_REQUEST_PATH];
    const int n = tg_request_list(TG_PATH_RUN "/" TG_FILE_LAUNCH, paths, TG_REQUEST_MAX);
    for (int i = 0; i < n; i++) if (tg_request_take(paths[i], text, sizeof text) <= 0) return -1;
    return n;
}

/* left: how the mod was left, "on" or "off", NULL never switched */
static int start(const char *left, const char *value, int display_version, int queue_full) {
    static tg_host host;
    host.cfg_get = cfg_get;
    host.path = path;
    host.service_get = service_get;
    host.log = logged;
    host.mod_id = "backpack";
    unlink("data/" TG_BACKPACK_LAST_STATE_FILE);
    if (left) CHECK(last_state_save("data", !strcmp(left, "on")) == 0, "kept");
    setting = value; version = display_version; full = queue_full;
    posted = NULL; threads = warned = 0;
    return tg_mod_init(&host);
}

int main(int argc, char **argv) {
    if (argc < 2 || chdir(argv[1]) || mkdir("run", 0755) || mkdir("run/menu", 0755)) return 2;
    CHECK(start("off", NULL, 3, 0) == 0 && !posted && !warned, "left off: nothing of it runs");
    CHECK(start(NULL, NULL, 3, 0) == 0 && !posted && !warned, "never switched: as well");
    CHECK(start(NULL, "0", 3, 0) == 0 && !posted, "never switched since an earlier build with its setting off: as well");
    CHECK(start(NULL, "1", 3, 0) == 0 && posted, "with its setting on: asked");
    CHECK(start("off", "1", 3, 0) == 0 && !posted, "that setting no longer counts once the mod was switched");
    no_path = 1;
    CHECK(start("on", NULL, 3, 0) == 0 && !posted, "no data directory: nothing");
    no_path = 0;
    CHECK(start("on", "0", 3, 0) == 0 && posted && !threads && requests() == 0, "left on: nothing is asked before the UI runs");
    if (posted) posted(NULL);
    CHECK(threads == 1 && requests() == 1 && !strcmp(text, ENTRY "\n"), "then the menu is asked, once, off the UI's thread");
    CHECK(start("on", NULL, 1, 0) == 0 && !posted && warned == 1, "a display without ui_post: the start goes on, the mod stays off");
    CHECK(start("on", NULL, 3, 1) == 0 && !posted && warned == 1, "a full queue: as well");
    no_thread = 1;
    start("on", NULL, 3, 0);
    if (posted) posted(NULL);
    CHECK(warned == 1 && requests() == 0, "no thread: as well");
    return failed;
}

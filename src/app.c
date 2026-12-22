// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "osd.h"
#include "owner.h"
#include "radio.h"
#include "tg_backpack_contract.h"
#include "tg_contract.h"
#include "tg_status.h"

char g_run[160], g_data[160], g_config[192], g_state[224], g_status[224], g_log[224];
volatile sig_atomic_t g_stop;

void app_paths(void) {
    const char *run = getenv("TG_RUN_DIR"), *cfg = getenv("TG_CONFIG_FILE"), *data = getenv("TG_DATA_DIR");
    snprintf(g_run, sizeof g_run, "%s", run && *run ? run : TG_PATH_RUN "/backpack");
    snprintf(g_data, sizeof g_data, "%s", data && *data ? data : TG_PATH_DATA "/backpack");
    if (cfg && *cfg) snprintf(g_config, sizeof g_config, "%s", cfg);
    else snprintf(g_config, sizeof g_config, "%s/backpack.conf", TG_PATH_CONFIG);
    snprintf(g_state, sizeof g_state, "%s/" TG_BACKPACK_STATE_FILE, g_run);
    snprintf(g_status, sizeof g_status, "%s/" TG_HOME_STATUS, g_run);
    snprintf(g_log, sizeof g_log, "%s/" TG_BACKPACK_LOG_FILE, g_run);
}

void say(const char *fmt, ...) {
    char line[256];
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    int n = (int)strftime(line, sizeof line, "%H:%M:%S ", &tm);
    va_list a;
    va_start(a, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, a);
    va_end(a);
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    struct stat st;
    const int big = stat(g_log, &st) == 0 && st.st_size > TG_BACKPACK_LOG_MAX_BYTES;
    const int fd = open(g_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | (big ? O_TRUNC : 0), 0644);
    if (fd >= 0) { if (write(fd, line, (size_t)n) != n) { /* the log is all there is */ } close(fd); }
}

/* Home's row and card. Written only when it changes: run/ is on flash */
void status(const char *tone, const char *value, const char *detail) {
    static char last[TG_HOME_STATUS_MAX];
    char text[TG_HOME_STATUS_MAX], self[80];
    tg_status_self(self, sizeof self);
    snprintf(text, sizeof text, "%stone=%s\nvalue=%s\ndetail=%s\nshort=Backpack\n", self, tone, value, detail);
    if (!strcmp(text, last)) return;
    if (tg_status_store(g_status, text) == 0) snprintf(last, sizeof last, "%s", text);
}

/* The running one's pid, 0 none */
pid_t running(void) {
    char text[128] = { 0 };
    const int fd = open(g_state, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const ssize_t k = read(fd, text, sizeof text - 1);
    close(fd);
    text[k > 0 ? k : 0] = 0;
    tg_status s;
    memset(&s, 0, sizeof s);
    const char *p = strstr(text, "pid="), *q = strstr(text, "start=");
    s.pid = p ? strtol(p + 4, NULL, 10) : 0;
    s.start = q ? strtoull(q + 6, NULL, 10) : 0;
    return s.pid > 1 && tg_status_writer_alive(&s) ? (pid_t)s.pid : 0;
}

/* Held by a run for as long as it lives, so by nobody once it is gone. -1: another has it, after ms */
int run_lock(int ms) {
    char p[240];
    snprintf(p, sizeof p, "%s.lock", g_state);
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0 && owner_flock(fd, ms) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

/* The text on the picture and the files that say a run is on, of a run that could not take them back itself */
void clean_up(void) {
    static osd_t osd;
    osd_open(&osd, TG_PATH_ANALOG_DIR "/" TG_BACKPACK_ANALOG_OSD_FILE);
    osd_close(&osd);
    unlink(g_status);
    unlink(g_state);
}

static void on_stop(int s) { (void)s; g_stop = 1; radio_cancel(); }

void stop_on_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
}

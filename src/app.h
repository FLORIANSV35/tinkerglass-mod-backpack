// SPDX-License-Identifier: AGPL-3.0-or-later
/* What the commands (main.c), the run (run.c) and its keeper (keeper.c) share: the mod's files, its log, Home's card,
 * and which run is up */
#ifndef BACKPACK_APP_H
#define BACKPACK_APP_H
#include <signal.h>
#include <sys/types.h>

extern char g_run[160], g_data[160], g_config[192], g_state[224], g_status[224], g_log[224];
extern volatile sig_atomic_t g_stop;        /* a SIGTERM, SIGINT or SIGHUP came, after stop_on_signals */

void app_paths(void);                       /* from tgd's environment */
void stop_on_signals(void);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void status(const char *tone, const char *value, const char *detail);
pid_t running(void);                        /* the run's pid, 0 none */
int run_lock(int ms);                       /* the descriptor that holds it, -1 another run does */
void clean_up(void);                        /* after a run that could not */

void run(void);                             /* run.c: listens until it is stopped */
void keep(pid_t worker) __attribute__((noreturn));      /* keeper.c */
#endif

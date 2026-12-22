// SPDX-License-Identifier: AGPL-3.0-or-later
/* run.c and keeper.c on a PC: what the run does with what the radio says, and what its keeper does once it has ended.
 * The Wi-Fi (radio.h), the head tracking thread (ht.h) and the clock are pretended; the files are real ones in a
 * temporary directory, the analog mod's folder too. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "tg_contract.h"
#undef TG_PATH_ANALOG_DIR
#define TG_PATH_ANALOG_DIR "analog"     /* the test runs in its own directory */

#include "../src/act.c"
#include "../src/addr.c"
#include "../src/app.c"
#include "../src/config.c"
#include "../src/espnow.c"
#include "../src/keeper.c"
#include "../src/msg.c"
#include "../src/osd.c"
#include "../src/owner.c"
#include "../src/run.c"

static int failed;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s (line %d)\n", what, __LINE__); failed = 1; } } while (0)

/* ---- the pretended rest ---- */

static struct {
    long long now, end;                 /* the run is stopped at end */
    int opens, closes, asks, recovers, switches;
    int busy_until_open, lost;          /* the first opens find the Wi-Fi in use; the radio is lost once */
    int ht_switch, open_now;
    int left_for;                       /* radio_recover: how many times there is still something to wait for */
    const struct { long long at; uint16_t function; uint8_t data[4]; int size; } *script;
    int said;
} *w;

long long now_ms(void) { return w->now; }
static void pass(int ms) { w->now += ms > 0 ? ms : 1; if (w->now >= w->end) g_stop = 1; }
void nap_ms(int ms) { pass(ms); }

int radio_open(const uint8_t uid[6], const char *run, char *err, size_t n) {
    (void)uid; (void)run; (void)err; (void)n;
    w->opens++;
    if (w->busy_until_open >= w->opens) return RADIO_BUSY;
    w->open_now = 1;
    return 0;
}
int radio_close(void) { w->closes++; w->open_now = 0; return 0; }
int radio_recover(const char *run, int patient) { (void)run; (void)patient; w->recovers++; return w->left_for-- > 0 ? RADIO_BUSY : 0; }
void radio_cancel(void) {}
void radio_address(int broadcast) { (void)broadcast; }
int radio_send_to(const uint8_t *msp, size_t n, int broadcast) { (void)msp; (void)n; (void)broadcast; w->asks++; return 0; }
const char *radio_holder(void) { return "Somebody"; }
int radio_receive(uint8_t *frame, int ms) {
    CHECK(w->open_now, "only an open radio is read");
    pass(ms < 60 ? ms : 60);
    if (w->lost) { w->lost = 0; return -1; }
    if (!w->script || !w->script[w->said].at || w->now < w->script[w->said].at) return 0;
    uint8_t uid[6], packet[32];
    espnow_uid("a test phrase", uid);
    const size_t n = msg_command(packet, w->script[w->said].function, w->script[w->said].data, (size_t)w->script[w->said].size);
    w->said++;
    return (int)espnow_frame(frame, RING_FRAME, uid, uid, packet, n);
}

int ht_start(void) { return 0; }
void ht_stop(void) {}
void ht_set(int setting, int radio_up) { (void)setting; (void)radio_up; }
void ht_switch(int on) { if (on != w->ht_switch) w->switches++; w->ht_switch = on; }
void ht_recenter(void) {}
ht_state_t ht_state(void) { return HT_IDLE; }
int ht_recentered(void) { return 0; }

/* ---- */

static const char *file(const char *path) {
    static char text[2048];
    const int fd = open(path, O_RDONLY);
    const ssize_t n = fd < 0 ? 0 : read(fd, text, sizeof text - 1);
    if (fd >= 0) close(fd);
    text[n > 0 ? n : 0] = 0;
    return text;
}

static void put(const char *path, const char *text) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text), path);
    close(fd);
}

/* A run of so many ms of the pretended clock, in this process */
static void run_for(int ms) {
    w->now = 1000000;
    w->end = w->now + ms;
    g_stop = 0;
    run();
}

#define SCRIPT(...) (void *)&(const struct { long long at; uint16_t function; uint8_t data[4]; int size; }[]){ __VA_ARGS__, { 0, 0, { 0 }, 0 } }

static void listening_run(void) {
    put(g_config, "head_tracking=1\nbind_phrase=\n");
    memset(w, 0, sizeof *w);
    run_for(5000);
    CHECK(!w->opens && strstr(file(g_status), "No bind phrase"), "no bind phrase: the Wi-Fi is not touched, and Home says so");

    put(g_config, "head_tracking=1\nbind_phrase=a test phrase\n");
    memset(w, 0, sizeof *w);
    w->ht_switch = -1;
    w->script = SCRIPT({ 1002000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 }, { 1004000, MSP_ELRS_SET_HEAD_TRACKING, { 0 }, 1 },
                       { 1006000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 });
    run_for(8000);
    CHECK(w->opens == 1 && w->closes == 1, "opened once, and given back at the end");
    CHECK(w->said == 3 && w->switches == 3 && w->ht_switch == 1, "each change of the radio's HT switch is taken");
    CHECK(w->asks > 0, "the radio was asked for its state");
    CHECK(strstr(file(g_log), "HT switch is off") && strstr(file(g_log), "down"), "the log has it");
}

static void trouble(void) {
    memset(w, 0, sizeof *w);
    w->busy_until_open = 2;
    run_for(60000);
    CHECK(w->opens == 3 && w->closes == 1, "in use by another Wi-Fi: tried until it is free");

    memset(w, 0, sizeof *w);
    w->lost = 1;
    run_for(60000);
    CHECK(w->opens == 2 && w->closes == 2, "lost: given back, and opened again");
}

/* A channel sent once is tuned once; the same in an answer to an ask does not undo one chosen on the goggles since */
static void channel(void) {
    char conf[260];
    snprintf(conf, sizeof conf, "%s/" TG_BACKPACK_ANALOG_CONF_FILE, TG_PATH_ANALOG_DIR);
    put(conf, "mode=0\nband=E\nchannel=5\nfreq_mhz=5905\n");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1003000, MSP_SET_VTX_CONFIG, { 36, 0 }, 2 });
    run_for(6000);
    CHECK(strstr(file(conf), "band=R\nchannel=4\n"), "Send VTx tunes analog");
}

/* The keeper of a run that ended so, in a process of its own; its exit status */
static int kept(int killed, int left_for, int another_up) {
    memset(w, 0, sizeof *w);
    w->now = 1000000;
    w->end = w->now + 3600000;
    w->left_for = left_for;
    char self[80];
    snprintf(self, sizeof self, "pid=999999\nstart=1\n");
    if (another_up) tg_status_self(self, sizeof self);
    put(g_state, self);
    put(g_status, "tone=green\nvalue=Ready\n");
    unlink(g_log);
    int st = 0;
    const pid_t keeper = fork();
    if (!keeper) {
        const pid_t worker = fork();
        if (!worker) { if (killed) raise(SIGKILL); _exit(0); }
        keep(worker);
    }
    waitpid(keeper, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void keeping(void) {
    CHECK(kept(0, 0, 0) == 0 && w->recovers == 1 && !strstr(file(g_log), "given back"), "a run that gave all back: looked at once, nothing said");
    CHECK(kept(1, 0, 0) == 0 && w->recovers == 1, "a killed one: given back");
    CHECK(access(g_state, F_OK) && access(g_status, F_OK) && strstr(file(g_log), "killed (signal 9)") && strstr(file(g_log), "given back"),
          "its files are gone, and the log says so");
    CHECK(kept(0, 3, 0) == 0 && w->recovers == 4 && strstr(file(g_log), "given back"), "another Wi-Fi on the driver: waits for its end");
    CHECK(kept(0, 3, 1) == 0 && !w->recovers, "another run is up: the radio is its business");
}

int main(int argc, char **argv) {
    if (argc < 2 || chdir(argv[1])) return 2;
    w = mmap(NULL, sizeof *w, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED || mkdir("backpack", 0755) || mkdir(TG_PATH_ANALOG_DIR, 0755)) return 2;
    setenv("TG_RUN_DIR", "backpack", 1);
    setenv("TG_CONFIG_FILE", "backpack.conf", 1);
    setenv("TG_DATA_DIR", ".", 1);
    app_paths();
    listening_run();
    trouble();
    channel();
    keeping();
    return failed;
}

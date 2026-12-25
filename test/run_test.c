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
#define main backpack_main
#include "../src/main.c"
#undef main
#include "../src/msg.c"
#include "../src/osd.c"
#include "../src/owner.c"
#include "../src/remember.c"
#include "../src/run.c"

static int failed;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s (line %d)\n", what, __LINE__); failed = 1; } } while (0)

/* ---- the pretended rest ---- */

static struct {
    long long now, end, kill_at;        /* the run is stopped at end, or killed at kill_at (0 never) */
    long long rephrase_at;              /* the bind phrase is changed then */
    int opens, closes, asks, recovers, switches, recenters;
    int busy_until_open, lost;          /* the first opens find the Wi-Fi in use; radio_receive says so once */
    int fails, dies, stops;             /* so many opens fail; the next one crashes, or is stopped by a SIGTERM */
    int ht_switch, open_now;
    int opening;                        /* how long an open takes */
    long long lost_at;                  /* the Wi-Fi goes, and the pilot tunes to another channel */
    long long free_at;                  /* the request for a recording can be written again */
    int answer_open;                    /* after this open the first ask is answered with the last Send VTx */
    int left_for;                       /* radio_recover: how many times there is still something to wait for */
    const struct { long long at; uint16_t function; uint8_t data[4]; int size; } *script;
    int said, said_before;              /* before the last open: not counted any more */
} *w;

static void put(const char *path, const char *text);
static void tune(void);
static char g_blocked[260];
long long now_ms(void) { return w->now; }
static void pass(int ms) {
    w->now += ms > 0 ? ms : 1;
    if (w->kill_at && w->now >= w->kill_at) raise(SIGKILL);
    if (w->now >= w->end) g_stop = 1;
    if (w->free_at && w->now >= w->free_at) { w->free_at = 0; rmdir(g_blocked); }
    if (w->rephrase_at && w->now >= w->rephrase_at) { w->rephrase_at = 0; put(g_config, "head_tracking=1\nbind_phrase=another\n"); tune(); }
}
void nap_ms(int ms) { pass(ms); }

/* The channel chosen on the goggles */
static void tune(void) {
    char conf[260];
    snprintf(conf, sizeof conf, "%s/" TG_BACKPACK_ANALOG_CONF_FILE, TG_PATH_ANALOG_DIR);
    put(conf, "mode=0\nband=E\nchannel=5\nfreq_mhz=5905\n");
}

static int (*before_change)(void);
void radio_before_change(int (*fn)(void)) { before_change = fn; }

static uint8_t g_uid[6];
int radio_open(const uint8_t uid[6], const char *run, char *err, size_t n) {
    (void)run;
    memcpy(g_uid, uid, sizeof g_uid);
    if (w->opening) pass(w->opening);
    snprintf(err, n, "pretended");
    w->opens++;
    if (w->busy_until_open >= w->opens) return RADIO_BUSY;
    if (before_change()) return -1;
    if (w->dies) raise(SIGKILL);
    if (w->stops) { raise(SIGTERM); return -1; }
    if (w->fails > 0) { w->fails--; return -1; }
    w->open_now = 1;
    w->said_before = w->said;
    return 0;
}
int radio_close(void) { w->closes++; w->open_now = 0; return 0; }
int radio_recover(const char *run, int patient) { (void)run; (void)patient; w->recovers++; return w->left_for-- > 0 ? RADIO_BUSY : 0; }
void radio_cancel(void) {}
int radio_events(void) { return 1; }
ring_count_t radio_count(void) { return (ring_count_t){ .heard = (unsigned)(w->said - w->said_before) }; }
void radio_address(int broadcast) { (void)broadcast; }
int radio_send_to(const uint8_t *msp, size_t n, int broadcast) { (void)msp; (void)n; (void)broadcast; w->asks++; return 0; }
const char *radio_holder(void) { return "Somebody"; }
int radio_receive(uint8_t *frame, int ms) {
    CHECK(w->open_now, "only an open radio is read");
    pass(ms < 60 ? ms : 60);
    if (w->lost) { const int rc = w->lost; w->lost = 0; return rc; }
    if (w->lost_at && w->now >= w->lost_at) { w->lost_at = 0; tune(); return -1; }
    if (w->answer_open && w->opens == w->answer_open) {
        uint8_t vtx[32];
        w->answer_open = 0;
        return (int)espnow_frame(frame, RING_FRAME, g_uid, g_uid, vtx, msg_command(vtx, MSP_SET_VTX_CONFIG, (const uint8_t[]){ 36, 0 }, 2));
    }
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
void ht_recenter(void) { w->recenters++; }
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
    /* unanswered ones at the start, a second apart, and again at each time the switch goes on */
    CHECK(w->asks >= 7 && w->asks <= 10, "the radio was asked for its state, as often as a receiver asks");
    CHECK(strstr(file(g_log), "HT switch is off") && strstr(file(g_log), "down"), "the log has it");
}

/* The radio is switched off with its HT switch on, which it cannot say, and on again: a second "on" */
static void on_again(void) {
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 }, { 1040000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 });
    run_for(30000);
    const int first = w->recenters;
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 }, { 1040000, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 });
    run_for(50000);
    CHECK(w->said == 2 && w->recenters == first + 1, "a second \"on\" recenters again");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1000100, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 });
    run_for(5000);
    CHECK(w->said == 1 && !w->recenters, "an answer does not");
}

/* The radio starts while it is asked: its own first "on", right after an ask to everyone, answers nothing */
static void radio_starts(void) {
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1002100, MSP_ELRS_SET_HEAD_TRACKING, { 1 }, 1 });
    run_for(8000);
    CHECK(w->said == 1 && w->asks > 5, "it is still asked which way works");
}

/* Telemetry (CRSF in MSP 0x0011) comes at any time, also right after an ask */
static void telemetry(void) {
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1000100, 0x0011, { 0xc8, 2, 0x14, 0 }, 4 });
    run_for(8000);
    CHECK(w->said == 1 && w->asks > 5, "telemetry is not an answer: still asked");
}

/* Nothing heard: the log says so while it listens, once, and when it ends */
static void silence(void) {
    memset(w, 0, sizeof *w);
    unlink(g_log);
    run_for(60000);
    const char *const first = strstr(file(g_log), "heard 0 frames from the radio"), *const last = first ? strstr(first + 1, "heard 0 frames") : NULL;
    CHECK(last && !strstr(last + 1, "heard 0 frames"), "said once while listening and once at the end");
}

/* What the radio says is not wanted, but it is there; its HT switch is not known */
static void unwanted(void) {
    put(g_config, "head_tracking=1\nanalog=Off\nbind_phrase=a test phrase\n");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_SET_VTX_CONFIG, { 36, 0 }, 2 });
    run_for(11000);
    CHECK(strstr(file(g_status), "Waiting"), "not heard yet");
    run_for(16000);
    CHECK(strstr(file(g_status), "Ready") && strstr(file(g_status), "Flip the radio's HT switch"), "heard: Home says so, and what is missing");
    put(g_config, "head_tracking=1\nbind_phrase=a test phrase\n");
}

static void trouble(void) {
    memset(w, 0, sizeof *w);
    w->busy_until_open = 2;
    run_for(60000);
    CHECK(w->opens == 3 && w->closes == 1, "in use by another Wi-Fi: tried until it is free");
    CHECK(strstr(file(g_status), "Waiting") && strstr(file(g_status), "HT switch"), "nothing heard: Home says what to do");
    memset(w, 0, sizeof *w);
    w->fails = 1 << 30;
    run_for(60000);
    CHECK(strstr(file(g_status), "Wi-Fi failed"), "Home does not blame the radio");
    starting_mark(g_data, 0);

    memset(w, 0, sizeof *w);
    w->lost = -1;
    run_for(60000);
    CHECK(w->opens == 2 && w->closes == 2, "lost: given back, and opened again");
    CHECK(strstr(file(g_log), "the Wi-Fi was lost"), "and the log says that it was lost");
    memset(w, 0, sizeof *w);
    w->lost = RADIO_BUSY;
    unlink(g_log);
    run_for(60000);
    CHECK(w->opens == 2 && w->closes == 2, "handed over: opened again later");
    CHECK(strstr(file(g_log), "another Wi-Fi started") && !strstr(file(g_log), "was lost"), "and the log says why");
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
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1003000, MSP_SET_VTX_CONFIG, { 36, 0 }, 2 });
    w->rephrase_at = 1005000;
    run_for(8000);
    CHECK(strstr(file(g_status), "Waiting"), "another phrase: a radio not heard yet");
    put(g_config, "head_tracking=1\nbind_phrase=a test phrase\n");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1003000, MSP_SET_VTX_CONFIG, { 36, 0 }, 2 });
    w->rephrase_at = 1005000;
    w->answer_open = 2;
    run_for(8000);
    CHECK(!w->answer_open && strstr(file(conf), "band=R\nchannel=4\n"), "its first answer is news, also if it is what the other radio said");
    put(g_config, "head_tracking=1\nbind_phrase=a test phrase\n");

    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1003000, MSP_SET_VTX_CONFIG, { 36, 0 }, 2 });
    w->opening = 1000;
    w->lost_at = 1006000;
    w->answer_open = 2;
    run_for(12000);
    CHECK(w->opens == 2 && !w->answer_open && strstr(file(conf), "band=E\nchannel=5\n"), "a slow open: the first answer is still one, the pilot's channel stays");
}

/* The DVR switch with a start delay of 5 s, and a stop within it */
static void rec_delay(void) {
    char conf[260], rec[260];
    snprintf(conf, sizeof conf, "%s/" TG_BACKPACK_ANALOG_CONF_FILE, TG_PATH_ANALOG_DIR);
    snprintf(rec, sizeof rec, "%s/" TG_BACKPACK_ANALOG_REC_FILE, TG_PATH_ANALOG_DIR);
    put(conf, "mode=1\n");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_RECORDING_STATE, { 1, 5, 0 }, 3 });
    run_for(16000);
    CHECK(w->said == 1 && !*file(rec), "not before the delay");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_RECORDING_STATE, { 1, 5, 0 }, 3 });
    run_for(18000);
    CHECK(!strcmp(file(rec), "on"), "after it");
    memset(w, 0, sizeof *w);
    w->script = SCRIPT({ 1012000, MSP_RECORDING_STATE, { 1, 5, 0 }, 3 }, { 1014000, MSP_RECORDING_STATE, { 0, 0, 0 }, 3 });
    run_for(25000);
    CHECK(!strcmp(file(rec), "off"), "a stop within it: no start after");
    unlink(rec);
    memset(w, 0, sizeof *w);
    snprintf(g_blocked, sizeof g_blocked, "%s", rec);
    CHECK(!mkdir(rec, 0755), rec);
    unlink(g_log);
    w->free_at = 1030000;
    w->script = SCRIPT({ 1012000, MSP_RECORDING_STATE, { 1, 5, 0 }, 3 });
    run_for(40000);
    CHECK(w->said == 1 && strstr(file(g_log), "REC start: not passed on") && access(rec, F_OK), "a start that could not be passed on does not come much later");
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

/* The command as the menu runs it */
static int command(const char *name) {
    char *argv[] = { (char *)"backpack", (char *)name, NULL };
    return backpack_main(2, argv);
}

/* Waits until the run that is up has ended, however it was asked to */
static void ended(pid_t pid) {
    const int fd = owner_watch(pid);
    CHECK(fd >= 0 && owner_ended(fd, 5000), "the run ends");
    if (fd >= 0) close(fd);
}

/* Until the run listens, for a few seconds of the real clock */
static void listens(void) {
    for (int i = 0; i < 500 && !(w->open_now && !starting_marked(g_data)); i++) usleep(10000);
    CHECK(w->open_now && !starting_marked(g_data), "it listens, and no mark is left");
}

/* A run in this process; whether it left the mark of a start that failed */
static int left_mark(int ms) { run_for(ms); return starting_marked(g_data); }

/* The mark of a start under way, by how the run went */
static void start_mark(void) {
    put(g_config, "bind_phrase=\n");
    memset(w, 0, sizeof *w);
    CHECK(!left_mark(5000), "no bind phrase: nothing was tried");
    put(g_config, "bind_phrase=a test phrase\n");
    memset(w, 0, sizeof *w);
    w->busy_until_open = 1 << 30;
    CHECK(!left_mark(60000) && w->opens > 3, "another Wi-Fi all the time: nothing was tried");
    memset(w, 0, sizeof *w);
    CHECK(!left_mark(5000) && w->closes == 1, "it listened");
    memset(w, 0, sizeof *w);
    w->fails = 2;
    CHECK(!left_mark(60000) && w->closes == 1, "it listened at the third try");
    memset(w, 0, sizeof *w);
    w->stops = 1;
    CHECK(!left_mark(60000) && w->opens == 1, "stopped while it started: not a failure");
    memset(w, 0, sizeof *w);
    w->lost = -1;
    run_for(100);                       /* lost at the first read; what follows is another start's */
    CHECK(!starting_marked(g_data), "lost after it listened: no mark");
    memset(w, 0, sizeof *w);
    w->fails = 1 << 30;
    CHECK(left_mark(60000) && w->opens == TG_BACKPACK_RADIO_TRIES, "given up: marked");
    memset(w, 0, sizeof *w);
    w->busy_until_open = 2;
    CHECK(!left_mark(60000) && w->closes == 1, "an earlier start's mark goes once one listens");

    /* killed while it waits, as by a power-off: a stop would clear the mark whatever the waiting did */
    for (int busy = 0; busy <= 1; busy++) {
        put(g_config, busy ? "bind_phrase=a test phrase\n" : "bind_phrase=\n");
        memset(w, 0, sizeof *w);
        w->busy_until_open = busy ? 1 << 30 : 0;
        w->kill_at = 1000000 + 20000;
        const pid_t child = fork();
        if (!child) { run_for(60000); _exit(0); }
        int st;
        waitpid(child, &st, 0);
        CHECK(WIFSIGNALED(st) && (w->opens > 3) == busy, "killed while it waited");
        CHECK(!starting_marked(g_data), busy ? "for another Wi-Fi: no mark" : "for a bind phrase: no mark");
    }

    /* crashed as it opened the radio, also after it had waited for another Wi-Fi */
    for (int busy = 0; busy <= 2; busy += 2) {
        memset(w, 0, sizeof *w);
        w->busy_until_open = busy;
        w->dies = 1;
        starting_mark(g_data, 0);
        const pid_t child = fork();
        if (!child) { run_for(60000); _exit(0); }
        int st;
        waitpid(child, &st, 0);
        CHECK(WIFSIGNALED(st) && starting_marked(g_data), "crashed as it started: marked");
    }
    starting_mark(g_data, 0);
    char was[160];
    snprintf(was, sizeof was, "%s", g_data);
    snprintf(g_data, sizeof g_data, "/proc/nowhere");
    memset(w, 0, sizeof *w);
    run_for(60000);
    CHECK(!w->open_now && !w->closes, "the mark cannot be written: nothing is started");
    snprintf(g_data, sizeof g_data, "%s", was);
}

/* What is remembered: "on\n", "off\n", or "" nothing yet */
static const char *left(void) {
    char path[240];
    snprintf(path, sizeof path, "%s/" TG_BACKPACK_LAST_STATE_FILE, g_data);
    return file(path);
}
static int left_on(void) { return !strcmp(left(), "on\n"); }

/* At power-on, by the commands: as the pilot left it. What `autostart` finds is on the flash, so a power-off is a run
 * that is gone, killed or not */
static void power_on(void) {
    unlink(g_state);
    memset(w, 0, sizeof *w);
    w->now = 1000000;
    w->end = 1LL << 60;                 /* a run stays up until it is stopped */
    g_stop = 0;                         /* the runs above ended with it set, and a new one is a fork of this */
    put(g_config, "bind_phrase=a test phrase\n");
    CHECK(command("autostart") == 0 && !running(), "never switched on: not started");
    CHECK(command("up") == 0 && running() && !*left(), "`up` is not the pilot's hand: nothing is remembered");
    CHECK(command("down") == 0 && !running() && !*left(), "nor is `down`");

    CHECK(command("toggle") == 0 && running() && left_on(), "switched on: remembered");
    listens();
    pid_t pid = running();
    CHECK(command("autostart") == 0 && running() == pid, "already up: left as it is, never switched off");
    kill(pid, SIGTERM);                 /* what a reload of the goggles' UI, or the end of the session, does */
    ended(pid);
    CHECK(left_on(), "a SIGTERM changes nothing of it");
    CHECK(command("autostart") == 0 && running() && running() != pid, "after a UI reload, or a power-off: back");
    listens();
    pid = running();
    kill(pid, SIGKILL);
    CHECK(command("autostart") == 0 && running() && running() != pid && left_on(), "right after a kill: back too");
    listens();
    CHECK(command("down") == 0 && !running() && left_on(), "`down` changes nothing of it");
    CHECK(command("autostart") == 0 && running(), "so it is back");
    listens();
    kill(running(), SIGKILL);
    CHECK(command("toggle") == 0 && running() && left_on(), "switched on right after a kill: on, not off");
    CHECK(command("toggle") == 0 && !running() && command("autostart") == 0 && !running(), "switched off: stays off");
    CHECK(command("up") == 0 && running() && !strcmp(left(), "off\n"), "`up` changes nothing of it either");
    command("down");
    last_state_save(g_data, 1);

    memset(w, 0, sizeof *w);
    w->now = 1000000;
    w->end = 1LL << 60;
    w->busy_until_open = 1 << 30;
    CHECK(command("autostart") == 0 && running(), "another Wi-Fi is on: up all the same, waiting for it");
    pid = running();
    CHECK(command("down") == 0 && !running() && !w->open_now, "without touching the radio");

    memset(w, 0, sizeof *w);
    w->now = 1000000;
    w->end = 1LL << 60;
    w->dies = 1;
    CHECK(command("autostart") == 0, "a start that crashes");
    for (int i = 0; i < 500 && running(); i++) usleep(10000);
    for (int i = 0; i < 500 && !w->recovers; i++) usleep(10000);        /* its keeper is done with its files */
    const int opens = w->opens;
    CHECK(opens == 1 && command("autostart") == 0 && !running() && w->opens == opens, "is not tried again by itself");
    CHECK(left_on(), "though the pilot left it on, which a crash does not change");
    CHECK(strstr(file(g_status), "Not started") && strstr(file(g_log), "last start failed"), "Home and the log say so");
    w->dies = 0;
    CHECK(command("autostart") == 0 && !running(), "nor at any later power-on");
    CHECK(command("toggle") == 0 && running(), "by hand it is");
    listens();
    for (int i = 0; i < 500 && strstr(file(g_status), "Not started"); i++) usleep(10000);     /* written right after */
    CHECK(!strstr(file(g_status), "Not started"), "and Home says how it goes");
    kill(running(), SIGKILL);
    CHECK(command("autostart") == 0 && running(), "once it has listened, by itself again");
    command("down");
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
    on_again();
    radio_starts();
    telemetry();
    silence();
    unwanted();
    trouble();
    channel();
    rec_delay();
    keeping();
    start_mark();
    power_on();
    return failed;
}

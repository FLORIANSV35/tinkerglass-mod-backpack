// SPDX-License-Identifier: AGPL-3.0-or-later
/* backpack toggle|up|down|autostart|recenter. Up, it stays: its pid is in the state file (the menu's switch follows it), and it
 * listens to the radio's backpack over the goggles' Wi-Fi until it is stopped or the session ends, sending it the
 * head's movement while the radio's HT switch is on (ht.c). recenter: straight ahead is where the head looks now. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "act.h"
#include "addr.h"
#include "config.h"
#include "espnow.h"
#include "ht.h"
#include "msg.h"
#include "osd.h"
#include "owner.h"
#include "radio.h"
#include "ring.h"
#include "tg_backpack_contract.h"
#include "tg_contract.h"
#include "tg_status.h"

static char g_run[160], g_config[192], g_state[224], g_status[224], g_log[224];
static volatile sig_atomic_t g_stop;
static void on_stop(int s) { (void)s; g_stop = 1; radio_cancel(); }
static void on_recenter(int s) { (void)s; ht_recenter(); }

static void paths(void) {
    const char *run = getenv("TG_RUN_DIR"), *cfg = getenv("TG_CONFIG_FILE");
    snprintf(g_run, sizeof g_run, "%s", run && *run ? run : TG_PATH_RUN "/backpack");
    if (cfg && *cfg) snprintf(g_config, sizeof g_config, "%s", cfg);
    else snprintf(g_config, sizeof g_config, "%s/backpack.conf", TG_PATH_CONFIG);
    snprintf(g_state, sizeof g_state, "%s/" TG_BACKPACK_STATE_FILE, g_run);
    snprintf(g_status, sizeof g_status, "%s/" TG_HOME_STATUS, g_run);
    snprintf(g_log, sizeof g_log, "%s/" TG_BACKPACK_LOG_FILE, g_run);
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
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
static void status(const char *tone, const char *value, const char *detail) {
    static char last[TG_HOME_STATUS_MAX];
    char text[TG_HOME_STATUS_MAX], self[80];
    tg_status_self(self, sizeof self);
    snprintf(text, sizeof text, "%stone=%s\nvalue=%s\ndetail=%s\nshort=Backpack\n", self, tone, value, detail);
    if (!strcmp(text, last)) return;
    if (tg_status_store(g_status, text) == 0) snprintf(last, sizeof last, "%s", text);
}

static void setting(const char *key, const char *def, char *out, size_t n) { config_get(g_config, key, def, out, n); }
static int on(const char *key) { return config_on(g_config, key); }

/* The analog mod is installed: its data folder exists. Without it the channel, REC and OSD have nobody to ask */
static int analog(void) { return access(TG_PATH_ANALOG_DIR, F_OK) == 0; }

/* Where the way to the radio is kept: the mod's data directory */
static void addr_where(char *out, size_t n) {
    const char *data = getenv("TG_DATA_DIR");
    snprintf(out, n, "%s/" TG_BACKPACK_ADDR_FILE, data && *data ? data : TG_PATH_DATA "/backpack");
}

static void start_addr(addr_t *a, const char *file, const uint8_t uid[6], long long now) {
    addr_start(a, addr_load(file, uid) == 1, now);
    radio_address(a->broadcast);
}

static void close_radio(void) {
    if (!radio_close()) return;
    say("could not make the Wi-Fi interface a station again");
    if (radio_recover(g_run, 0) == -1) say("and could not give the Wi-Fi back: restart the goggles before another Wi-Fi");
}

static int from_radio(const char *key) { return config_from_radio(g_config, key); }

/* Home while the radio is held: head tracking first, else the radio's last word */
static void listening(const char *said, int ht_switch_now) {
    switch (ht_state()) {
    case HT_SENDING:
        status("green", "Head tracking", ht_recentered() ? "Recentered"
                                                         : "Sending to the radio");
        return;
    case HT_NO_IMU:
        status("amber", "No head tracking", "Motion sensor silent");
        return;
    case HT_IDLE:
        if (!*said && ht_switch_now == 0) { status("green", "Ready", "Radio HT switch is off"); return; }
        break;
    default:
        break;
    }
    if (*said || ht_switch_now >= 0)
        status("green", "Ready", *said ? said : ht_state() == HT_OFF ? "Head tracking is off" : "The radio is there");
    else status("green", "Waiting", "Switch the radio on");
}

static const char *ht_words(ht_state_t s) {
    return s == HT_SENDING ? "head tracking: sending" : s == HT_NO_IMU ? "head tracking: no IMU sample" : "head tracking: not sending";
}

/* The running one's pid, 0 none */
static pid_t running(void) {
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

static long long mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void run(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_recenter;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    static uint8_t frame[RING_FRAME], uid[6];
    char phrase[96] = "", now_phrase[96], said[96] = "", last[96] = "", err[160];
    static osd_t osd;
    int open_ = 0, failures = 0, waiting = 0, radio_rec = 0, show_osd = 0, texts = 0;
    msg_t_ heard = { .kind = MSG_NONE };
    long long heard_at = 0;
    long long due = 0, retry = 0, reread = 0, burst = 0;      /* due: a delayed stop of the recording */
    int ht_on = 0, ht_sw = -1;
    static addr_t addr;
    static long long answer_until;          /* what comes before this may answer the last ask */
    static msg_t_ last_cmd[MSG_OTHER + 1];      /* the radio's last command of each kind */
    static int had[MSG_OTHER + 1];
    char addr_file[240];
    addr_where(addr_file, sizeof addr_file);
    ht_state_t ht_was = HT_OFF;
    say("up");
    if (ht_start()) say("head tracking cannot start its thread");
    osd_open(&osd, TG_PATH_ANALOG_DIR "/" TG_BACKPACK_ANALOG_OSD_FILE);
    while (!g_stop) {
        const long long now = mono_ms();
        if (now >= reread) {
            reread = now + 1000;
            ht_on = on("head_tracking");
            const int want = from_radio("osd");
            if (show_osd && !want) osd_blank(&osd);
            show_osd = want;
            setting("bind_phrase", "", now_phrase, sizeof now_phrase);
            if (strcmp(now_phrase, phrase)) {
                snprintf(phrase, sizeof phrase, "%s", now_phrase);
                if (open_) close_radio();
                open_ = 0;
                osd_blank(&osd);                /* another radio's text */
                failures = 0;
                retry = 0;
                waiting = 0;
                espnow_uid(phrase, uid);
                radio_rec = 0;                  /* and another radio's recording */
                due = 0;
                ht_switch(ht_sw = -1);          /* and its head tracking */
                start_addr(&addr, addr_file, uid, now);     /* and finds the new radio's way */
            }
            if (!*phrase) status("amber", "No bind phrase", "Set it in the web app");
        }
        if (due && now >= due) {
            due = 0;
            if (from_radio("record")) {                 /* not turned off since it was asked */
                if (act_record(TG_PATH_ANALOG_DIR, 0, said, sizeof said)) due = now + TG_BACKPACK_RADIO_RETRY_MS;
                else radio_rec = 0;
                if (strcmp(said, last)) {
                    say("%s", said);
                    if (open_) listening(said, ht_sw);                  /* else Home says why there is no radio */
                    snprintf(last, sizeof last, "%s", said);
                }
            }
        }
        if (*phrase && !open_ && failures < TG_BACKPACK_RADIO_TRIES && now >= retry) {
            retry = now + TG_BACKPACK_RADIO_RETRY_MS;
            const int rc = radio_open(uid, g_run, err, sizeof err);
            if (rc == RADIO_BUSY) {
                if (!waiting) say("the goggles' Wi-Fi is in use");
                waiting = 1;
                status("amber", "Wi-Fi in use", radio_holder());
            } else if (rc) {
                say("%s", err);
                if (++failures >= TG_BACKPACK_RADIO_TRIES) say("given up: switch the mod off and on to try again");
                status("red", "No radio", err);
            } else {
                open_ = 1;
                failures = 0;
                waiting = 0;
                start_addr(&addr, addr_file, uid, now);
                say("listening on channel 1");
                listening(said, ht_sw);
            }
        }
        osd_due(&osd, now);
        ht_set(ht_on, open_);
        if (open_) {
            const ht_state_t s = ht_state();
            if (s != ht_was && (s == HT_SENDING || s == HT_NO_IMU || ht_was == HT_SENDING || ht_was == HT_NO_IMU)) say("%s", ht_words(s));
            ht_was = s;
            listening(said, ht_sw);     /* written only when it changes */
        }
        if (!open_) { usleep(200000); continue; }
        /* the radio's backpack keeps its last VTx and head tracking packets and sends them again when asked: that
         * is how a receiver learns the HT switch, which the radio sends only when it changes. Once the way is known
         * the asks go on for that switch alone (addr.h): not without head tracking, as other receivers hear the
         * answers too */
        int to_all;
        if ((ht_on || !addr.confirmed) && addr_probe(&addr, now, &to_all)) {
            static const uint8_t zero = 0;
            uint8_t req[16];
            radio_send_to(req, msg_command(req, MSP_ELRS_REQU_VTX_PKT, &zero, 1), to_all);
            answer_until = addr.until;
        }
        radio_address(addr.broadcast);      /* unconfirmed, it follows the asks */
        /* lines come in a burst, and the chip has few buffers */
        const int n = radio_receive(frame, now < burst ? TG_BACKPACK_OSD_BURST_POLL_MS : 100);
        if (n < 0) {
            say(n == RADIO_BUSY ? "another Wi-Fi started: stopped listening" : "the Wi-Fi was lost");
            ht_set(ht_on, 0);
            close_radio();
            open_ = 0;
            ht_switch(ht_sw = -1);
            osd_blank(&osd);
            retry = mono_ms() + TG_BACKPACK_RADIO_RETRY_MS;
            status("amber", "Not listening", n == RADIO_BUSY ? radio_holder() : "The Wi-Fi was lost");
            continue;
        }
        const uint8_t *body;
        size_t size;
        if (n == 0 || !espnow_body(frame, (size_t)n, uid, &body, &size)) continue;
        static msg_stream_t stream;
        stream.n = 0;                       /* a message never spans two frames */
        for (size_t k = 0; k < size; k++) {
            msg_t_ m;
            if (!msg_feed(&stream, body[k], &m)) continue;
            if (m.kind == MSG_OSD) {            /* not a command: it may come between a command's repeats */
                burst = mono_ms() + TG_BACKPACK_OSD_BURST_MS;
                if (show_osd) {
                    osd_take(&osd, &m, mono_ms());
                    if (!texts++) say("OSD messages from the radio");
                }
                continue;
            }
            if (addr_heard(&addr, mono_ms())) {
                radio_address(addr.broadcast);
                say("the radio's backpack takes frames %s", addr.broadcast ? "to everyone" : "to the UID");
                if (addr_save(addr_file, uid, addr.broadcast)) say("could not remember the way to the radio");
            }
            if (m.kind == MSG_HEAD_TRACKING) {      /* a state, not a command: never a repeat to drop */
                if (m.enabled != ht_sw) say("the radio's HT switch is %s", m.enabled ? "on" : "off");
                if (m.enabled && ht_sw != 1) addr_kick(&addr, mono_ms());     /* it has a state to answer with now */
                ht_switch(ht_sw = m.enabled);
                continue;
            }
            /* an answer to an ask is the radio's cache: a command already acted on is not done again (the channel
             * chosen on the goggles since stays) */
            const int cached = mono_ms() < answer_until && m.kind <= MSG_OTHER && had[m.kind] && msg_same(&m, &last_cmd[m.kind]);
            if (m.kind <= MSG_OTHER) { last_cmd[m.kind] = m; had[m.kind] = 1; }
            if (cached) continue;
            const int repeated = msg_same(&m, &heard) && mono_ms() - heard_at < TG_BACKPACK_RADIO_REPEAT_MS;
            heard = m;
            heard_at = mono_ms();
            if (repeated) continue;
            if (m.kind == MSG_CHANNEL && from_radio("channel") && analog()) act_channel(TG_PATH_ANALOG_DIR, &m, said, sizeof said);
            else if (m.kind == MSG_RECORD && from_radio("record") && analog() && act_record_wanted(&radio_rec, m.record)) {
                if (!m.record && m.delay_s) {
                    due = mono_ms() + m.delay_s * 1000LL;
                    snprintf(said, sizeof said, "REC stops in %d s", m.delay_s);
                } else {
                    due = 0;
                    if (act_record(TG_PATH_ANALOG_DIR, m.record, said, sizeof said)) {
                        heard.kind = MSG_NONE;          /* the radio's repeat is another try */
                        if (!m.record) {                /* a stop is owed: tried again without the radio too */
                            radio_rec = 1;
                            due = mono_ms() + TG_BACKPACK_RADIO_RETRY_MS;
                        }
                    }
                }
            } else continue;
            if (strcmp(said, last)) {           /* the radio repeats itself */
                say("%s", said);
                listening(said, ht_sw);
                snprintf(last, sizeof last, "%s", said);
            }
        }
    }
    ht_stop();                          /* before the radio goes: it sends on it */
    if (open_) close_radio();
    else if (radio_recover(g_run, 0) == -1) say("could not give the Wi-Fi back");   /* the copy another Wi-Fi had, now free */
    osd_close(&osd);
    say("down");
}

/* The text on the picture and the files that say a run is on, of a run that could not take them back itself */
static void clean_up(void) {
    static osd_t osd;
    osd_open(&osd, TG_PATH_ANALOG_DIR "/" TG_BACKPACK_ANALOG_OSD_FILE);
    osd_close(&osd);
    unlink(g_status);
    unlink(g_state);
}

/* Held by a run for as long as it lives, so by nobody once it is gone. -1: another has it, after ms */
static int run_lock(int ms) {
    char p[240];
    snprintf(p, sizeof p, "%s.lock", g_state);
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0 && owner_flock(fd, ms) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

/* tgd kills what is left of a session 3 s after its SIGTERM: a stopped keeper has this long for a last try */
#define KEEPER_LAST_MS 2000

/* The run's parent, the one that sees to it that the radio is given back whatever becomes of the run. It ends with
 * the run when that left nothing, and otherwise once the driver is DJI's again. A run that was killed
 * or crashed leaves the UID as the interface's address and the copy of the driver loaded: given back at once, before
 * another Wi-Fi comes up on them. A run switched off while another Wi-Fi was on leaves it the copy: given back once
 * that Wi-Fi has stopped. A run started meanwhile takes the radio as it is, and has a keeper of its own. It holds no
 * lock while it waits. SIGTERM is for the end of the session: the run gets its own. A keeper killed too leaves the
 * mark (owner.h), and the next `up` or `down` goes on from there */
static void keep(pid_t worker) {
    prctl(PR_SET_NAME, "backpack-keeper");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    int st = 0, rc = RADIO_BUSY, waited = 0;
    while (waitpid(worker, &st, 0) < 0 && errno == EINTR) {}
    const int killed = WIFSIGNALED(st);
    if (killed) {                           /* before the radio, which takes seconds */
        say("the run was killed (signal %d)", WTERMSIG(st));
        const int lock = run_lock(0);
        if (lock >= 0) { clean_up(); close(lock); }     /* else the files are a new run's already */
    }
    for (long long end = 0; !running() && (rc = radio_recover(g_run, !g_stop)) == RADIO_BUSY; waited = 1) {
        if (g_stop && !end) end = mono_ms() + KEEPER_LAST_MS;
        if (end && mono_ms() >= end) break;
        usleep(1000u * (end ? 100 : TG_BACKPACK_RADIO_RETRY_MS));      /* a signal ends it */
    }
    if (rc == -1) say("could not give the Wi-Fi back");
    else if (rc == 0 && (killed || waited)) say("the Wi-Fi is given back");
    _exit(0);
}

/* A run that lives and is not about to end: one sent SIGKILL a moment ago still names itself in the state file */
#define DYING_MS 300
static int up_already(void) {
    const pid_t pid = running();
    if (!pid) return 0;
    const int fd = owner_watch(pid);
    const int ended = running() != pid || (fd >= 0 && owner_ended(fd, DYING_MS));
    if (fd >= 0) close(fd);
    return !ended;
}

/* 0 once a run is up: its state file is written, and Home says how it goes from there. 1: it could not start */
static int up(void) {
    int told[2];                        /* the run's word that it is up; closed without one, it is not */
    if (up_already()) return 0;
    mkdir(g_run, 0755);
    if (pipe2(told, O_CLOEXEC)) { perror("backpack: pipe"); return 1; }
    const pid_t pid = fork();
    if (pid < 0) { perror("backpack: fork"); return 1; }
    if (pid) {
        char c;
        close(told[1]);
        ssize_t k;
        while ((k = read(told[0], &c, 1)) < 0 && errno == EINTR) {}
        if (k == 1) return 0;
        fprintf(stderr, "backpack: could not start in %s\n", g_run);
        return 1;
    }
    close(told[0]);
    setsid();
    const int null = open("/dev/null", O_RDWR);
    if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); if (null > 2) close(null); }
    const pid_t worker = fork();
    if (worker > 0) { close(told[1]); keep(worker); }   /* never returns; without a keeper (fork failed) `down` still gives back */
    signal(SIGPIPE, SIG_IGN);           /* whoever asked may be gone */
    char self[80];
    /* another one came up meanwhile: up all the same. One just killed lets go in a moment. Held until the end */
    if (run_lock(1000) < 0) _exit(running() && write(told[1], "", 1) == 1 ? 0 : 1);
    unlink(g_log);
    signal(SIGUSR1, SIG_IGN);           /* a Recenter before run() handles it must not end us */
    tg_status_self(self, sizeof self);
    if (tg_status_store(g_state, self)) _exit(1);
    if (write(told[1], "", 1) != 1) { /* nobody waits for it any more */ }
    close(told[1]);
    run();
    unlink(g_status);
    unlink(g_state);
    _exit(0);
}

/* Switched off by hand: not started again by itself before the next power-on (autostart). run/ is on flash and
 * outlives a power cycle, so the mark holds the boot's id. A UI reload's SIGTERM leaves no mark. */
static int boot_id(char *out, size_t n) {
    const int fd = open(TG_BACKPACK_RADIO_BOOT_ID, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t k = read(fd, out, n - 1);
    close(fd);
    out[k > 0 ? k : 0] = 0;
    out[strcspn(out, "\n")] = 0;
    return *out ? 0 : -1;
}

static void off_path(char *out, size_t n) { snprintf(out, n, "%s/switched-off", g_run); }

static void off_mark(int off) {
    char path[224], id[64];
    off_path(path, sizeof path);
    if (!off) { unlink(path); return; }
    if (boot_id(id, sizeof id)) return;
    mkdir(g_run, 0755);
    if (tg_status_store(path, id)) fprintf(stderr, "backpack: cannot write %s\n", path);
}

static int off_marked(void) {
    char path[224], id[64], was[64] = "";
    off_path(path, sizeof path);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    const ssize_t k = read(fd, was, sizeof was - 1);
    close(fd);
    was[k > 0 ? k : 0] = 0;
    return boot_id(id, sizeof id) == 0 && !strcmp(id, was);
}

static int autostart(void) {
    char v[8];
    setting("start_at_power_on", "0", v, sizeof v);      /* config_on's default is on; this one's is off */
    return strcmp(v, "1") || off_marked() ? 0 : up();
}

static int down(void) {
    const pid_t pid = running();
    if (pid) {
        const int fd = owner_watch(pid);
        if (running() == pid) kill(pid, SIGTERM);
        if (fd >= 0) owner_ended(fd, 10000);            /* it unloads the driver */
        if (running() == pid) {
            kill(pid, SIGKILL);
            if (fd >= 0) owner_ended(fd, 2000);
            clean_up();
        }
        if (fd >= 0) close(fd);
    }
    radio_recover(g_run, 0);    /* what a run killed before giving the radio back left of it; nothing otherwise */
    unlink(g_status);
    unlink(g_state);
    return 0;
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "";
    paths();
    if (!strcmp(cmd, "up")) return up();
    if (!strcmp(cmd, "down")) return down();
    if (!strcmp(cmd, "toggle")) {
        const int off = running() != 0;
        off_mark(off);
        return off ? down() : up();
    }
    if (!strcmp(cmd, "autostart")) return autostart();
    if (!strcmp(cmd, "recenter")) {
        const pid_t pid = running();
        if (!pid) { fprintf(stderr, "backpack: not running\n"); return 1; }
        return kill(pid, SIGUSR1) ? 1 : 0;
    }
    if (!strcmp(cmd, "phy")) return radio_phy(stdout);
    fprintf(stderr, "usage: backpack up|down|toggle|autostart|recenter|phy\n");
    return 2;
}

// SPDX-License-Identifier: AGPL-3.0-or-later
/* The run: listens to the radio's backpack and does what it says, until it is stopped. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "act.h"
#include "addr.h"
#include "app.h"
#include "clock.h"
#include "config.h"
#include "espnow.h"
#include "ht.h"
#include "msg.h"
#include "osd.h"
#include "radio.h"
#include "remember.h"
#include "ring.h"
#include "tg_backpack_contract.h"
#include "tg_contract.h"

static void on_recenter(int s) { (void)s; ht_recenter(); }

static void setting(const char *key, const char *def, char *out, size_t n) { config_get(g_config, key, def, out, n); }
static int on(const char *key) { return config_on(g_config, key); }

/* The analog mod is installed: its data folder exists. Without it the channel, REC and OSD have nobody to ask */
static int analog(void) { return access(TG_PATH_ANALOG_DIR, F_OK) == 0; }

/* Where the way to the radio is kept: the mod's data directory */
static void addr_where(char *out, size_t n) {
    snprintf(out, n, "%s/" TG_BACKPACK_ADDR_FILE, g_data);
}

static void start_addr(addr_t *a, const char *file, const uint8_t uid[6], long long now) {
    addr_start(a, addr_load(file, uid) == 1, now);
    radio_address(a->broadcast);
}

/* The mark of a start under way (remember.h), only until this run has listened once: what goes wrong later is no
 * reason not to start it at the next power-on */
static int g_listened;
static int start_under_way(void) { return g_listened ? 0 : starting_mark(g_data, 1); }
static void start_over(void) { if (!g_listened) starting_mark(g_data, 0); }

/* Nothing from the radio but some from others: its UID is probably not the bind phrase's */
static void say_heard(void) {
    const ring_count_t c = radio_count();
    say("heard %u frames from the radio, at most %u lost, %u found too late; %u from other senders", c.heard, c.missed, c.late, c.others);
}

static void close_radio(void) {
    const int rc = radio_close();
    say_heard();
    if (!rc) return;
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
    if (*said || ht_switch_now >= 0 || radio_count().heard)
        status("green", "Ready", *said ? said : ht_state() == HT_OFF ? "Head tracking is off"
                                                    : ht_switch_now < 0 ? "Flip the radio's HT switch" : "The radio is there");
    else status("green", "Waiting", "Flip the radio's HT switch, or check the phrase");
}

static const char *ht_words(ht_state_t s) {
    return s == HT_SENDING ? "head tracking: sending" : s == HT_NO_IMU ? "head tracking: no IMU sample" : "head tracking: not sending";
}

void run(void) {
    stop_on_signals();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_recenter;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    static uint8_t frame[RING_FRAME], uid[6];
    char phrase[96] = "", now_phrase[96], said[96] = "", last[96] = "", err[160];
    static osd_t osd;
    int open_ = 0, failures = 0, waiting = 0, radio_rec = 0, due_rec = 0, show_osd = 0, texts = 0;
    msg_t_ heard = { .kind = MSG_NONE };
    long long heard_at = 0;
    long long due = 0, retry = 0, reread = 0, burst = 0;      /* due: a delayed start or stop (due_rec) of the recording */
    int ht_on = 0, ht_sw = -1;
    static addr_t addr;
    static long long answer_until;          /* what comes before this may answer the last ask */
    static msg_t_ last_cmd[MSG_OTHER + 1];      /* the radio's last command of each kind */
    char addr_file[240];
    addr_where(addr_file, sizeof addr_file);
    ht_state_t ht_was = HT_OFF;
    say("up");
    g_listened = 0;
    radio_before_change(start_under_way);       /* not before: until then nothing can take the goggles down */
    if (ht_start()) say("head tracking cannot start its thread");
    osd_open(&osd, TG_PATH_ANALOG_DIR "/" TG_BACKPACK_ANALOG_OSD_FILE);
    while (!g_stop) {
        const long long now = now_ms();
        if (now >= reread) {
            reread = now + 1000;
            const int ht_was_on = ht_on;
            ht_on = on("head_tracking");
            if (ht_on && !ht_was_on) addr_kick(&addr, now);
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
                *said = *last = 0;              /* its words */
                heard.kind = MSG_NONE;          /* and commands */
                memset(last_cmd, 0, sizeof last_cmd);
                radio_rec = 0;                  /* and another radio's recording */
                due = 0;
                ht_switch(ht_sw = -1);          /* and its head tracking */
                start_addr(&addr, addr_file, uid, now);     /* and finds the new radio's way */
            }
            if (!*phrase) {
                start_over();
                status("amber", "No bind phrase", "Set it in the web app");
            }
        }
        if (due && now >= due) {
            due = 0;
            if (from_radio("record")) {                 /* not turned off since it was asked. Only a stop is tried again */
                if (act_record(TG_PATH_ANALOG_DIR, due_rec, said, sizeof said)) due = due_rec ? 0 : now + TG_BACKPACK_RADIO_RETRY_MS;
                else radio_rec = due_rec;
                if (strcmp(said, last)) {
                    say("%s", said);
                    if (open_) listening(said, ht_sw);                  /* else Home says why there is no radio */
                    snprintf(last, sizeof last, "%s", said);
                }
            }
        }
        if (*phrase && !open_ && failures < TG_BACKPACK_RADIO_TRIES && now >= retry) {
            const int rc = radio_open(uid, g_run, err, sizeof err);
            retry = now_ms() + TG_BACKPACK_RADIO_RETRY_MS;
            if (rc == RADIO_BUSY) {
                if (!waiting) say("the goggles' Wi-Fi is in use");
                waiting = 1;
                if (!failures) start_over();
                status("amber", "Wi-Fi in use", radio_holder());
            } else if (rc && g_stop) {          /* stopped while it started: not a failure */
                break;
            } else if (rc) {
                start_under_way();          /* also one that changed nothing (no lock, say): it did not come to listen */
                say("%s", err);
                if (++failures >= TG_BACKPACK_RADIO_TRIES) say("given up: switch the mod off and on to try again");
                status("red", "Wi-Fi failed", err);
            } else {
                start_over();
                g_listened = 1;
                open_ = 1;
                failures = 0;
                waiting = 0;
                start_addr(&addr, addr_file, uid, now);
                say("listening on channel 1; another Wi-Fi is noticed %s", radio_events() ? "by events" : "by looking for it");
                listening(said, ht_sw);
                continue;                       /* that took a while: the first ask with the time as it is now */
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
        if (!open_) { nap_ms(200); continue; }
        /* the radio's backpack keeps its last VTx and head tracking packets and sends them again when asked: that
         * is how a receiver learns the HT switch, which the radio sends only when it changes */
        int to_all;
        if (addr_probe(&addr, now, &to_all)) {
            static const uint8_t zero = 0;
            uint8_t req[16];
            radio_send_to(req, msg_command(req, MSP_ELRS_REQU_VTX_PKT, &zero, 1), to_all);
            answer_until = addr.until;
            if (addr.probes == TG_BACKPACK_ADDR_PROBES + 1) say_heard();        /* only when it was never heard */
        }
        /* lines come in a burst, and the chip has few buffers */
        const int n = radio_receive(frame, now < burst ? TG_BACKPACK_OSD_BURST_POLL_MS : 100);
        if (n < 0) {
            say(n == RADIO_BUSY ? "another Wi-Fi started: stopped listening" : "the Wi-Fi was lost");
            ht_set(ht_on, 0);
            close_radio();
            open_ = 0;
            ht_switch(ht_sw = -1);
            osd_blank(&osd);
            retry = now_ms() + TG_BACKPACK_RADIO_RETRY_MS;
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
                burst = now_ms() + TG_BACKPACK_OSD_BURST_MS;
                if (show_osd) {
                    osd_take(&osd, &m, now_ms());
                    if (!texts++) say("OSD messages from the radio");
                }
                continue;
            }
            if (m.kind == MSG_OTHER) continue;      /* telemetry, say: no answer, and nothing to do */
            if (addr_heard(&addr, now_ms())) {
                radio_address(addr.broadcast);
                say("the radio's backpack takes frames %s", addr.broadcast ? "to everyone" : "to the UID");
                if (addr_save(addr_file, uid, addr.broadcast)) say("could not remember the way to the radio");
            }
            if (m.kind == MSG_HEAD_TRACKING) {      /* a state, not a command: never a repeat to drop */
                if (m.enabled != ht_sw) say("the radio's HT switch is %s", m.enabled ? "on" : "off");
                /* it has a state to answer with now. Also when this seems an answer: the radio may just have started */
                if (ht_on && m.enabled && ht_sw != 1) addr_kick(&addr, now_ms());
                if (m.enabled && now_ms() >= answer_until) ht_recenter();   /* as ExpressLRS: at each "on", not at an answer */
                ht_switch(ht_sw = m.enabled);
                continue;
            }
            /* an answer to an ask is the radio's cache: a command already acted on is not done again (the channel
             * chosen on the goggles since stays) */
            const int cached = now_ms() < answer_until && msg_same(&m, &last_cmd[m.kind]);
            last_cmd[m.kind] = m;
            if (cached) continue;
            const int repeated = msg_same(&m, &heard) && now_ms() - heard_at < TG_BACKPACK_RADIO_REPEAT_MS;
            heard = m;
            heard_at = now_ms();
            if (repeated) continue;
            if (m.kind == MSG_CHANNEL && from_radio("channel") && analog()) act_channel(TG_PATH_ANALOG_DIR, &m, said, sizeof said);
            else if (m.kind == MSG_RECORD && from_radio("record") && analog() && act_record_wanted(&radio_rec, m.record)) {
                due_rec = m.record;
                if (m.delay_s) {
                    due = now_ms() + m.delay_s * 1000LL;
                    snprintf(said, sizeof said, "REC %s to Analog FPV in %d s", m.record ? "start" : "stop", m.delay_s);
                } else {
                    due = 0;
                    if (act_record(TG_PATH_ANALOG_DIR, m.record, said, sizeof said)) {
                        heard.kind = MSG_NONE;          /* the radio's repeat is another try */
                        if (!m.record) {                /* a stop is owed: tried again without the radio too */
                            radio_rec = 1;
                            due = now_ms() + TG_BACKPACK_RADIO_RETRY_MS;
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
    if (!failures) start_over();
    ht_stop();                          /* before the radio goes: it sends on it */
    if (open_) close_radio();
    else if (radio_recover(g_run, 0) == -1) say("could not give the Wi-Fi back");   /* the copy another Wi-Fi had, now free */
    osd_close(&osd);
    say("down");
}

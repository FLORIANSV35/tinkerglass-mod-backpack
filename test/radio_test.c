// SPDX-License-Identifier: AGPL-3.0-or-later
/* radio.c on a PC: who has the Wi-Fi and in which order it changes hands, with a pretended driver and interface in
 * place of wifi.c. The locks, the mark and Network's files are real ones in a temporary directory. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "../src/espnow.c"
#include "../src/netmod.c"
#include "../src/owner.c"
#include "../src/radio.c"
#include "../src/ring.c"

static int failed;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s (line %d)\n", what, __LINE__); failed = 1; } } while (0)

static const uint8_t OWN[6] = { 0x40, 1, 2, 3, 4, 5 }, THE_UID[6] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc };
static char run_dir[200], net_dir[200];

/* The goggles' Wi-Fi, shared with the children so that it outlives one that is killed */
enum { NO_DRIVER, STOCK, COPY };
static struct {
    int driver, up, ap, station, daemons;
    uint8_t mac[6];
    int other_firmware, copy_refused, no_interface;
    int calls, die_at;                  /* the call before which the process is killed, 0 never */
    int cut_off;                        /* the driver was unloaded under a running Wi-Fi */
    int unlocked;                       /* the driver changed while Network could start */
    long long now;
} *w;

static void step(void) { if (++w->calls == w->die_at) raise(SIGKILL); }

long long now_ms(void) { return __atomic_load_n(&w->now, __ATOMIC_RELAXED); }
void nap_ms(int ms) { __atomic_add_fetch(&w->now, ms, __ATOMIC_RELAXED); }

static void driver(int d) {
    char p[260];
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_NETWORK_STATE_FILE ".lock", net_dir);
    const int fd = open(p, O_RDWR | O_CREAT, 0644);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0) w->unlocked = 1;
    if (fd >= 0) close(fd);
    w->driver = d;
    w->up = w->ap = 0;
    w->station = 1;
    memcpy(w->mac, OWN, 6);
}

int wifi_daemons(void) { return __atomic_load_n(&w->daemons, __ATOMIC_RELAXED); }
int wifi_driver_loaded(void) { return w->driver != NO_DRIVER; }
int wifi_driver_fits(void) { return !w->other_firmware; }
int wifi_driver_prepare(void) { step(); return 0; }
int wifi_driver_remove(void) { step(); if (w->daemons) w->cut_off = 1; driver(NO_DRIVER); step(); return 0; }
int wifi_driver_stock(void) { step(); if (w->driver == NO_DRIVER) driver(STOCK); return 0; }
int wifi_driver_copy(const char *run, char *err, size_t n) {
    (void)run;
    step();
    if (w->copy_refused) { snprintf(err, n, "refused"); return -1; }
    driver(COPY);
    step();
    return 0;
}
int wifi_look(void) { return w->driver == NO_DRIVER || w->no_interface ? -1 : 0; }
int wifi_there(void) { return !wifi_look(); }
int wifi_up(int up) { step(); w->up = up; if (!up) w->ap = 0; return 0; }
int wifi_running(void) { return w->up; }
int wifi_address(uint8_t mac[6]) { memcpy(mac, w->mac, 6); return 0; }
int wifi_set_address(const uint8_t mac[6]) { step(); if (w->up) return -1; memcpy(w->mac, mac, 6); return 0; }
int wifi_socket(void) { return open("/dev/null", O_RDWR); }
int wifi_families(int fd, int chip) { (void)fd; (void)chip; return w->driver == NO_DRIVER ? -1 : 0; }
int wifi_station(int fd) { (void)fd; step(); if (w->up) return -1; w->station = 1; return 0; }
int wifi_ap(int fd) { (void)fd; step(); if (w->up) return -1; w->station = 0; return 0; }
int wifi_ap_start(int fd, const uint8_t uid[6]) { (void)fd; (void)uid; step(); w->ap = w->up && !w->station; return w->ap ? 0 : -1; }
void wifi_ap_stop(int fd) { (void)fd; step(); w->ap = 0; }
int wifi_register(void) { return wifi_socket(); }
int wifi_send(int fd, const uint8_t *f, size_t n, int ms) { (void)fd; (void)f; (void)n; (void)ms; return 0; }
int wifi_chip_read(void *fd, uint32_t addr, uint8_t *out, int words) { (void)fd; (void)addr; memset(out, 0, 4 * (size_t)words); return 0; }
int wifi_phy(FILE *out) { (void)out; return 0; }

static int marked(void) {
    char p[260];
    struct stat st;
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_LOCK_FILE, run_dir);
    return stat(p, &st) == 0 && st.st_size > 0;
}

static int recorded(void) {
    char p[260];
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_RESTORE_FILE, run_dir);
    return access(p, F_OK) == 0;
}

/* As before the mod: this driver, the interface's own address, a station, no access point, nothing kept */
static int as_before(int stock) {
    return w->driver == stock && !w->ap && w->station && !memcmp(w->mac, OWN, 6) && !marked() && !recorded();
}

static int listens(void) { return w->driver == COPY && w->up && w->ap && !memcmp(w->mac, THE_UID, 6) && marked(); }

/* A new pretended Wi-Fi and a process that has not seen another one */
static void anew(int driver_now) {
    memset(w, 0, sizeof *w);
    w->now = 1000000;
    w->driver = driver_now;
    w->station = 1;
    memcpy(w->mac, OWN, 6);
    g_busy_at = 0;
}

/* Network's link, as its own state file says it; NULL: none */
static void network(const char *state) {
    char p[260], tmp[270], text[200], me[80];
    snprintf(p, sizeof p, "%s/" TG_BACKPACK_RADIO_NETWORK_STATE_FILE, net_dir);
    if (!state) { unlink(p); return; }
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    tg_status_self(me, sizeof me);
    snprintf(text, sizeof text, "state=%s\nlink=wifi\n%s", state, me);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text), "Network's state written");
    close(fd);
    rename(tmp, p);
}

/* what in a process of its own that is killed before its die_at-th step, or once it is through: how many it took */
static int killed_at(int die_at, void (*what)(void)) {
    w->calls = 0;
    w->die_at = die_at;
    const pid_t child = fork();
    if (!child) { what(); raise(SIGKILL); }
    waitpid(child, NULL, 0);
    w->die_at = 0;
    w->ap = 0;                                  /* the kernel stops it with its owner's socket */
    return w->calls;
}

static void opening(void) { char err[160]; radio_open(THE_UID, run_dir, err, sizeof err); }
static void open_and_close(void) { opening(); radio_close(); }
static void recovering(void) { radio_recover(run_dir, 0); }

static void whole(void) {
    char err[160] = "";
    for (int before = NO_DRIVER; before <= STOCK; before++) {
        anew(before);
        CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == 0 && listens(), "listening");
        CHECK(radio_close() == 0 && as_before(before), "and given back as it was");
        CHECK(!w->unlocked, "Network could not start while the driver changed");
    }
}

static void refusals(void) {
    char err[160] = "";
    anew(STOCK);
    w->other_firmware = 1;
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == -1 && w->calls == 0, "another firmware's driver: not touched");
    anew(STOCK);
    w->copy_refused = 1;
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == -1 && !strcmp(err, "refused") && as_before(STOCK), "the copy refused: DJI's back");
    anew(STOCK);
    w->no_interface = 1;
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == -1 && as_before(STOCK), "no interface: DJI's back");
    anew(STOCK);
    w->daemons = 1;
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == RADIO_BUSY && w->calls == 0, "DJI's Wi-Fi is on: not touched");
    anew(STOCK);
    network("starting");
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == RADIO_BUSY && w->calls == 0, "Network is starting: not touched");
    network(NULL);
    CHECK(radio_recover("/nowhere/backpack", 1) == -1, "no lock to take: a failure, not a radio in use for ever");
}

/* Killed at any step of a run's start or stop, what is left is given back; also when that is killed in its turn */
static void killed(void) {
    for (int before = NO_DRIVER; before <= STOCK; before++) {
        int steps = 1000;
        for (int k = 1; k <= steps + 1; k++) {
            anew(before);
            steps = killed_at(k, open_and_close);
            CHECK(radio_recover(run_dir, 0) == 0, "recovered");
            if (!as_before(before)) { printf("FAIL killed at step %d of %d, driver before %d: driver %d\n", k, steps, before, w->driver); failed = 1; }
            if (k > steps) break;
        }
        CHECK(steps > 10, "steps were counted");
        for (int k = 1; ; k++) {
            anew(before);
            killed_at(0, opening);
            CHECK(listens() || (w->driver == COPY && marked()), "killed while listening: the copy, marked");
            steps = killed_at(k, recovering);
            CHECK(radio_recover(run_dir, 0) == 0, "recovered after a recovery that was killed");
            if (!as_before(before)) { printf("FAIL recovery killed at step %d, driver before %d: driver %d\n", k, before, w->driver); failed = 1; }
            if (k > steps) break;
        }
        /* or the next run takes over what is left, and gives it back */
        char err[160];
        steps = 1000;
        for (int k = 1; k <= steps; k++) {
            anew(before);
            steps = killed_at(k, open_and_close);
            CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == 0 && listens(), "a new run listens after a kill");
            if (radio_close() || !as_before(before)) { printf("FAIL new run after a kill at step %d, driver before %d: driver %d\n", k, before, w->driver); failed = 1; }
        }
    }
}

/* Another Wi-Fi starts while listening. network_first: Network says so before its hostapd; else DJI's simply runs */
static void handing_over(int network_first) {
    char err[160];
    uint8_t frame[RING_FRAME];
    anew(STOCK);
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == 0, "listening");
    if (network_first) network("starting");
    else __atomic_store_n(&w->daemons, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 500 && !__atomic_load_n(&g_handed, __ATOMIC_ACQUIRE); i++) usleep(10000);      /* the guard's thread */
    CHECK(radio_receive(frame, 1) == RADIO_BUSY, "handed over");
    if (network_first) __atomic_store_n(&w->daemons, 1, __ATOMIC_RELAXED);
    CHECK(radio_close() == 0 && w->driver == COPY && !w->cut_off && !w->ap && marked(), "the driver stays while it is in use");
    if (network_first) CHECK(!w->up && w->station && !memcmp(w->mac, OWN, 6), "Network found the interface's own address");
    CHECK(radio_recover(run_dir, 1) == RADIO_BUSY && w->driver == COPY, "nor is it taken while in use");
    CHECK(radio_open(THE_UID, run_dir, err, sizeof err) == RADIO_BUSY, "nor does another run take it");
    w->daemons = 0;
    network(NULL);
    w->now += TG_BACKPACK_RADIO_QUIET_MS + 1;
    CHECK(radio_recover(run_dir, 1) == 0 && as_before(STOCK) && !w->cut_off, "given back once it has stopped");
}

/* A run was killed while listening and Network starts at once, before its hostapd: the interface's address first */
static void killed_then_network(void) {
    anew(STOCK);
    killed_at(0, opening);
    network("starting");
    CHECK(radio_recover(run_dir, 1) == RADIO_BUSY && w->driver == COPY && !memcmp(w->mac, OWN, 6) && w->station, "its own address, the copy still");
    w->calls = 0;
    CHECK(radio_recover(run_dir, 1) == RADIO_BUSY && w->calls == 0, "and once is enough");
    network(NULL);
    w->now += TG_BACKPACK_RADIO_QUIET_MS + 1;
    CHECK(radio_recover(run_dir, 1) == 0 && as_before(STOCK), "the driver after Network");
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(run_dir, sizeof run_dir, "%s/backpack", argv[1]);
    snprintf(net_dir, sizeof net_dir, "%s/" TG_NETWORK_MOD, argv[1]);
    mkdir(run_dir, 0755);
    mkdir(net_dir, 0755);
    w = mmap(NULL, sizeof *w, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED) return 2;
    whole();
    refusals();
    killed();
    handing_over(1);
    handing_over(0);
    killed_then_network();
    return failed;
}

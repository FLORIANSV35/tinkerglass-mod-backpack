// SPDX-License-Identifier: AGPL-3.0-or-later
/* DJI's driver, from a copy that does not log: at its level it writes three kernel lines for each command, the
 * goggles keep the kernel log on flash, and listening is hundreds of commands a second. The interface takes the UID as its MAC, so the chip acknowledges the radio's frames,
 * and becomes a hidden access point on channel 1, which holds the channel and is the one kind of interface cfg80211
 * lets send ESP-NOW (vendor action frames: only from an AP whose address is the frame's BSSID). Nobody can join it:
 * it announces WPA2 and nothing runs the handshake. No received frame reaches Linux that way: they are read from the
 * chip's memory (ring.c), with the driver's factory command that reads a register, which takes any address. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "driver.h"
#include "espnow.h"
#include "netmod.h"
#include "owner.h"
#include "radio.h"
#include "ring.h"
#include "tg_backpack_contract.h"

#define NPI_CMD 1               /* the driver's SPRDWL_NL family: command and attributes */
#define NPI_IFINDEX 1
#define NPI_DATA 2
#define NPI_REPLY 3
#define NPI_TO_CHIP 1           /* the factory message's header: direction, command, payload length */
#define NPI_FROM_CHIP 2
#define CHECK_MS 250

static struct {
    int cmd, events;                    /* netlink for commands (it owns the AP: closing it stops the AP); the registration */
    int tx;                             /* netlink for radio_send, from another thread; under tx_lock */
    pthread_mutex_t tx_lock;
    uint16_t nl80211, npi;
    int ifindex, loaded, had_stock;
    char ifname[IFNAMSIZ];
    uint8_t mac[6];                     /* the interface's before the UID */
    uint8_t uid[6];
    int has_mac;
    long long checked;
    uint32_t seq;
    ring_t ring;
    char run[200];
} g = { .cmd = -1, .events = -1, .tx = -1, .tx_lock = PTHREAD_MUTEX_INITIALIZER };

static long long mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* A Wi-Fi network runs on the interface, DJI's or the network mod's, while either of these does */
static int daemons(void) {
    static const char *const names[] = { "hostapd", "wpa_supplicant", NULL };
    return owner_process(names);
}

static long long g_busy_at;              /* when another Wi-Fi was last seen holding the radio, 0 never */

/* Also while the network mod's link is coming up, before its daemons run: the radio is given back first */
static int taken(void) {
    const int t = daemons() || netmod_active(g.run);
    if (t) __atomic_store_n(&g_busy_at, mono_ms(), __ATOMIC_RELAXED);
    return t;
}

const char *radio_holder(void) {
    return netmod_active(g.run) ? "The Network mod has the Wi-Fi" : "Goggles' Wi-Fi is on";
}

/* Taken, or given back less than quiet_ms ago: not yet ours again */
static int not_free(void) {
    if (taken()) return 1;
    const long long at = __atomic_load_n(&g_busy_at, __ATOMIC_RELAXED);
    return at && mono_ms() - at < TG_BACKPACK_RADIO_QUIET_MS;
}

/* ---- the driver ---- */

static int module_loaded(const char *name) {
    char p[96];
    snprintf(p, sizeof p, "/sys/module/%s", name);
    return access(p, F_OK) == 0;
}

/* exists_ok: a module of that name already there will do. Never for the copy: it would be DJI's, which logs */
static int insert(const char *path, int exists_ok) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const int rc = (int)syscall(SYS_finit_module, fd, "", 0);
    const int e = errno;
    close(fd);
    errno = e;
    return rc && !(exists_ok && errno == EEXIST) ? -1 : 0;
}

static int remove_module(const char *name) {
    for (int i = 0; i < 20; i++) {
        if (!module_loaded(name)) return 0;
        if (syscall(SYS_delete_module, name, O_NONBLOCK) == 0) return 0;
        usleep(100000);
    }
    return -1;
}

/* The board file the driver reads as it loads, created only when missing: whole or not at all, and never over one that
 * DJI's software made meanwhile. Adapted from board_ini in src/wifi_iface.c of tinkerglass-mod-network 0.3.2
 * (https://github.com/tinkerglass-org/tinkerglass-mod-network, AGPL-3.0-or-later) */
static void board_ini(void) {
    static char buf[32768];
    if (access(TG_BACKPACK_RADIO_BOARD_INI, F_OK) == 0) return;
    const int in = open(TG_BACKPACK_RADIO_BOARD_INI_SOURCE, O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    const ssize_t len = read(in, buf, sizeof buf);
    close(in);
    if (len <= 0 || (size_t)len == sizeof buf) return;
    char dir[] = TG_BACKPACK_RADIO_BOARD_INI, proc[32];
    *strrchr(dir, '/') = 0;
    const int fd = open(dir, O_TMPFILE | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return;
    snprintf(proc, sizeof proc, "/proc/self/fd/%d", fd);
    if (write(fd, buf, (size_t)len) == len && fchmod(fd, 0644) == 0 && fsync(fd) == 0)
        linkat(AT_FDCWD, proc, AT_FDCWD, TG_BACKPACK_RADIO_BOARD_INI, AT_SYMLINK_FOLLOW);
    close(fd);
}

static int insert_fd(int fd) { return (int)syscall(SYS_finit_module, fd, "", 0) ? -1 : 0; }

/* The copy in memory (memfd_create, by its number: bionic has it from API 30), so that 12.9 MB are not written to
 * flash at each start; on a file in run/ where memory is refused, by the kernel or by SELinux at the load */
static int load_copy(const char *run, const driver_word_t *words, size_t count, char *err, size_t n) {
    const int mem = (int)syscall(__NR_memfd_create, "backpack-wifi.ko", 1u /* MFD_CLOEXEC */);
    if (mem >= 0) {
        int rc = driver_patch_fd(TG_BACKPACK_RADIO_MODULE, mem, TG_BACKPACK_RADIO_MODULE_SIZE, words, count, err, n);
        if (!rc) rc = insert_fd(mem);
        const int e = errno;
        close(mem);
        if (!rc) return 0;
        if (e != EPERM && e != EACCES && e != EINVAL) { errno = e; return -1; }
    }
    char copy[256];
    snprintf(copy, sizeof copy, "%s/" TG_BACKPACK_RADIO_MODULE_COPY, run);
    if (driver_patch(TG_BACKPACK_RADIO_MODULE, copy, TG_BACKPACK_RADIO_MODULE_SIZE, words, count, err, n)) return -1;
    const int rc = insert(copy, 0);
    const int e = errno;
    unlink(copy);
    errno = e;
    return rc;
}

static int load(const char *run, char *err, size_t n) {
    /* the log level; and the netdev_info calls of sprdwl_cfg80211_mgmt_tx and sprdwl_report_mgmt_tx_status, which
     * log every frame sent whatever the level: each call a no-op, its relocation none, so the loader leaves it */
    static const driver_word_t words[] = {
        { TG_BACKPACK_RADIO_LOG_LEVEL_OFFSET, TG_BACKPACK_RADIO_LOG_LEVEL_WAS, TG_BACKPACK_RADIO_LOG_LEVEL_NOW },
        { TG_BACKPACK_RADIO_TX_LOG_CALL, TG_BACKPACK_RADIO_CALL_WAS, TG_BACKPACK_RADIO_CALL_NOW },
        { TG_BACKPACK_RADIO_TX_STATUS_LOG_CALL, TG_BACKPACK_RADIO_CALL_WAS, TG_BACKPACK_RADIO_CALL_NOW },
        { TG_BACKPACK_RADIO_TX_LOG_RELOC, TG_BACKPACK_RADIO_RELOC_WAS, TG_BACKPACK_RADIO_RELOC_NOW },
        { TG_BACKPACK_RADIO_TX_STATUS_LOG_RELOC, TG_BACKPACK_RADIO_RELOC_WAS, TG_BACKPACK_RADIO_RELOC_NOW },
    };
    /* the file is checked before anything is unloaded: another firmware's driver stays as it is */
    const int probe = open(TG_BACKPACK_RADIO_MODULE, O_RDONLY | O_CLOEXEC);
    struct stat st;
    const int fits = probe >= 0 && fstat(probe, &st) == 0 && (size_t)st.st_size == TG_BACKPACK_RADIO_MODULE_SIZE;
    if (probe >= 0) close(probe);
    if (!fits) { snprintf(err, n, "another firmware's %s", TG_BACKPACK_RADIO_MODULE); return -1; }
    /* our copy is still loaded since an earlier run this boot (it gave the radio to another Wi-Fi, or died): taken as
     * it is, with what that run kept for giving it back; never DJI's driver taken for the stock one */
    if (owner_marked() && module_loaded(TG_BACKPACK_RADIO_MODULE_NAME)) {
        owner_record_t r;
        owner_record_load(run, &r);
        g.had_stock = r.stock;
        memcpy(g.mac, r.mac, 6);
        g.has_mac = r.has_mac;
        g.loaded = 1;
        return 0;
    }
    int rc = -1;
    board_ini();
    if (!module_loaded(TG_BACKPACK_RADIO_MODULE_DEP_NAME) && insert(TG_BACKPACK_RADIO_MODULE_DEP, 1))
        snprintf(err, n, "cannot load " TG_BACKPACK_RADIO_MODULE_DEP_NAME ": %s", strerror(errno));
    else {
        g.had_stock = module_loaded(TG_BACKPACK_RADIO_MODULE_NAME);
        if (g.had_stock && remove_module(TG_BACKPACK_RADIO_MODULE_NAME))
            snprintf(err, n, "cannot unload the Wi-Fi driver: %s", strerror(errno));
        else {
            /* the mark before the copy, so that a crash from here on leaves it; no mark, no copy */
            if (owner_mark(1))
                snprintf(err, n, "cannot mark the radio as changed");
            else if (load_copy(run, words, sizeof words / sizeof *words, err, n)) {
                if (errno) snprintf(err, n, "the changed driver was refused: %s", strerror(errno));
            } else {
                g.loaded = 1;
                rc = 0;
            }
            if (rc) {                       /* no copy is loaded: an earlier crash's went above */
                owner_mark(0);
                if (g.had_stock) insert(TG_BACKPACK_RADIO_MODULE, 1);
            }
        }
    }
    return rc;
}

/* The copy unloaded, and DJI's driver back if it was loaded before it */
static int unload(int had_stock) {
    if (remove_module(TG_BACKPACK_RADIO_MODULE_NAME)) return -1;
    owner_mark(0);                              /* the copy and its address are gone with it */
    owner_record_drop(g.run);
    if (had_stock) insert(TG_BACKPACK_RADIO_MODULE, 1);
    return 0;
}

static volatile sig_atomic_t g_cancel;
void radio_cancel(void) { g_cancel = 1; }

/* The driver's interface, into g.ifname and g.ifindex; none: -1, both empty */
static int look_for_interface(void) {
    for (int i = 0; i < 4; i++) {
        char p[96];
        snprintf(g.ifname, sizeof g.ifname, TG_BACKPACK_RADIO_INTERFACE_PREFIX "%d", i);
        snprintf(p, sizeof p, "/sys/class/net/%s/phy80211", g.ifname);
        if (access(p, F_OK) == 0 && (g.ifindex = (int)if_nametoindex(g.ifname))) return 0;
    }
    g.ifname[0] = 0;
    g.ifindex = 0;
    return -1;
}

static int find_interface(void) {
    for (long long end = mono_ms() + TG_BACKPACK_RADIO_IFACE_WAIT_MS; mono_ms() < end && !g_cancel; usleep(100000))
        if (look_for_interface() == 0) return 0;
    return -1;
}

/* The interface has the address it had before the UID; also when that one is not known */
static int own_address(void) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return 0;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", g.ifname);
    const int own = !g.has_mac || (ioctl(s, SIOCGIFHWADDR, &r) == 0 && !memcmp(r.ifr_hwaddr.sa_data, g.mac, 6));
    close(s);
    return own;
}

static void restore_interface(void) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", g.ifname);
    if (ioctl(s, SIOCGIFFLAGS, &r) == 0) {
        r.ifr_flags = (short)(r.ifr_flags & ~IFF_UP);
        ioctl(s, SIOCSIFFLAGS, &r);
        if (g.has_mac) {                /* the UID must not outlive the listening */
            r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
            memcpy(r.ifr_hwaddr.sa_data, g.mac, 6);
            ioctl(s, SIOCSIFHWADDR, &r);
        }
    }
    close(s);
}

static int set_type(uint32_t type);

/* down, as the type may change only then */
static int interface_down(void) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", g.ifname);
    int rc = ioctl(s, SIOCGIFFLAGS, &r);
    r.ifr_flags = (short)(r.ifr_flags & ~IFF_UP);
    if (!rc) rc = ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
    return rc ? -1 : 0;
}

/* down, the UID as its address, an access point, up */
static int interface_up(const uint8_t uid[6]) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", g.ifname);
    int rc = ioctl(s, SIOCGIFFLAGS, &r);
    const short flags = r.ifr_flags;
    r.ifr_flags = flags & ~IFF_UP;
    if (!rc) rc = ioctl(s, SIOCSIFFLAGS, &r);
    if (!rc && !g.has_mac && ioctl(s, SIOCGIFHWADDR, &r) == 0) {
        memcpy(g.mac, r.ifr_hwaddr.sa_data, 6);
        g.has_mac = 1;
    }
    /* before the UID: a crash from here on finds what to give back */
    owner_record_t keep = { .stock = g.had_stock, .has_mac = g.has_mac };
    memcpy(keep.mac, g.mac, 6);
    if (!rc && owner_record_save(g.run, &keep)) rc = -1;
    memset(&r.ifr_ifru, 0, sizeof r.ifr_ifru);
    r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(r.ifr_hwaddr.sa_data, uid, 6);
    if (!rc) rc = ioctl(s, SIOCSIFHWADDR, &r);
    if (!rc) rc = set_type(NL80211_IFTYPE_AP);
    memset(&r.ifr_ifru, 0, sizeof r.ifr_ifru);
    r.ifr_flags = flags | IFF_UP;
    if (!rc) rc = ioctl(s, SIOCSIFFLAGS, &r);
    close(s);
    return rc ? -1 : 0;
}

/* ---- netlink ---- */

typedef struct { struct nlmsghdr n; struct genlmsghdr g; char a[512]; } msg_t;

#define EACH(a, p, len) for (struct nlattr *a = (struct nlattr *)(p); (char *)a + NLA_HDRLEN <= (char *)(p) + (len) && a->nla_len >= NLA_HDRLEN; a = (struct nlattr *)((char *)a + NLA_ALIGN(a->nla_len)))
#define DATA(a) ((char *)(a) + NLA_HDRLEN)
#define LEN(a) ((int)(a)->nla_len - NLA_HDRLEN)
#define EACH_ATTR(a, h) EACH(a, (char *)NLMSG_DATA(h) + GENL_HDRLEN, (int)(h)->nlmsg_len - (int)NLMSG_LENGTH(GENL_HDRLEN))

static void start(msg_t *m, uint16_t family, uint8_t cmd) {
    memset(m, 0, sizeof *m);
    m->n.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
    m->n.nlmsg_type = family;
    m->n.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    m->n.nlmsg_seq = __atomic_add_fetch(&g.seq, 1, __ATOMIC_RELAXED);      /* two threads ask */
    m->g.cmd = cmd;
    m->g.version = 1;
}

static void put(msg_t *m, int type, const void *d, int len) {
    struct nlattr *a = (struct nlattr *)((char *)&m->n + NLMSG_ALIGN(m->n.nlmsg_len));
    a->nla_type = (uint16_t)type;
    a->nla_len = (uint16_t)(NLA_HDRLEN + len);
    if (len) memcpy((char *)a + NLA_HDRLEN, d, (size_t)len);
    m->n.nlmsg_len = NLMSG_ALIGN(m->n.nlmsg_len) + NLA_ALIGN(a->nla_len);
}
static void put32(msg_t *m, int type, uint32_t v) { put(m, type, &v, 4); }

static int open_netlink(void) {
    const int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK };
    if (fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

/* Sends and waits for the kernel's verdict, 0 or a negative errno; got sees each reply before it */
/* A request and its answer, waiting at most ms for each reply */
static int ask_within(int fd, msg_t *m, void (*got)(struct nlmsghdr *, void *), void *arg, int ms) {
    uint32_t buf[8192];
    if (send(fd, m, m->n.nlmsg_len, 0) < 0) return -errno;
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, ms) <= 0) return -ETIMEDOUT;
        const ssize_t got_n = recv(fd, buf, sizeof buf, 0);
        if (got_n < 0) return -errno;
        unsigned n = (unsigned)got_n;           /* NLMSG_OK compares it with the header's unsigned length */
        for (struct nlmsghdr *h = (void *)buf; NLMSG_OK(h, n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_seq != m->n.nlmsg_seq) continue;
            if (h->nlmsg_type == NLMSG_ERROR) return ((struct nlmsgerr *)NLMSG_DATA(h))->error;
            if (h->nlmsg_type == NLMSG_DONE) return 0;      /* the end of a dump */
            if (got) got(h, arg);
        }
    }
}

static int ask(int fd, msg_t *m, void (*got)(struct nlmsghdr *, void *), void *arg) { return ask_within(fd, m, got, arg, 3000); }

static void on_family(struct nlmsghdr *h, void *id) {
    EACH_ATTR(a, h)
        if ((a->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID) memcpy(id, DATA(a), 2);
}
static uint16_t family(const char *name) {
    msg_t m;
    uint16_t id = 0;
    start(&m, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
    put(&m, CTRL_ATTR_FAMILY_NAME, name, (int)strlen(name) + 1);
    return ask(g.cmd, &m, on_family, &id) ? 0 : id;
}

static int set_type_on(int fd, uint32_t type) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_SET_INTERFACE);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    put32(&m, NL80211_ATTR_IFTYPE, type);
    return ask(fd, &m, NULL, NULL) ? -1 : 0;
}
static int set_type(uint32_t type) { return set_type_on(g.cmd, type); }

static void stop_ap_on(int fd) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_STOP_AP);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    ask(fd, &m, NULL, NULL);
}

/* The interface as it was before the listening: no access point, down, a station, its own address. fd: a netlink
 * socket. -1: not a station again */
static int give_interface(int fd) {
    stop_ap_on(fd);
    const int rc = interface_down() || set_type_on(fd, NL80211_IFTYPE_STATION) ? -1 : 0;
    restore_interface();
    return rc;
}

/* The hidden AP: a beacon with an empty SSID, every beacon_tu, WPA2-PSK announced. Owned by g.cmd: the kernel stops
 * it when that socket closes, a crash included */
static int access_point(const uint8_t uid[6]) {
    static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 }, ext[] = { 50, 4, 0x30, 0x48, 0x60, 0x6c },
                         rsn[] = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };
    uint8_t head[64] = { 0x80, 0 }, tail[sizeof ext + sizeof rsn];
    int h = 4;
    memset(head + h, 0xff, 6);                          /* to everyone, from the UID, BSSID the UID */
    memcpy(head + h + 6, uid, 6);
    memcpy(head + h + 12, uid, 6);
    h += 18 + 2 + 8;                                    /* sequence and timestamp: the firmware's */
    head[h++] = TG_BACKPACK_RADIO_BEACON_TU & 0xff;
    head[h++] = TG_BACKPACK_RADIO_BEACON_TU >> 8;
    head[h++] = 0x11;                                   /* ESS, privacy */
    head[h++] = 0;
    head[h++] = 0;                                      /* SSID: hidden, zero length */
    head[h++] = 0;
    memcpy(head + h, rates, sizeof rates);
    h += sizeof rates;
    head[h++] = 3;                                      /* DS parameter: the channel */
    head[h++] = 1;
    head[h++] = (uint8_t)((TG_BACKPACK_RADIO_CHANNEL_MHZ - 2407) / 5);
    memcpy(tail, ext, sizeof ext);
    memcpy(tail + sizeof ext, rsn, sizeof rsn);
    char ssid[16];
    snprintf(ssid, sizeof ssid, "elrs-%02x%02x%02x", uid[3], uid[4], uid[5]);
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_START_AP);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    put(&m, NL80211_ATTR_BEACON_HEAD, head, h);
    put(&m, NL80211_ATTR_BEACON_TAIL, tail, (int)sizeof tail);
    put32(&m, NL80211_ATTR_BEACON_INTERVAL, TG_BACKPACK_RADIO_BEACON_TU);
    put32(&m, NL80211_ATTR_DTIM_PERIOD, 1);
    put(&m, NL80211_ATTR_SSID, ssid, (int)strlen(ssid));
    put32(&m, NL80211_ATTR_HIDDEN_SSID, NL80211_HIDDEN_SSID_ZERO_LEN);
    put32(&m, NL80211_ATTR_AUTH_TYPE, NL80211_AUTHTYPE_OPEN_SYSTEM);
    put(&m, NL80211_ATTR_PRIVACY, NULL, 0);
    put32(&m, NL80211_ATTR_WPA_VERSIONS, NL80211_WPA_VERSION_2);
    put32(&m, NL80211_ATTR_AKM_SUITES, 0x000fac02);                /* PSK */
    put32(&m, NL80211_ATTR_CIPHER_SUITES_PAIRWISE, 0x000fac04);    /* CCMP */
    put32(&m, NL80211_ATTR_CIPHER_SUITE_GROUP, 0x000fac04);
    put32(&m, NL80211_ATTR_WIPHY_FREQ, TG_BACKPACK_RADIO_CHANNEL_MHZ);
    put32(&m, NL80211_ATTR_CHANNEL_WIDTH, NL80211_CHAN_WIDTH_20_NOHT);
    put(&m, NL80211_ATTR_SOCKET_OWNER, NULL, 0);
    return ask(g.cmd, &m, NULL, NULL) ? -1 : 0;
}

/* The action frames that start as ESP-NOW does */
static int subscribe(void) {
    const int fd = open_netlink();
    if (fd < 0) return -1;
    const uint16_t type = 0x00d0;
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_REGISTER_FRAME);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    put(&m, NL80211_ATTR_FRAME_TYPE, &type, 2);
    put(&m, NL80211_ATTR_FRAME_MATCH, "\x7f\x18\xfe\x34", 4);
    if (ask(fd, &m, NULL, NULL) == 0) return fd;
    close(fd);
    return -1;
}

struct npi_reply { uint8_t data[1024]; int n; };

static void on_npi(struct nlmsghdr *h, void *arg) {
    struct npi_reply *r = arg;
    EACH_ATTR(a, h)
        if ((a->nla_type & NLA_TYPE_MASK) == NPI_REPLY && LEN(a) <= (int)sizeof r->data) memcpy(r->data, DATA(a), (size_t)(r->n = LEN(a)));
}

/* The reply: header, status, the words */
static int chip_read(void *ctx, uint32_t addr, uint8_t *out, int words) {
    (void)ctx;
    for (int done = 0; done < words; ) {
        const int want = words - done < TG_BACKPACK_RADIO_READ_WORDS ? words - done : TG_BACKPACK_RADIO_READ_WORDS;
        const uint32_t at = addr + 4u * (uint32_t)done;
        const uint8_t data[10] = { NPI_TO_CHIP, TG_BACKPACK_RADIO_NPI_READ, 6, 0, TG_BACKPACK_RADIO_NPI_ANY_ADDRESS,
                                   (uint8_t)at, (uint8_t)(at >> 8), (uint8_t)(at >> 16), (uint8_t)(at >> 24), (uint8_t)want };
        static struct npi_reply r;
        r.n = 0;
        msg_t m;
        start(&m, g.npi, NPI_CMD);
        put32(&m, NPI_IFINDEX, (uint32_t)g.ifindex);
        put(&m, NPI_DATA, data, sizeof data);
        if (ask(g.cmd, &m, on_npi, &r) || r.n < 8 + 4 * want || r.data[0] != NPI_FROM_CHIP || r.data[1] != TG_BACKPACK_RADIO_NPI_READ ||
            r.data[4] || r.data[5] || r.data[6] || r.data[7])
            return -1;
        memcpy(out + 4 * done, r.data + r.n - 4 * want, (size_t)(4 * want));
        done += want;
    }
    return 0;
}

/* ---- the whole ---- */

static int listen_up(const uint8_t uid[6], char *err, size_t n) {
    const char *what;
    memcpy(g.uid, uid, 6);
    if (find_interface()) what = "no Wi-Fi interface";
    else if ((g.cmd = open_netlink()) < 0 || !(g.nl80211 = family("nl80211")) || !(g.npi = family(TG_BACKPACK_RADIO_NPI_FAMILY)))
        what = "no netlink to the driver";
    else if (interface_up(uid)) what = "cannot bring the interface up";
    else if (access_point(uid)) what = "cannot hold channel 1";
    else if ((g.events = subscribe()) < 0) what = "cannot register for the frames";
    else if (ring_open(&g.ring, uid, chip_read, NULL)) what = "cannot read the Wi-Fi chip";
    else {
        const int tx = open_netlink();
        pthread_mutex_lock(&g.tx_lock);
        g.tx = tx;
        pthread_mutex_unlock(&g.tx_lock);
        return 0;
    }
    snprintf(err, n, "%s", what);
    return -1;
}

/* ---- giving the radio to another Wi-Fi ---- */

/* How long to wait for Network's state lock, which it holds only to read or write its state file */
#define NETWORK_WAIT_MS 2000

/* How long a start or a stop waits for a recovery under way in another process: unloading and loading the driver */
#define RECOVERY_WAIT_MS 5000

static int g_handed;                    /* handed over, once a listening */
static volatile int g_guard_stop;
static pthread_t g_guard;
static int g_guarding;

/* At once and without unloading anything, from any thread, on its own netlink socket fd (the main thread may be
 * waiting on g.cmd for the chip): no more sending, no frames registered, the access point stopped (which also ends
 * g.cmd's ownership of it, so closing g.cmd later stops nobody's), and while no hostapd or wpa_supplicant runs yet,
 * the interface down, a station, its own address. The copy of the driver stays loaded, the mark with it; the other
 * Wi-Fi runs on it. radio_close leaves the rest */
static void hand_over(int fd) {
    if (__atomic_exchange_n(&g_handed, 1, __ATOMIC_ACQ_REL)) return;
    pthread_mutex_lock(&g.tx_lock);
    if (g.tx >= 0) close(g.tx);
    g.tx = -1;
    pthread_mutex_unlock(&g.tx_lock);
    const int events = __atomic_exchange_n(&g.events, -1, __ATOMIC_ACQ_REL);
    if (events >= 0) close(events);
    if (fd < 0 || !g.ifindex) return;
    if (daemons()) stop_ap_on(fd);
    else give_interface(fd);
}

static void watch(int in, const char *dir) { inotify_add_watch(in, dir, IN_CREATE | IN_MOVED_TO | IN_ONLYDIR); }

/* Watches for another Wi-Fi apart from the loop, which can wait 3 s on the chip: the network mod's state file the
 * moment it is published (it writes a temporary file and links or renames it), and hostapd or wpa_supplicant every
 * guard_ms. Its run directory may not exist yet: the run root is watched for it */
static void *guard(void *arg) {
    (void)arg;
    char net[260], root[220];
    snprintf(root, sizeof root, "%s/..", g.run);
    netmod_dir(g.run, net, sizeof net);
    const int fd = open_netlink(), in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (in >= 0) { watch(in, root); watch(in, net); }
    while (!g_guard_stop) {
        struct pollfd p = { in, POLLIN, 0 };
        if (poll(&p, in >= 0 ? 1 : 0, TG_BACKPACK_RADIO_GUARD_MS) > 0) {
            char buf[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
            while (read(in, buf, sizeof buf) > 0) {}
            watch(in, net);                         /* again: it may just have been created */
        }
        if (!g_guard_stop && taken()) { hand_over(fd); break; }
    }
    if (in >= 0) close(in);
    if (fd >= 0) close(fd);
    return NULL;
}

static void guard_stop(void) {
    if (!g_guarding) return;
    g_guard_stop = 1;
    pthread_join(g_guard, NULL);
    g_guarding = 0;
}

int radio_open(const uint8_t uid[6], const char *run, char *err, size_t n) {
    snprintf(g.run, sizeof g.run, "%s", run);
    if (not_free()) return RADIO_BUSY;
    if (owner_take(run, RECOVERY_WAIT_MS)) { snprintf(err, n, "cannot take the radio's lock"); return -1; }
    /* Network waits for its lock while the driver is swapped and the access point comes up, then finds it handed over */
    if (netmod_hold(run, NETWORK_WAIT_MS)) { owner_give(); return RADIO_BUSY; }
    if (taken()) { netmod_release(); owner_give(); return RADIO_BUSY; }   /* one may have started before */
    if (load(run, err, n)) { netmod_release(); owner_give(); return -1; }
    g_handed = 0;
    if (listen_up(uid, err, n) == 0) {
        g_guard_stop = 0;
        g_guarding = pthread_create(&g_guard, NULL, guard, NULL) == 0;
        netmod_release();                /* the guard watches from here on */
        return 0;
    }
    netmod_release();
    radio_close();
    return -1;
}

/* The interface is there and up: someone else's `network down` (Network's, after its crash) brings it down, and the
 * chip then hears nothing while the mod would say Ready */
static int interface_running(void) {
    if (!if_nametoindex(g.ifname)) return 0;
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return 1;                        /* cannot tell: not a reason to stop */
    struct ifreq r;
    memset(&r, 0, sizeof r);
    snprintf(r.ifr_name, IFNAMSIZ, "%s", g.ifname);
    const int up = ioctl(s, SIOCGIFFLAGS, &r) != 0 || (r.ifr_flags & IFF_UP);
    close(s);
    return up;
}

int radio_receive(uint8_t *frame, int ms) {
    if (__atomic_load_n(&g_handed, __ATOMIC_ACQUIRE)) return RADIO_BUSY;
    const long long now = mono_ms();
    if (now - g.checked >= CHECK_MS) {
        g.checked = now;
        if (taken()) return RADIO_BUSY;
        if (!interface_running()) return -1;
    }
    const int n = ring_next(&g.ring, frame);
    if (n == 0) usleep(1000u * (unsigned)(ms < TG_BACKPACK_RADIO_POLL_MS ? ms : TG_BACKPACK_RADIO_POLL_MS));
    return n;
}

/* A frame goes every 20 ms: a chip that stalls must not hold tx_lock, and radio_close with it, for long */
#define SEND_WAIT_MS 100

static int g_broadcast;

void radio_address(int broadcast) { __atomic_store_n(&g_broadcast, broadcast ? 1 : 0, __ATOMIC_RELEASE); }

int radio_send(const uint8_t *msp, size_t n) { return radio_send_to(msp, n, __atomic_load_n(&g_broadcast, __ATOMIC_ACQUIRE)); }

int radio_send_to(const uint8_t *msp, size_t n, int broadcast) {
    static const uint8_t everyone[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t frame[RING_FRAME];
    const size_t len = espnow_frame(frame, sizeof frame, broadcast ? everyone : g.uid, g.uid, msp, n);
    if (!len) return -1;
    msg_t m;
    int rc = -1;
    pthread_mutex_lock(&g.tx_lock);
    if (g.tx >= 0) {
        start(&m, g.nl80211, NL80211_CMD_FRAME);
        put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
        put32(&m, NL80211_ATTR_WIPHY_FREQ, TG_BACKPACK_RADIO_CHANNEL_MHZ);
        put(&m, NL80211_ATTR_FRAME, frame, (int)len);
        put(&m, NL80211_ATTR_DONT_WAIT_FOR_ACK, NULL, 0);   /* an acknowledgement says only that the chip heard */
        rc = ask_within(g.tx, &m, NULL, NULL, SEND_WAIT_MS) ? -1 : 0;
    }
    pthread_mutex_unlock(&g.tx_lock);
    return rc;
}

/* Two ways. Another Wi-Fi wants the radio (it runs, or the network mod's link is starting): handed over as above,
 * nothing unloaded. Nobody: the access point stopped, the interface a station with its own address, the copy
 * unloaded and DJI's driver back if it was there */
int radio_close(void) {
    guard_stop();
    /* A Network in the middle of its up or down: another Wi-Fi, as far as unloading goes */
    const int held = netmod_hold(g.run, NETWORK_WAIT_MS) == 0;
    const int other = !held || __atomic_load_n(&g_handed, __ATOMIC_ACQUIRE) || taken();
    int rc = 0;
    if (other) hand_over(g.cmd);
    pthread_mutex_lock(&g.tx_lock);
    if (g.tx >= 0) close(g.tx);
    g.tx = -1;
    pthread_mutex_unlock(&g.tx_lock);
    const int events = __atomic_exchange_n(&g.events, -1, __ATOMIC_ACQ_REL);
    if (events >= 0) close(events);
    if (!other && g.cmd >= 0 && g.ifindex && give_interface(g.cmd)) rc = -1;
    if (g.cmd >= 0) close(g.cmd);
    g.cmd = -1;
    /* Another Wi-Fi runs on this driver, or is about to: unloading it would cut that Wi-Fi off */
    if (g.loaded && !other) unload(g.had_stock);
    g.loaded = g.has_mac = 0;
    g.ifname[0] = 0;
    netmod_release();
    owner_give();
    return rc;
}

/* What a run left changed: it died (a crash, SIGKILL after the 10 s of `down`), could not give the radio back, or
 * ended while another Wi-Fi ran on the copy of the driver. Given back as radio_close does, under both locks */
int radio_recover(const char *run, int patient) {
    snprintf(g.run, sizeof g.run, "%s", run);
    if (owner_take(run, patient ? 0 : RECOVERY_WAIT_MS)) return RADIO_BUSY;     /* a run listens, or recovers */
    if (!owner_marked()) { owner_give(); return 0; }
    owner_record_t r;
    owner_record_load(run, &r);
    memcpy(g.mac, r.mac, 6);
    g.has_mac = r.has_mac;
    const int there = look_for_interface() == 0;
    /* free: also once Network's lock is held, so that it does not start meanwhile */
    const int free_now = !(patient ? not_free() : taken()) && netmod_hold(run, NETWORK_WAIT_MS) == 0 && !taken();
    const owner_left_t left = owner_left(free_now, netmod_active(run) && !daemons(), !there || own_address());
    int rc = left == LEFT_ALL ? 0 : RADIO_BUSY;
    if (left != LEFT_WAIT && there && (g.cmd = open_netlink()) >= 0) {
        if ((g.nl80211 = family("nl80211")) && give_interface(g.cmd) && left == LEFT_ALL) rc = -1;
        close(g.cmd);
        g.cmd = -1;
    }
    if (left == LEFT_ALL && unload(r.stock)) rc = -1;
    g.ifname[0] = 0;
    g.has_mac = 0;
    netmod_release();
    owner_give();
    return rc;
}

/* ---- diagnosis (test T1): what the chip offers, and whether an interface of our own can send ---- */

static const char *iftype_name(int t) {
    static const char *const names[] = { "unspecified", "IBSS", "managed", "AP", "AP/VLAN", "WDS", "monitor", "mesh point",
                                         "P2P-client", "P2P-GO", "P2P-device", "OCB", "NAN" };
    return t >= 0 && t < (int)(sizeof names / sizeof *names) ? names[t] : "?";
}

static void print_types(FILE *out, const struct nlattr *a) {
    EACH(t, DATA(a), LEN(a)) fprintf(out, " %s", iftype_name(t->nla_type & NLA_TYPE_MASK));
    fputc('\n', out);
}

static void on_wiphy(struct nlmsghdr *h, void *arg) {
    FILE *out = arg;
    EACH_ATTR(a, h) {
        const int type = a->nla_type & NLA_TYPE_MASK;
        if (type == NL80211_ATTR_WIPHY_NAME) {     /* a split dump names the wiphy in each of its parts: once is enough */
            static char last[32];
            char name[32];
            snprintf(name, sizeof name, "%.*s", LEN(a), (const char *)DATA(a));
            if (strcmp(name, last)) fprintf(out, "wiphy %s\n", name);
            snprintf(last, sizeof last, "%s", name);
        }
        else if (type == NL80211_ATTR_SUPPORTED_IFTYPES) { fprintf(out, "  modes:"); print_types(out, a); }
        else if (type == NL80211_ATTR_SOFTWARE_IFTYPES) { fprintf(out, "  software modes:"); print_types(out, a); }
        else if (type == NL80211_ATTR_INTERFACE_COMBINATIONS) {
            EACH(c, DATA(a), LEN(a)) {
                fprintf(out, "  combination:");
                EACH(f, DATA(c), LEN(c)) {
                    const int ft = f->nla_type & NLA_TYPE_MASK;
                    if (ft == NL80211_IFACE_COMB_LIMITS)
                        EACH(l, DATA(f), LEN(f)) {
                            unsigned max = 0;
                            fprintf(out, " #{");
                            EACH(x, DATA(l), LEN(l)) {
                                if ((x->nla_type & NLA_TYPE_MASK) == NL80211_IFACE_LIMIT_MAX && LEN(x) >= 4) memcpy(&max, DATA(x), 4);
                                if ((x->nla_type & NLA_TYPE_MASK) == NL80211_IFACE_LIMIT_TYPES)
                                    EACH(t, DATA(x), LEN(x)) fprintf(out, " %s", iftype_name(t->nla_type & NLA_TYPE_MASK));
                            }
                            fprintf(out, " } <= %u,", max);
                        }
                    else if (LEN(f) >= 4 && (ft == NL80211_IFACE_COMB_MAXNUM || ft == NL80211_IFACE_COMB_NUM_CHANNELS)) {
                        unsigned v;
                        memcpy(&v, DATA(f), 4);
                        fprintf(out, " %s <= %u", ft == NL80211_IFACE_COMB_MAXNUM ? "total" : "#channels", v);
                    }
                }
                fputc('\n', out);
            }
        } else if (type == NL80211_ATTR_TX_FRAME_TYPES) {
            EACH(t, DATA(a), LEN(a)) {
                int action = 0;
                EACH(f, DATA(t), LEN(t)) if (LEN(f) >= 2 && *(uint16_t *)DATA(f) == 0x00d0) action = 1;
                fprintf(out, "  sends action frames (0xd0) as %s: %s\n", iftype_name(t->nla_type & NLA_TYPE_MASK), action ? "yes" : "no");
            }
        }
    }
}

int radio_phy(FILE *out) {
    if ((g.cmd = open_netlink()) < 0 || !(g.nl80211 = family("nl80211"))) { fprintf(out, "no nl80211\n"); return 1; }
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_GET_WIPHY);
    m.n.nlmsg_flags |= NLM_F_DUMP;
    put(&m, NL80211_ATTR_SPLIT_WIPHY_DUMP, NULL, 0);
    const int rc = ask(g.cmd, &m, on_wiphy, out);
    close(g.cmd);
    g.cmd = -1;
    if (rc) fprintf(out, "GET_WIPHY: %s\n", strerror(-rc));
    return rc ? 1 : 0;
}

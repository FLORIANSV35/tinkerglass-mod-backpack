// SPDX-License-Identifier: AGPL-3.0-or-later
/* DJI's driver, from a copy that does not log: at its level it writes three kernel lines for each command, the
 * goggles keep the kernel log on flash, and listening is hundreds of commands a second. The interface takes the UID as its MAC, so the chip acknowledges the radio's frames,
 * and a P2P device holds channel 1. No frame reaches Linux that way: they are read from the chip's memory
 * (ring.c), with the driver's factory command that reads a register, which takes any address. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "driver.h"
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
    int cmd, events[2];                 /* netlink for commands; the registrations on the interface and the P2P device */
    uint16_t nl80211, npi;
    int ifindex, loaded, had_stock;
    char ifname[IFNAMSIZ];
    uint8_t mac[6];                     /* the interface's before the UID */
    int has_mac;
    uint64_t wdev;                      /* the P2P device */
    long long renew, checked;
    int refused;                        /* renewals of the channel in a row that failed */
    uint32_t seq;
    ring_t ring;
    char run[200];
} g = { .cmd = -1, .events = { -1, -1 } };

static long long mono_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* A Wi-Fi network runs on the interface, DJI's or the network mod's, while either of these does */
static int daemons(void) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    int found = 0;
    for (struct dirent *e; !found && (e = readdir(d)); ) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char path[280], name[32] = { 0 };
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        const ssize_t k = read(fd, name, sizeof name - 1);
        close(fd);
        name[k > 0 ? k : 0] = 0;
        found = !strcmp(name, "hostapd\n") || !strcmp(name, "wpa_supplicant\n");
    }
    closedir(d);
    return found;
}

/* Also while the network mod's link is coming up, before its daemons run: the radio is given back first */
static int taken(void) { return daemons() || owner_network(g.run); }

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

/* The board file the driver reads as it loads: created as the network mod creates it, only when missing */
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

static int load(const char *run, char *err, size_t n) {
    char copy[256];
    snprintf(copy, sizeof copy, "%s/" TG_BACKPACK_RADIO_MODULE_COPY, run);
    if (driver_patch(TG_BACKPACK_RADIO_MODULE, copy, TG_BACKPACK_RADIO_MODULE_SIZE, TG_BACKPACK_RADIO_LOG_LEVEL_OFFSET,
                     TG_BACKPACK_RADIO_LOG_LEVEL_WAS, TG_BACKPACK_RADIO_LOG_LEVEL_NOW, err, n))
        return -1;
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
            else if (insert(copy, 0))
                snprintf(err, n, "the changed driver was refused: %s", strerror(errno));
            else {
                g.loaded = 1;
                rc = 0;
            }
            if (rc) {                       /* no copy is loaded: an earlier crash's went above */
                owner_mark(0);
                if (g.had_stock) insert(TG_BACKPACK_RADIO_MODULE, 1);
            }
        }
    }
    unlink(copy);
    return rc;
}

static volatile sig_atomic_t g_cancel;
void radio_cancel(void) { g_cancel = 1; }

static int find_interface(void) {
    for (long long end = mono_ms() + TG_BACKPACK_RADIO_IFACE_WAIT_MS; mono_ms() < end && !g_cancel; usleep(100000)) {
        for (int i = 0; i < 4; i++) {
            char p[96];
            snprintf(g.ifname, sizeof g.ifname, TG_BACKPACK_RADIO_INTERFACE_PREFIX "%d", i);
            snprintf(p, sizeof p, "/sys/class/net/%s/phy80211", g.ifname);
            if (access(p, F_OK) == 0 && (g.ifindex = (int)if_nametoindex(g.ifname))) return 0;
        }
    }
    return -1;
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

/* down, the UID as its address, up */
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
    memset(&r.ifr_ifru, 0, sizeof r.ifr_ifru);
    r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(r.ifr_hwaddr.sa_data, uid, 6);
    if (!rc) rc = ioctl(s, SIOCSIFHWADDR, &r);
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
    m->n.nlmsg_seq = ++g.seq;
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
static int ask(int fd, msg_t *m, void (*got)(struct nlmsghdr *, void *), void *arg) {
    static uint32_t buf[8192];
    if (send(fd, m, m->n.nlmsg_len, 0) < 0) return -errno;
    for (;;) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 3000) <= 0) return -ETIMEDOUT;
        int n = (int)recv(fd, buf, sizeof buf, 0);
        if (n < 0) return -errno;
        for (struct nlmsghdr *h = (void *)buf; NLMSG_OK(h, n); h = NLMSG_NEXT(h, n)) {
            if (h->nlmsg_seq != m->n.nlmsg_seq) continue;
            if (h->nlmsg_type == NLMSG_ERROR) return ((struct nlmsgerr *)NLMSG_DATA(h))->error;
            if (got) got(h, arg);
        }
    }
}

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

static void on_wdev(struct nlmsghdr *h, void *arg) {
    (void)arg;
    EACH_ATTR(a, h)
        if ((a->nla_type & NLA_TYPE_MASK) == NL80211_ATTR_WDEV) memcpy(&g.wdev, DATA(a), 8);
}

/* A P2P device of our own: the only kind that may stay on a channel while nothing is associated. The kernel
 * removes it when the socket closes */
static int p2p_device(const uint8_t uid[6]) {
    char path[96];
    unsigned phy = 0;
    snprintf(path, sizeof path, "/sys/class/net/%s/phy80211/index", g.ifname);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    const int read_ok = fscanf(f, "%u", &phy) == 1;
    fclose(f);
    if (!read_ok) return -1;
    uint8_t mac[6];
    memcpy(mac, uid, 6);
    mac[0] |= 2;                                                /* its own, locally administered */
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_NEW_INTERFACE);
    put32(&m, NL80211_ATTR_WIPHY, phy);
    put(&m, NL80211_ATTR_IFNAME, "p2p-elrs", 9);
    put32(&m, NL80211_ATTR_IFTYPE, NL80211_IFTYPE_P2P_DEVICE);
    put(&m, NL80211_ATTR_MAC, mac, 6);
    put(&m, NL80211_ATTR_SOCKET_OWNER, NULL, 0);
    g.wdev = 0;
    if (ask(g.cmd, &m, on_wdev, NULL) || !g.wdev) return -1;
    start(&m, g.nl80211, NL80211_CMD_START_P2P_DEVICE);
    put(&m, NL80211_ATTR_WDEV, &g.wdev, 8);
    return ask(g.cmd, &m, NULL, NULL) ? -1 : 0;
}

static int stay_on_channel(void) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_REMAIN_ON_CHANNEL);
    put(&m, NL80211_ATTR_WDEV, &g.wdev, 8);
    put32(&m, NL80211_ATTR_WIPHY_FREQ, TG_BACKPACK_RADIO_CHANNEL_MHZ);
    put32(&m, NL80211_ATTR_DURATION, TG_BACKPACK_RADIO_LISTEN_MS);
    return ask(g.cmd, &m, NULL, NULL);
}

/* The action frames that start as ESP-NOW does, on the interface or on the P2P device */
static int subscribe(int on_p2p) {
    const int fd = open_netlink();
    if (fd < 0) return -1;
    const uint16_t type = 0x00d0;
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_REGISTER_FRAME);
    if (on_p2p) put(&m, NL80211_ATTR_WDEV, &g.wdev, 8); else put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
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
    if (find_interface()) what = "no Wi-Fi interface";
    else if (interface_up(uid)) what = "cannot bring the interface up";
    else if ((g.cmd = open_netlink()) < 0 || !(g.nl80211 = family("nl80211")) || !(g.npi = family(TG_BACKPACK_RADIO_NPI_FAMILY)))
        what = "no netlink to the driver";
    else if (p2p_device(uid)) what = "cannot make a P2P device";
    else if (stay_on_channel()) what = "cannot listen on channel 1";
    else if ((g.events[0] = subscribe(0)) < 0) what = "cannot register for the frames";
    else {
        g.events[1] = subscribe(1);
        if (ring_open(&g.ring, uid, chip_read, NULL)) what = "cannot read the Wi-Fi chip";
        else {
            g.renew = mono_ms() + TG_BACKPACK_RADIO_RENEW_MS;
            g.refused = 0;
            return 0;
        }
    }
    snprintf(err, n, "%s", what);
    return -1;
}

int radio_open(const uint8_t uid[6], const char *run, char *err, size_t n) {
    snprintf(g.run, sizeof g.run, "%s", run);
    if (taken()) return RADIO_BUSY;
    if (owner_take(run)) { snprintf(err, n, "cannot take the radio's lock"); return -1; }
    if (taken()) { owner_give(); return RADIO_BUSY; }   /* one may have started before the lock was held */
    if (load(run, err, n)) { owner_give(); return -1; }
    if (listen_up(uid, err, n) == 0) return 0;
    radio_close();
    return -1;
}

int radio_receive(uint8_t *frame, int ms) {
    const long long now = mono_ms();
    if (now - g.checked >= CHECK_MS) {
        g.checked = now;
        if (taken()) return RADIO_BUSY;
        if (!if_nametoindex(g.ifname)) return -1;
    }
    if (now >= g.renew) {
        g.refused = stay_on_channel() ? g.refused + 1 : 0;      /* refused while the last one still runs */
        if (g.refused > 10) return -1;
        g.renew = now + (g.refused ? CHECK_MS : TG_BACKPACK_RADIO_RENEW_MS);
    }
    const int n = ring_next(&g.ring, frame);
    if (n == 0) usleep(1000u * (unsigned)(ms < TG_BACKPACK_RADIO_POLL_MS ? ms : TG_BACKPACK_RADIO_POLL_MS));
    return n;
}

void radio_close(void) {
    const int other = daemons();
    int *const fds[] = { &g.events[0], &g.events[1], &g.cmd };
    for (size_t i = 0; i < sizeof fds / sizeof *fds; i++) {
        if (*fds[i] >= 0) close(*fds[i]);
        *fds[i] = -1;
    }
    /* Another Wi-Fi already runs on this driver: unloading it would cut that Wi-Fi off */
    if (!other && g.ifname[0]) restore_interface();
    if (g.loaded && !other && remove_module(TG_BACKPACK_RADIO_MODULE_NAME) == 0) {
        owner_mark(0);                          /* the copy and its address are gone with it */
        if (g.had_stock) insert(TG_BACKPACK_RADIO_MODULE, 1);
    }
    g.loaded = g.has_mac = 0;
    g.ifname[0] = 0;
    owner_give();
}

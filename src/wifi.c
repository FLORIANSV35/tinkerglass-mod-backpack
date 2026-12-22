// SPDX-License-Identifier: AGPL-3.0-or-later
/* What wifi.h says, done: kernel modules, the interface's ioctls, nl80211 and the driver's factory command. No
 * decision is taken here, those are radio.c's: this file is the part a test on a PC replaces. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "clock.h"
#include "driver.h"
#include "owner.h"
#include "tg_backpack_contract.h"
#include "wifi.h"

#define NPI_CMD 1               /* the driver's SPRDWL_NL family: command and attributes */
#define NPI_IFINDEX 1
#define NPI_DATA 2
#define NPI_REPLY 3
#define NPI_TO_CHIP 1           /* the factory message's header: direction, command, payload length */
#define NPI_FROM_CHIP 2

static struct {
    uint16_t nl80211, npi;              /* the families */
    int ifindex;
    char ifname[IFNAMSIZ];
    uint32_t seq;
} g;

int wifi_daemons(void) {
    static const char *const names[] = { "hostapd", "wpa_supplicant", NULL };
    return owner_process(names);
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
        nap_ms(100);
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
 * flash at each start; on a file in run/ where there is no such memory, or a policy (EPERM, EACCES: SELinux, say) does
 * not let a driver be loaded from it. Any other refusal is of the driver itself, and a file would meet it too. -1 with
 * err said, or else errno */
static int insert_copy(const char *run, const driver_word_t *words, size_t count, char *err, size_t n) {
    const int mem = (int)syscall(__NR_memfd_create, "backpack-wifi.ko", 1u /* MFD_CLOEXEC */);
    if (mem >= 0) {
        if (driver_patch_fd(TG_BACKPACK_RADIO_MODULE, mem, TG_BACKPACK_RADIO_MODULE_SIZE, words, count, err, n)) {
            close(mem);
            return -1;
        }
        const int rc = insert_fd(mem), e = errno;
        close(mem);
        if (!rc) return 0;
        if (e != EPERM && e != EACCES) { errno = e; return -1; }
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

int wifi_driver_loaded(void) { return module_loaded(TG_BACKPACK_RADIO_MODULE_NAME); }

int wifi_driver_fits(void) {
    struct stat st;
    return stat(TG_BACKPACK_RADIO_MODULE, &st) == 0 && (size_t)st.st_size == TG_BACKPACK_RADIO_MODULE_SIZE;
}

int wifi_driver_prepare(void) {
    board_ini();
    return module_loaded(TG_BACKPACK_RADIO_MODULE_DEP_NAME) || !insert(TG_BACKPACK_RADIO_MODULE_DEP, 1) ? 0 : -1;
}

int wifi_driver_remove(void) { return remove_module(TG_BACKPACK_RADIO_MODULE_NAME); }
int wifi_driver_stock(void) { return insert(TG_BACKPACK_RADIO_MODULE, 1); }

int wifi_driver_copy(const char *run, char *err, size_t n) {
    /* the log level; and the netdev_info calls of sprdwl_cfg80211_mgmt_tx and sprdwl_report_mgmt_tx_status, which
     * log every frame sent whatever the level: each call a no-op, its relocation none, so the loader leaves it */
    static const driver_word_t words[] = {
        { TG_BACKPACK_RADIO_LOG_LEVEL_OFFSET, TG_BACKPACK_RADIO_LOG_LEVEL_WAS, TG_BACKPACK_RADIO_LOG_LEVEL_NOW },
        { TG_BACKPACK_RADIO_TX_LOG_CALL, TG_BACKPACK_RADIO_CALL_WAS, TG_BACKPACK_RADIO_CALL_NOW },
        { TG_BACKPACK_RADIO_TX_STATUS_LOG_CALL, TG_BACKPACK_RADIO_CALL_WAS, TG_BACKPACK_RADIO_CALL_NOW },
        { TG_BACKPACK_RADIO_TX_LOG_RELOC, TG_BACKPACK_RADIO_RELOC_WAS, TG_BACKPACK_RADIO_RELOC_NOW },
        { TG_BACKPACK_RADIO_TX_STATUS_LOG_RELOC, TG_BACKPACK_RADIO_RELOC_WAS, TG_BACKPACK_RADIO_RELOC_NOW },
    };
    *err = 0;
    const int rc = insert_copy(run, words, sizeof words / sizeof *words, err, n);
    if (rc && !*err) snprintf(err, n, "the changed driver was refused: %s", strerror(errno));
    return rc ? -1 : 0;
}

/* ---- the interface ---- */

int wifi_look(void) {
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

int wifi_there(void) { return g.ifindex != 0; }

/* An ioctl on the interface; 0, or -1 */
static int interface(unsigned long what, struct ifreq *r) {
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    snprintf(r->ifr_name, IFNAMSIZ, "%s", g.ifname);
    const int rc = ioctl(s, what, r);
    close(s);
    return rc ? -1 : 0;
}

int wifi_up(int up) {
    struct ifreq r;
    memset(&r, 0, sizeof r);
    if (interface(SIOCGIFFLAGS, &r)) return -1;
    r.ifr_flags = (short)(up ? r.ifr_flags | IFF_UP : r.ifr_flags & ~IFF_UP);
    return interface(SIOCSIFFLAGS, &r);
}

int wifi_running(void) {
    if (!if_nametoindex(g.ifname)) return 0;
    struct ifreq r;
    memset(&r, 0, sizeof r);
    return interface(SIOCGIFFLAGS, &r) || (r.ifr_flags & IFF_UP);       /* cannot tell: not a reason to stop */
}

int wifi_address(uint8_t mac[6]) {
    struct ifreq r;
    memset(&r, 0, sizeof r);
    if (interface(SIOCGIFHWADDR, &r)) return -1;
    memcpy(mac, r.ifr_hwaddr.sa_data, 6);
    return 0;
}

int wifi_set_address(const uint8_t mac[6]) {
    struct ifreq r;
    memset(&r, 0, sizeof r);
    r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
    memcpy(r.ifr_hwaddr.sa_data, mac, 6);
    return interface(SIOCSIFHWADDR, &r);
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

int wifi_socket(void) {
    const int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    struct sockaddr_nl a = { .nl_family = AF_NETLINK };
    if (fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

/* Sends and waits for the kernel's verdict, 0 or a negative errno, at most ms for each reply; got sees each before it */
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
static uint16_t family(int fd, const char *name) {
    msg_t m;
    uint16_t id = 0;
    start(&m, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
    put(&m, CTRL_ATTR_FAMILY_NAME, name, (int)strlen(name) + 1);
    return ask(fd, &m, on_family, &id) ? 0 : id;
}

static int set_type(int fd, uint32_t type) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_SET_INTERFACE);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    put32(&m, NL80211_ATTR_IFTYPE, type);
    return ask(fd, &m, NULL, NULL) ? -1 : 0;
}

void wifi_ap_stop(int fd) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_STOP_AP);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    ask(fd, &m, NULL, NULL);
}

int wifi_families(int fd, int chip) {
    g.nl80211 = family(fd, "nl80211");
    if (chip) g.npi = family(fd, TG_BACKPACK_RADIO_NPI_FAMILY);
    return g.nl80211 && (!chip || g.npi) ? 0 : -1;
}

int wifi_station(int fd) { return set_type(fd, NL80211_IFTYPE_STATION); }
int wifi_ap(int fd) { return set_type(fd, NL80211_IFTYPE_AP); }

/* The hidden AP: a beacon with an empty SSID, every beacon_tu, WPA2-PSK announced. Owned by fd: the kernel stops
 * it when that socket closes, a crash included */
int wifi_ap_start(int fd, const uint8_t uid[6]) {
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
    return ask(fd, &m, NULL, NULL) ? -1 : 0;
}

/* The action frames that start as ESP-NOW does */
int wifi_register(void) {
    const int fd = wifi_socket();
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
int wifi_chip_read(void *fd, uint32_t addr, uint8_t *out, int words) {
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
        if (ask(*(const int *)fd, &m, on_npi, &r) || r.n < 8 + 4 * want || r.data[0] != NPI_FROM_CHIP || r.data[1] != TG_BACKPACK_RADIO_NPI_READ ||
            r.data[4] || r.data[5] || r.data[6] || r.data[7])
            return -1;
        memcpy(out + 4 * done, r.data + r.n - 4 * want, (size_t)(4 * want));
        done += want;
    }
    return 0;
}

int wifi_send(int fd, const uint8_t *frame, size_t n, int ms) {
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_FRAME);
    put32(&m, NL80211_ATTR_IFINDEX, (uint32_t)g.ifindex);
    put32(&m, NL80211_ATTR_WIPHY_FREQ, TG_BACKPACK_RADIO_CHANNEL_MHZ);
    put(&m, NL80211_ATTR_FRAME, frame, (int)n);
    put(&m, NL80211_ATTR_DONT_WAIT_FOR_ACK, NULL, 0);   /* an acknowledgement says only that the chip heard */
    return ask_within(fd, &m, NULL, NULL, ms) ? -1 : 0;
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

int wifi_phy(FILE *out) {
    const int fd = wifi_socket();
    if (fd < 0 || !(g.nl80211 = family(fd, "nl80211"))) { fprintf(out, "no nl80211\n"); return 1; }
    msg_t m;
    start(&m, g.nl80211, NL80211_CMD_GET_WIPHY);
    m.n.nlmsg_flags |= NLM_F_DUMP;
    put(&m, NL80211_ATTR_SPLIT_WIPHY_DUMP, NULL, 0);
    const int rc = ask(fd, &m, on_wiphy, out);
    close(fd);
    if (rc) fprintf(out, "GET_WIPHY: %s\n", strerror(-rc));
    return rc ? 1 : 0;
}

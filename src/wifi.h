// SPDX-License-Identifier: AGPL-3.0-or-later
/* The hands on the goggles' Wi-Fi: DJI's driver and its copy, the interface, nl80211 and the chip's memory. Each call
 * does one thing and decides nothing; when and in which order is radio.c's. Tests on a PC put their own wifi.h calls
 * in place of wifi.c. 0 is done and -1 failed unless it says otherwise. fd: a wifi_socket() */
#ifndef BACKPACK_WIFI_H
#define BACKPACK_WIFI_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* 1: hostapd or wpa_supplicant lives, so a Wi-Fi runs on the interface, DJI's or the network mod's */
int wifi_daemons(void);

/* The driver */
int wifi_driver_loaded(void);           /* 1: DJI's or the copy, which have the same name */
int wifi_driver_fits(void);             /* 1: DJI's file is the one the contract's offsets hold for */
int wifi_driver_prepare(void);          /* what it needs before it loads: the board file, cfg80211 */
int wifi_driver_remove(void);           /* also when none is loaded; it may take 2 s while something uses it */
int wifi_driver_stock(void);            /* DJI's own, loaded */
/* The copy that does not log, loaded; run: the mod's run directory. The reason of a failure in err */
int wifi_driver_copy(const char *run, char *err, size_t n);

/* The interface */
int wifi_look(void);                    /* finds the driver's: the calls below mean that one */
int wifi_there(void);                   /* 1: the last wifi_look found it */
int wifi_up(int up);
int wifi_running(void);                 /* 1: there and up, or not known */
int wifi_address(uint8_t mac[6]);
int wifi_set_address(const uint8_t mac[6]);     /* only while it is down */

/* nl80211 */
int wifi_socket(void);                  /* a netlink socket, or -1 */
int wifi_families(int fd, int chip);    /* before the calls below, once a driver is loaded; chip: also for wifi_chip_read */
int wifi_station(int fd);               /* the interface's type, only while it is down */
int wifi_ap(int fd);
int wifi_ap_start(int fd, const uint8_t uid[6]);
void wifi_ap_stop(int fd);
int wifi_register(void);                /* for ESP-NOW frames: a socket that holds the registration, or -1 */
int wifi_send(int fd, const uint8_t *frame, size_t n, int ms);  /* waits at most ms for the driver to take it */

/* words of the chip's memory at addr (ring_read_t); fd: points to the socket */
int wifi_chip_read(void *fd, uint32_t addr, uint8_t *out, int words);

/* radio_phy */
int wifi_phy(FILE *out);
#endif

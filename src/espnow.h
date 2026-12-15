// SPDX-License-Identifier: AGPL-3.0-or-later
/* ExpressLRS over ESP-NOW: the address a bind phrase gives, and what a received 802.11 frame carries. */
#ifndef BACKPACK_ESPNOW_H
#define BACKPACK_ESPNOW_H
#include <stddef.h>
#include <stdint.h>

/* The UID of a bind phrase, as the ExpressLRS firmware builds it: every device bound with it uses it as its
 * MAC address */
void espnow_uid(const char *phrase, uint8_t uid[6]);

/* An 802.11 frame, no FCS. 1: an ESP-NOW frame sent by uid, its payload in *body and *size */
int espnow_body(const uint8_t *frame, size_t n, const uint8_t uid[6], const uint8_t **body, size_t *size);
#endif

// SPDX-License-Identifier: AGPL-3.0-or-later
/* A copy of the goggles' Wi-Fi driver with one word changed: its log level. */
#ifndef BACKPACK_DRIVER_H
#define BACKPACK_DRIVER_H
#include <stddef.h>
#include <stdint.h>

/* src must be size bytes with the word was at offset: dst becomes src with the word now there. 0, or -1 with
 * the reason in err and no dst. src is only read. */
int driver_patch(const char *src, const char *dst, size_t size, size_t offset, uint32_t was, uint32_t now, char *err, size_t n);
#endif

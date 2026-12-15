// SPDX-License-Identifier: AGPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "driver.h"

static int fail(char *err, size_t n, const char *what, const char *path) {
    snprintf(err, n, "%s %s: %s", what, path, errno ? strerror(errno) : "not the expected file");
    return -1;
}

static uint32_t word(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int driver_patch(const char *src, const char *dst, size_t size, size_t offset, uint32_t was, uint32_t now, char *err, size_t n) {
    unlink(dst);
    uint8_t *data = malloc(size + 1);
    errno = 0;
    if (!data || offset + 4 > size) { free(data); return fail(err, n, "cannot patch", src); }
    int fd = open(src, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { free(data); return fail(err, n, "cannot read", src); }
    size_t got = 0;
    for (ssize_t k; got <= size && (k = read(fd, data + got, size + 1 - got)) > 0; ) got += (size_t)k;
    close(fd);
    errno = 0;
    if (got != size || word(data + offset) != was) { free(data); return fail(err, n, "another firmware's", src); }
    for (int i = 0; i < 4; i++) data[offset + i] = (uint8_t)(now >> (8 * i));
    fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int ok = fd >= 0;
    for (size_t put = 0; ok && put < size; ) {
        const ssize_t k = write(fd, data + put, size - put);
        if (k <= 0) ok = 0; else put += (size_t)k;
    }
    if (fd >= 0 && close(fd)) ok = 0;
    free(data);
    if (!ok) { fail(err, n, "cannot write", dst); unlink(dst); return -1; }
    return 0;
}

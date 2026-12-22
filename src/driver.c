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

/* fd: written from where it is, then rewound */
int driver_patch_fd(const char *src, int out, size_t size, const driver_word_t *w, size_t count, char *err, size_t n) {
    uint8_t *data = malloc(size + 1);
    errno = 0;
    int fits = !!data;
    for (size_t i = 0; i < count; i++) fits &= w[i].offset + 4 <= size;
    if (!fits) { free(data); return fail(err, n, "cannot patch", src); }
    int fd = open(src, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { free(data); return fail(err, n, "cannot read", src); }
    size_t got = 0;
    for (ssize_t k; got <= size && (k = read(fd, data + got, size + 1 - got)) > 0; ) got += (size_t)k;
    close(fd);
    errno = 0;
    int same = got == size;
    for (size_t i = 0; same && i < count; i++) same = word(data + w[i].offset) == w[i].was;
    if (!same) { free(data); return fail(err, n, "another firmware's", src); }
    for (size_t i = 0; i < count; i++)
        for (int b = 0; b < 4; b++) data[w[i].offset + b] = (uint8_t)(w[i].now >> (8 * b));
    int ok = 1;
    for (size_t put = 0; ok && put < size; ) {
        const ssize_t k = write(out, data + put, size - put);
        if (k <= 0) ok = 0; else put += (size_t)k;
    }
    free(data);
    if (!ok || lseek(out, 0, SEEK_SET) != 0) return fail(err, n, "cannot write", "the copy");
    return 0;
}

int driver_patch(const char *src, const char *dst, size_t size, const driver_word_t *w, size_t count, char *err, size_t n) {
    unlink(dst);
    const int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return fail(err, n, "cannot write", dst);
    int rc = driver_patch_fd(src, fd, size, w, count, err, n);
    if (close(fd) && !rc) rc = fail(err, n, "cannot write", dst);
    if (rc) unlink(dst);
    return rc;
}

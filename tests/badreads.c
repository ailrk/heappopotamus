/*
 * Preloaded into heappopotamus by tests/badreads.py: the program that is looked at can't be read now and then, as when it
 * ends or lets go of its memory, or a word of it is another one, as when it writes while it is read. BAD says which reads:
 *
 *   fail N SEED FROM     one read in N brings nothing, or only its first half; none before the read FROM
 *   change N SEED FROM   in one read in N a word is another of the same read, a wild one, a small one, or has a bit turned
 *   keys            of what may be the names that a Python class' objects share, how many bits their index has is 73
 *   fields          a list of bytes that is read after its length has a number of 28 bits in it (Java's fields)
 *   type            of what may be V8's maps every third has a type there is none of
 *   grain, grains   two reads of 4 bytes that bring the same number of 20 to 30 (the size of G1's regions): the second brings
 *                   one that can't be, the first two times, or each time
 *   pattern         the third of three reads, each 8 bytes before the last, the first below 0, brings nothing (.NET's pointers)
 *
 * The last read it spoilt is written to the file BAD_LAST, over the one before
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

typedef ssize_t Reads(pid_t, struct iovec const *, unsigned long, struct iovec const *, unsigned long, unsigned long);

static Reads *reads;
static char way[16];
static unsigned long every, seed, from, count;
static int last = -1;

__attribute__((constructor)) static void begin(void) {
    char const *bad = getenv("BAD"), *to = getenv("BAD_LAST");
    reads = (Reads *)dlsym(RTLD_NEXT, "process_vm_readv");
    if (bad)
        sscanf(bad, "%15s %lu %lu %lu", way, &every, &seed, &from);
    if (to)
        last = open(to, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
}

static void spoilt(char const *how, uint64_t at, size_t len) {
    char line[160];
    int n = snprintf(line, sizeof line, "read %lu, %zu bytes at 0x%llx, %s", count, len, (unsigned long long)at, how);
    memset(line + n, ' ', sizeof line - (size_t)n); /* (over a longer one) */
    if (last >= 0 && pwrite(last, line, sizeof line, 0) < 0)
        last = -1;
}

/* the same row of numbers for the same seed */
static uint64_t drawn(unsigned long n) {
    uint64_t x = (n + seed * 2654435761u) * 0x9e3779b97f4a7c15u;
    x = (x ^ x >> 31) * 0xbf58476d1ce4e5b9u;
    return x ^ x >> 29;
}

/* a word of what was read is another one */
static void change(struct iovec const *local, unsigned long n, struct iovec const *remote, unsigned long far,
                   size_t got, uint64_t x) {
    unsigned long which = (x >> 8) % n;
    size_t before = 0, words = local[which].iov_len / 8;
    for (unsigned long i = 0; i < which; i++)
        before += local[i].iov_len;
    if (!words || before + local[which].iov_len > got)
        return;
    char *b = local[which].iov_base;
    size_t at = (x >> 20) % words;
    uint64_t word, other;
    memcpy(&word, b + at * 8, 8);
    memcpy(&other, b + (x >> 40) % words * 8, 8);
    uint64_t const to[4] = { other, x * 0x2545f4914f6cdd1du, word ^ (uint64_t)1 << (x >> 58), x >> 50 };
    memcpy(b + at * 8, &to[x & 3], 8);
    spoilt("a word is another", n == far ? (uint64_t)(uintptr_t)remote[which].iov_base + at * 8 : 0, 8);
}

/* the ways that wait for one place; true: this read brings nothing */
static int one_place(unsigned char *b, size_t len, uint64_t at) {
    static uint64_t before; /* where the last read was */
    static uint32_t length; /* what the last read of 4 bytes brought */
    static uint64_t length_at;
    static int row;
    int none = 0;
    if (!strcmp(way, "keys")) {
        for (size_t i = 0; i + 32 <= len; i += 8) {
            uint64_t left, names;
            memcpy(&left, b + i + 16, 8);
            memcpy(&names, b + i + 24, 8);
            unsigned char const *k = b + i + 8; /* the table's size and its index's as powers of 2, its kind: shared */
            if (k[0] < 3 || k[0] > 6 || k[1] != k[0] || k[2] != 2 || k[3] || !names || left > 42 || names > 42 - left)
                continue;
            b[i + 9] = 73;
            spoilt("a size is another", at + i + 9, 1);
        }
    } else if (!strcmp(way, "fields")) {
        static unsigned char const number[5] = { 0xc1, 0xc1, 0xc1, 0xc1, 0x0d };
        if (len == 4) {
            memcpy(&length, b, 4);
            length_at = at;
        } else if (length >= 12 && length < 4096 && len == length && at > length_at && at - length_at <= 8) {
            memcpy(b + 2, number, sizeof number);
            spoilt("a number is another", at + 2, sizeof number);
        }
    } else if (!strcmp(way, "type")) {
        static unsigned long maps;
        for (size_t i = 0; len >= 4096 && i + 24 <= len; i += 8) {
            uint64_t map;
            uint16_t type;
            memcpy(&map, b + i, 8);
            memcpy(&type, b + i + 12, 2);
            if ((map & 3) != 1 || map >> 47 || type < 1024 || type >= 4096 || b[i + 8] < 2 || b[i + 8] > 40 ||
                ++maps % 3)
                continue;
            type = 14040;
            memcpy(b + i + 12, &type, 2);
            b[i + 8] = 0;
            spoilt("a type is another", at + i + 12, 2);
        }
    } else if (!strcmp(way, "grain") || !strcmp(way, "grains")) {
        static uint32_t was, times;
        uint32_t is = 0;
        if (len == 4)
            memcpy(&is, b, 4);
        if (is >= 20 && is <= 30 && is == was && (way[5] || times < 2)) {
            is = 3959695152u;
            memcpy(b, &is, 4);
            times++;
            spoilt("a shift is another", at, 4);
        }
        was = is;
    } else if (!strcmp(way, "pattern")) {
        int64_t many = 0;
        if (len == 8)
            memcpy(&many, b, 8);
        row = len == 8 && row && at == before - 8 ? row + 1 : len == 8 && many < 0 && many >= -8;
        none = row == 3;
        if (none)
            row = 0;
    }
    before = at;
    if (none)
        spoilt("failed", at, len);
    return none;
}

ssize_t process_vm_readv(pid_t pid, struct iovec const *local, unsigned long n, struct iovec const *remote,
                         unsigned long far, unsigned long flags) {
    if (!reads) {
        errno = ENOSYS;
        return -1;
    }
    unsigned long now = __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
    uint64_t x = drawn(now);
    int hit = every && now >= from && x % every == 0;
    if (hit && !strcmp(way, "fail")) {
        size_t len = 0;
        for (unsigned long i = 0; i < far; i++)
            len += remote[i].iov_len;
        spoilt("failed", far ? (uint64_t)(uintptr_t)remote[0].iov_base : 0, len);
        if (far > 1 && now & 1)
            return reads(pid, local, n, remote, far / 2, flags);
        errno = EFAULT;
        return -1;
    }
    ssize_t got = reads(pid, local, n, remote, far, flags);
    if (got < 8 && got != 4)
        return got;
    if (hit && !strcmp(way, "change")) {
        change(local, n, remote, far, (size_t)got, x);
    } else if (!every && way[0] && n == far) {
        /* (many places are read at once: each of those that came whole) */
        size_t all = 0;
        for (unsigned long i = 0; i < n && local[i].iov_len == remote[i].iov_len; i++) {
            all += local[i].iov_len;
            if (all > (size_t)got)
                break;
            if (one_place(local[i].iov_base, local[i].iov_len, (uint64_t)(uintptr_t)remote[i].iov_base) && n == 1) {
                errno = EFAULT;
                return -1;
            }
        }
    }
    return got;
}

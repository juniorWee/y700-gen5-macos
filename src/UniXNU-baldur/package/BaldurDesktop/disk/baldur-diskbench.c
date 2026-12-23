// SPDX-License-Identifier: BSD-2-Clause-Patent
// How fast the disk is, and whether what was written comes back: past macOS's file cache, in a file of its own that is gone afterwards.
//   baldur-diskbench [DIRECTORY, default /private/var/tmp [MiB, default 1024]]
// Every 4 KiB of the file says which block it is and how often it was written, so a mix-up, a lost write and stale data all show.
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

enum { Block = 4096, Largest = 1 << 20, Threads = 8 };
static int file;
static uint32_t blocks;
static uint8_t *written;                        // how often each block was written
static _Atomic uint64_t wrong, checked, failed;
static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static uint64_t mix(uint64_t v) { v ^= v >> 31; v *= 0x9e3779b97f4a7c15ull; return v ^ v >> 29; }
static void fill(uint8_t *page, uint32_t block, uint8_t round) {
    uint64_t v = mix((uint64_t)block << 8 | round), *out = (uint64_t *)page;
    for (int i = 0; i < Block / 8; ++i) out[i] = v + (uint64_t)i * 0x100000001b3ull;
}
static void check(const uint8_t *page, uint32_t block) {
    const uint64_t v = mix((uint64_t)block << 8 | written[block]), *in = (const uint64_t *)page;
    uint64_t bad = 0;
    for (int i = 0; i < Block / 8; ++i) bad |= in[i] ^ (v + (uint64_t)i * 0x100000001b3ull);
    atomic_fetch_add_explicit(&checked, 1, memory_order_relaxed);
    if (bad && atomic_fetch_add(&wrong, 1) < 5) fprintf(stderr, "block %u (written %u times): %016llx instead of %016llx\n", block, written[block], in[0], v);
}

struct Work { pthread_t thread; uint8_t *buffer; uint32_t size, start, step, count; int write, random; double longest, all; uint64_t seed; };
static void *work(void *p) {
    struct Work *w = p;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    const uint32_t each = w->size / Block;
    for (uint32_t i = 0; i < w->count; ++i) {
        uint32_t at = w->start + i * w->step;       // in requests
        if (w->random) { w->seed ^= w->seed << 13; w->seed ^= w->seed >> 7; w->seed ^= w->seed << 17; at = (uint32_t)(w->seed % (blocks / each)); }
        const off_t offset = (off_t)at * w->size;
        if (w->write) for (uint32_t b = 0; b < each; ++b) fill(w->buffer + b * Block, at * each + b, ++written[at * each + b]);
        const double from = now();
        const ssize_t done = w->write ? pwrite(file, w->buffer, w->size, offset) : pread(file, w->buffer, w->size, offset);
        const double took = now() - from;
        w->all += took;
        if (took > w->longest) w->longest = took;
        if (done != (ssize_t)w->size) { atomic_fetch_add(&failed, 1); continue; }
        if (!w->write) for (uint32_t b = 0; b < each; ++b) check(w->buffer + b * Block, at * each + b);
    }
    return NULL;
}
static void run(const char *name, uint32_t size, int threads, int write, int random, uint32_t requests) {
    static struct Work w[Threads];
    const uint32_t most = blocks / (size / Block);
    if (!random && requests > most) requests = most;
    memset(w, 0, sizeof w);
    const double from = now();
    for (int t = 0; t < threads; ++t) {
        w[t] = (struct Work){.size = size, .start = (uint32_t)t, .step = (uint32_t)threads, .count = requests / (uint32_t)threads, .write = write, .random = random,
                             .seed = 0x5eed + (uint64_t)t * 7919 + size};
        w[t].buffer = mmap(NULL, Largest, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        memset(w[t].buffer, 0, Largest);
        pthread_create(&w[t].thread, NULL, work, &w[t]);
    }
    double longest = 0, all = 0; uint64_t done = 0;
    for (int t = 0; t < threads; ++t) {
        pthread_join(w[t].thread, NULL);
        munmap(w[t].buffer, Largest);
        done += w[t].count; all += w[t].all;
        if (w[t].longest > longest) longest = w[t].longest;
    }
    if (write) fcntl(file, F_FULLFSYNC);
    const double took = now() - from;
    printf("%-26s %8.0f MB/s %8.0f a second, %7.0f us each, longest %6.1f ms\n", name, (double)done * size / took / 1e6, (double)done / took, all / (double)done * 1e6,
           longest * 1e3);
    fflush(stdout);
}

int main(int argc, char **argv) {
    char path[1024];
    const uint32_t mib = argc > 2 ? (uint32_t)atoi(argv[2]) : 1024;
    snprintf(path, sizeof path, "%s/baldur-diskbench.XXXXXX", argc > 1 ? argv[1] : "/private/var/tmp");
    if (mib < 16 || mib > 16384 || (file = mkstemp(path)) < 0) { fprintf(stderr, "baldur-diskbench: %s: %s\n", path, strerror(errno)); return 1; }
    unlink(path);
    blocks = mib * 256;
    written = calloc(blocks, 1);
    if (!written || fcntl(file, F_NOCACHE, 1)) { perror("baldur-diskbench"); return 1; }
    run("write 1 MiB in order", 1 << 20, 1, 1, 0, UINT32_MAX);
    run("read 1 MiB in order", 1 << 20, 1, 0, 0, UINT32_MAX);
    run("read 1 MiB, 4 at once", 1 << 20, 4, 0, 0, UINT32_MAX);
    run("read 128 KiB anywhere, 4", 128 << 10, 4, 0, 1, 4000);
    run("read 4 KiB anywhere", 4096, 1, 0, 1, 8000);
    run("read 4 KiB anywhere, 8", 4096, 8, 0, 1, 40000);
    run("write 4 KiB anywhere", 4096, 1, 1, 1, 8000);
    run("write 64 KiB, one thread", 64 << 10, 1, 1, 1, 2000);
    run("read all again", 1 << 20, 2, 0, 0, UINT32_MAX);
    printf("%llu blocks compared, %llu wrong, %llu requests failed\n", (unsigned long long)checked, (unsigned long long)wrong, (unsigned long long)failed);
    return wrong || failed;
}

/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RIG_UTIL_H
#define RIG_UTIL_H

/*
 * Guest helpers for memory, physical addresses and logging. The suite
 * defines RIG_TAG as a string literal before the first include, usually
 * on the compiler command line.
 */
#ifndef RIG_TAG
#error "Define RIG_TAG before including rig/util.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <unistd.h>

#include "rig/platform.h"

#define PAGE_SIZE 4096

#define rig_log(fmt, ...) \
    fprintf(stderr, "[" RIG_TAG "] " fmt "\n", ##__VA_ARGS__)

#define rig_die(fmt, ...) do { \
    fprintf(stderr, "[" RIG_TAG "] FATAL: " fmt "\n", ##__VA_ARGS__); \
    exit(1); \
} while (0)

/* Allocate a page aligned, locked, zeroed buffer. */
static inline void *rig_alloc_pages(size_t n)
{
    void *p = mmap(NULL, n * PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
    if (p == MAP_FAILED)
        rig_die("mmap %zu pages failed", n);
    memset(p, 0, n * PAGE_SIZE);
    return p;
}

/* Convert a userspace virtual address to a guest physical address. */
static inline uint64_t rig_virt_to_phys(void *vaddr)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0)
        rig_die("open pagemap");
    uint64_t page = (uint64_t)vaddr / PAGE_SIZE;
    uint64_t entry;
    if (pread(fd, &entry, 8, page * 8) != 8) {
        close(fd);
        rig_die("pread pagemap");
    }
    close(fd);
    if (!(entry & (1ULL << 63)))
        rig_die("page not present for %p", vaddr);
    uint64_t pfn = entry & ((1ULL << 55) - 1);
    return pfn * PAGE_SIZE + ((uint64_t)vaddr & (PAGE_SIZE - 1));
}

/*
 * Return the first guest physical address above all RAM that no resource
 * in /proc/iomem claims, or 0 if it cannot be determined or the unclaimed
 * range is smaller than a page. Reserved firmware memory directly above
 * System RAM can still be backed, so the result can lie above it. Callers
 * link lib/rig/platform.c.
 */
static inline uint64_t rig_parse_ram_top(void)
{
    struct rig_resource hole;
    if (rig_memory_hole("/proc/iomem", &hole) < 0 || hole.size < PAGE_SIZE)
        return 0;
    return hole.base;
}

/*
 * Find the first System RAM region in /proc/iomem that holds at least len
 * bytes and write its guest physical base to *base. Returns 0 on success,
 * -1 if there is no such region or /proc/iomem hides the addresses.
 */
static inline int rig_find_ram_range(uint64_t len, uint64_t *base)
{
    FILE *f = fopen("/proc/iomem", "r");
    if (!f)
        return -1;

    int ret = -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        uint64_t lo, hi;
        char rest[128];
        if (sscanf(line, " %lx-%lx : %127[^\n]", &lo, &hi, rest) == 3 &&
            strstr(rest, "System RAM") && hi - lo + 1 >= len) {
            *base = lo;
            ret = 0;
            break;
        }
    }
    fclose(f);
    return ret;
}

/*
 * Allocate one locked, zeroed page with the highest guest physical base
 * below limit that a scan of fresh pages obtains, and release the rest of
 * the scan. Memory between the page and limit can belong to the kernel or
 * other allocations, so use the page only where no device writes past it.
 *
 * Writes the guest physical base to *phys_out. Returns NULL if no scanned
 * page lies below limit.
 */
static inline void *rig_alloc_highest_page(uint64_t limit, uint64_t *phys_out)
{
    /*
     * A larger chunk raises the odds of landing near the limit. Shrink on
     * failure so a small guest can still satisfy it.
     */
    static const size_t try_pages[] = {
        16384, 8192, 4096, 2048, 1024, 256, 1,
    };
    uint8_t *region = MAP_FAILED;
    size_t region_pages = 0;

    for (size_t t = 0; t < sizeof(try_pages) / sizeof(try_pages[0]); t++) {
        region = mmap(NULL, try_pages[t] * PAGE_SIZE, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
        if (region != MAP_FAILED) {
            region_pages = try_pages[t];
            break;
        }
    }
    if (region == MAP_FAILED)
        return NULL;
    memset(region, 0, region_pages * PAGE_SIZE);

    size_t best = region_pages;
    uint64_t best_phys = 0;
    for (size_t i = 0; i < region_pages; i++) {
        uint64_t phys = rig_virt_to_phys(region + i * PAGE_SIZE);
        if (phys < limit && phys >= best_phys) {
            best_phys = phys;
            best = i;
        }
    }
    if (best == region_pages) {
        munmap(region, region_pages * PAGE_SIZE);
        return NULL;
    }
    if (best)
        munmap(region, best * PAGE_SIZE);
    if (best + 1 < region_pages)
        munmap(region + (best + 1) * PAGE_SIZE,
               (region_pages - best - 1) * PAGE_SIZE);

    *phys_out = best_phys;
    return region + best * PAGE_SIZE;
}

/* Fill frames with the frame numbers of pages at base, 0 for absent pages. */
static inline int rig_page_frames(const void *base, size_t pages, uint64_t *frames)
{
    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0)
        return -1;
    size_t size = pages * sizeof(*frames);
    off_t offset = (off_t)((uintptr_t)base / PAGE_SIZE * sizeof(*frames));
    ssize_t got = pread(fd, frames, size, offset);
    close(fd);
    if (got != (ssize_t)size)
        return -1;
    for (size_t i = 0; i < pages; i++)
        frames[i] = frames[i] >> 63 ? frames[i] & ((1ULL << 55) - 1) : 0;
    return 0;
}

/* Return MemAvailable from /proc/meminfo in pages, or 0 if it is unknown. */
static inline size_t rig_available_pages(void)
{
    FILE *file = fopen("/proc/meminfo", "r");
    if (!file)
        return 0;
    char line[128];
    unsigned long long kib = 0;
    while (fgets(line, sizeof(line), file))
        if (sscanf(line, "MemAvailable: %llu kB", &kib) == 1)
            break;
    fclose(file);
    return (size_t)(kib * 1024 / PAGE_SIZE);
}

/*
 * Allocate the locked, zeroed page directly below ram_top. A device may
 * write a whole writable buffer, so a descriptor that starts on this page
 * and runs past ram_top only writes memory the test owns. A page further
 * below would let the device overwrite the kernel or other allocations.
 *
 * The page allocator hands out free pages in no fixed order and caches
 * some in per CPU lists. Allocate chunks on each CPU in turn until one
 * holds the page while 64 MiB stay available. Writes the guest physical
 * base to *phys_out. Returns NULL if the guest cannot obtain that page,
 * in which case the caller should skip.
 */
static inline void *rig_alloc_page_near_ram_top(uint64_t ram_top,
                                               uint64_t *phys_out)
{
    enum { CHUNK_PAGES = 4096, MAX_CHUNKS = 64, KEEP_PAGES = 16384, MASK_WORDS = 16 };
    /* KPF_NOPAGE and KPF_RESERVED from linux/kernel-page-flags.h */
    const uint64_t unusable = 1ULL << 20 | 1ULL << 32;
    const long mask_bits = (long)(8 * sizeof(unsigned long));
    const uint64_t target = ram_top / PAGE_SIZE - 1;
    uint64_t flags = 0;
    int fd = open("/proc/kpageflags", O_RDONLY);
    if (fd >= 0) {
        if (pread(fd, &flags, sizeof(flags), (off_t)(target * sizeof(flags))) !=
            (ssize_t)sizeof(flags))
            flags = 0;
        close(fd);
    }

    /* Reserved pages and frames without a page never reach the allocator. */
    size_t available = (flags & unusable) ? 0 : rig_available_pages();
    size_t chunks = available > KEEP_PAGES ? (available - KEEP_PAGES) / CHUNK_PAGES : 0;
    if (chunks > MAX_CHUNKS)
        chunks = MAX_CHUNKS;
    const size_t chunk_size = (size_t)CHUNK_PAGES * PAGE_SIZE;
    const size_t frames_size = CHUNK_PAGES * sizeof(uint64_t);
    uint64_t *frames = chunks ? mmap(NULL, frames_size, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) : MAP_FAILED;
    uint8_t *mapped[MAX_CHUNKS];
    uint8_t *found = NULL;
    size_t used = 0;
    unsigned long saved[MASK_WORDS] = {0};
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int pinned = cpus > 1 && cpus <= MASK_WORDS * mask_bits &&
                 syscall(SYS_sched_getaffinity, 0, sizeof(saved), saved) > 0;
    while (frames != MAP_FAILED && !found && used < chunks) {
        if (pinned) {
            unsigned long mask[MASK_WORDS] = {0};
            long cpu = (long)(used % (size_t)cpus);
            mask[cpu / mask_bits] = 1UL << (cpu % mask_bits);
            syscall(SYS_sched_setaffinity, 0, sizeof(mask), mask);
        }
        uint8_t *chunk = mmap(NULL, chunk_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
        if (chunk == MAP_FAILED)
            break;
        mapped[used++] = chunk;
        memset(chunk, 0, chunk_size);
        if (rig_page_frames(chunk, CHUNK_PAGES, frames) < 0)
            break;
        for (size_t i = 0; i < CHUNK_PAGES && !found; i++)
            if (frames[i] == target)
                found = chunk + i * PAGE_SIZE;
    }
    if (pinned)
        syscall(SYS_sched_setaffinity, 0, sizeof(saved), saved);

    for (size_t c = 0; c < used; c++) {
        uint8_t *end = mapped[c] + chunk_size;
        if (!found || found < mapped[c] || found >= end) {
            munmap(mapped[c], chunk_size);
            continue;
        }
        if (found > mapped[c])
            munmap(mapped[c], (size_t)(found - mapped[c]));
        if (found + PAGE_SIZE < end)
            munmap(found + PAGE_SIZE, (size_t)(end - found - PAGE_SIZE));
    }
    if (frames != MAP_FAILED)
        munmap(frames, frames_size);
    if (!found) {
        rig_log("page 0x%llx below the guest memory hole is not available",
                (unsigned long long)(target * PAGE_SIZE));
        return NULL;
    }
    *phys_out = target * PAGE_SIZE;
    return found;
}

/*
 * Allocate a page as high as possible below the top of guest memory, or a
 * plain page when the top cannot be determined. Use it only for buffers
 * that stay within the page. Writes the guest physical base to *phys_out.
 */
static inline void *rig_alloc_page_high(uint64_t *phys_out)
{
    uint64_t ram_top = rig_parse_ram_top();
    if (ram_top) {
        void *high = rig_alloc_highest_page(ram_top, phys_out);
        if (high)
            return high;
    }
    void *p = rig_alloc_pages(1);
    *phys_out = rig_virt_to_phys(p);
    return p;
}

#endif /* RIG_UTIL_H */

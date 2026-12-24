/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Synthetic guest RAM arena and external-mmap physical address translation
 * for the userspace Virtio oracle runner.
 *
 * Implements the memory helper declarations from include/rig/util.h and is
 * selected at link time in place of lib/rig/util.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "oracle_internal.h"
#include "rig/util.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

/*
 * Reserve the top 256 KiB of [GUEST_RAM_PHYS_BASE, GUEST_RAM_TOP) for
 * aliasing direct test mmap() allocations (outside g_ram) into the single
 * RAM interval advertised to the oracle via DEV_INIT. Allocating downward
 * from GUEST_RAM_TOP places a trailing-unmapped allocation (such as T0058)
 * directly below GUEST_RAM_TOP so its valid prefix lies inside RAM and its
 * overflow crosses past GUEST_RAM_TOP into unmapped space.
 */
#define EXT_RAM_WINDOW_BYTES (256ULL * 1024ULL)
#define EXT_RAM_WINDOW_BASE  (GUEST_RAM_TOP - EXT_RAM_WINDOW_BYTES)
#define EXT_RAM_MAX_REGIONS  64u
#define EXT_RAM_MAX_PAGES    32u

struct ext_ram_region {
    uintptr_t va;
    uint64_t gpa;
    size_t len;
};

static uint8_t *g_ram;
static size_t g_ram_bump = GUEST_RAM_ALLOC_START;
static size_t g_ram_high_bump = GUEST_RAM_SIZE;

static struct ext_ram_region g_ext_regions[EXT_RAM_MAX_REGIONS];
static size_t g_ext_count;
static uint64_t g_ext_top_gpa = GUEST_RAM_TOP;

/*
 * Detect pages removed via munmap() (ENOMEM). Note that Linux msync() returns
 * 0 on mapped PROT_NONE VMAs, so this assumes tests create unmapped holes with
 * munmap() (as T0058 and P0034 do) rather than mprotect(PROT_NONE).
 */
static bool page_is_mapped(uintptr_t page_va)
{
    if (page_va == 0)
        return false;
    return msync((void *)page_va, PAGE_SIZE, MS_ASYNC) == 0;
}

static bool range_pages_mapped(uintptr_t va, size_t len)
{
    if (len == 0)
        return true;
    uintptr_t start = va & ~(uintptr_t)(PAGE_SIZE - 1);
    uintptr_t end = (va + len - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
    for (uintptr_t p = start; ; p += PAGE_SIZE) {
        if (!page_is_mapped(p))
            return false;
        if (p == end)
            break;
    }
    return true;
}

static bool va_in_ext_regions(uintptr_t va)
{
    for (size_t i = 0; i < g_ext_count; ++i) {
        const struct ext_ram_region *r = &g_ext_regions[i];
        if (va >= r->va && va - r->va < r->len)
            return true;
    }
    return false;
}

void ram_init_arena(void)
{
    ram_cleanup_arena();
    g_ram = mmap(NULL, GUEST_RAM_SIZE, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_ram == MAP_FAILED) {
        g_ram = NULL;
        rig_die("mmap guest ram failed");
    }
    g_ram_bump = GUEST_RAM_ALLOC_START;
    g_ram_high_bump = GUEST_RAM_SIZE;
    g_ext_count = 0;
    g_ext_top_gpa = GUEST_RAM_TOP;
}

void ram_cleanup_arena(void)
{
    if (g_ram) {
        munmap(g_ram, GUEST_RAM_SIZE);
        g_ram = NULL;
    }
    g_ext_count = 0;
    g_ext_top_gpa = GUEST_RAM_TOP;
}

bool ram_contains(uint64_t phys, uint64_t len)
{
    for (size_t i = 0; i < g_ext_count; ++i) {
        const struct ext_ram_region *r = &g_ext_regions[i];
        if (phys >= r->gpa) {
            uint64_t off = phys - r->gpa;
            if (off < r->len)
                return len <= r->len - off &&
                       range_pages_mapped(r->va + (uintptr_t)off, (size_t)len);
        }
    }
    if (!g_ram || phys < GUEST_RAM_PHYS_BASE || phys >= g_ext_top_gpa)
        return false;
    uint64_t avail = g_ext_top_gpa - phys;
    return len <= avail;
}

uint8_t *ram_ptr(uint64_t phys)
{
    for (size_t i = 0; i < g_ext_count; ++i) {
        const struct ext_ram_region *r = &g_ext_regions[i];
        if (phys >= r->gpa && phys - r->gpa < r->len)
            return (uint8_t *)(r->va + (uintptr_t)(phys - r->gpa));
    }
    if (g_ram && phys >= GUEST_RAM_PHYS_BASE && phys < g_ext_top_gpa)
        return g_ram + (phys - GUEST_RAM_PHYS_BASE);
    return NULL;
}

void *rig_alloc_pages(size_t n)
{
    if (n == 0)
        n = 1;
    if (n > SIZE_MAX / PAGE_SIZE)
        rig_die("guest ram allocation overflow");
    size_t bytes = n * PAGE_SIZE;
    if (bytes > GUEST_RAM_ALLOC_LIM ||
        g_ram_bump > GUEST_RAM_ALLOC_LIM - bytes)
        rig_die("guest ram exhausted");
    void *p = g_ram + g_ram_bump;
    g_ram_bump += bytes;
    memset(p, 0, bytes);
    return p;
}

uint64_t rig_virt_to_phys(void *vaddr)
{
    uintptr_t va = (uintptr_t)vaddr;
    uintptr_t base = (uintptr_t)g_ram;
    if (g_ram && va >= base && va < base + (GUEST_RAM_SIZE - EXT_RAM_WINDOW_BYTES))
        return GUEST_RAM_PHYS_BASE + (uint64_t)(va - base);

    uintptr_t page_va = va & ~(uintptr_t)(PAGE_SIZE - 1);
    if (!page_is_mapped(page_va))
        return 0xDEAD00000000ULL;

    for (size_t i = 0; i < g_ext_count; ++i) {
        const struct ext_ram_region *r = &g_ext_regions[i];
        if (va >= r->va && va - r->va < r->len)
            return r->gpa + (uint64_t)(va - r->va);
    }

    if (g_ext_count >= EXT_RAM_MAX_REGIONS)
        return 0xDEAD00000000ULL;

    /*
     * Measure the contiguous mapped run starting at page_va without crossing
     * into g_ram or an existing external registration.
     */
    size_t pages = 1;
    while (pages < EXT_RAM_MAX_PAGES) {
        uintptr_t next_va = page_va + pages * PAGE_SIZE;
        if (g_ram && next_va >= base && next_va < base + GUEST_RAM_SIZE)
            break;
        if (va_in_ext_regions(next_va))
            break;
        if (!page_is_mapped(next_va))
            break;
        ++pages;
    }

    uint64_t region_bytes = (uint64_t)pages * PAGE_SIZE;
    /*
     * First external region sits flush against GUEST_RAM_TOP so an unmapped
     * trailing page crosses directly past GUEST_RAM_TOP. Subsequent regions
     * leave an unmapped guard page below the previous region.
     */
    uint64_t top = g_ext_top_gpa;
    if (GUEST_RAM_PHYS_BASE + g_ram_high_bump < top)
        top = GUEST_RAM_PHYS_BASE + g_ram_high_bump;
    uint64_t guard = (g_ext_count == 0 && top == GUEST_RAM_TOP) ? 0ULL : (uint64_t)PAGE_SIZE;
    if (top < EXT_RAM_WINDOW_BASE + region_bytes + guard)
        return 0xDEAD00000000ULL;

    uint64_t gpa = top - guard - region_bytes;
    g_ext_top_gpa = gpa;
    if (gpa - GUEST_RAM_PHYS_BASE < g_ram_high_bump)
        g_ram_high_bump = (size_t)(gpa - GUEST_RAM_PHYS_BASE);

    struct ext_ram_region *r = &g_ext_regions[g_ext_count++];
    r->va = page_va;
    r->gpa = gpa;
    r->len = (size_t)region_bytes;
    return r->gpa + (uint64_t)(va - page_va);
}

uint64_t rig_parse_ram_top(void)
{
    return GUEST_RAM_TOP;
}

int rig_find_ram_range(uint64_t len, uint64_t *base)
{
    if (len > GUEST_RAM_SIZE - EXT_RAM_WINDOW_BYTES)
        return -1;
    if (base)
        *base = GUEST_RAM_PHYS_BASE;
    return 0;
}

void *rig_alloc_page_near_ram_top(uint64_t ram_top, uint64_t *phys_out)
{
    uint64_t limit = GUEST_RAM_PHYS_BASE + g_ram_high_bump;
    if (g_ext_top_gpa < limit)
        limit = g_ext_top_gpa;
    if (ram_top < limit)
        limit = ram_top & ~(uint64_t)(PAGE_SIZE - 1);
    if (limit <= GUEST_RAM_PHYS_BASE + GUEST_RAM_ALLOC_LIM + PAGE_SIZE)
        return NULL;
    size_t off = (size_t)(limit - GUEST_RAM_PHYS_BASE) - PAGE_SIZE;
    g_ram_high_bump = off;
    void *p = g_ram + off;
    memset(p, 0, PAGE_SIZE);
    if (phys_out)
        *phys_out = GUEST_RAM_PHYS_BASE + off;
    return p;
}

void *rig_alloc_highest_page(uint64_t limit, uint64_t *phys_out)
{
    return rig_alloc_page_near_ram_top(limit, phys_out);
}

void *rig_alloc_page_high(uint64_t *phys_out)
{
    void *p = rig_alloc_page_near_ram_top(GUEST_RAM_TOP, phys_out);
    if (p)
        return p;
    p = rig_alloc_pages(1);
    if (phys_out)
        *phys_out = rig_virt_to_phys(p);
    return p;
}

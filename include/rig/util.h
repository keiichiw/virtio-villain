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

#include <stddef.h>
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
void *rig_alloc_pages(size_t n);

/* Convert a userspace virtual address to a guest physical address. */
uint64_t rig_virt_to_phys(void *vaddr);

/*
 * Return the first guest physical address above all RAM that no resource
 * in /proc/iomem claims, or 0 if it cannot be determined or the unclaimed
 * range is smaller than a page. Reserved firmware memory directly above
 * System RAM can still be backed, so the result can lie above it.
 */
uint64_t rig_parse_ram_top(void);

/*
 * Find the first System RAM region in /proc/iomem that holds at least len
 * bytes and write its guest physical base to *base. Returns 0 on success,
 * -1 if there is no such region or /proc/iomem hides the addresses.
 */
int rig_find_ram_range(uint64_t len, uint64_t *base);

/*
 * Allocate one locked, zeroed page with the highest guest physical base
 * below limit that a scan of fresh pages obtains, and release the rest of
 * the scan. Memory between the page and limit can belong to the kernel or
 * other allocations, so use the page only where no device writes past it.
 *
 * Writes the guest physical base to *phys_out. Returns NULL if no scanned
 * page lies below limit.
 */
void *rig_alloc_highest_page(uint64_t limit, uint64_t *phys_out);

/*
 * Allocate the locked, zeroed page directly below ram_top. Writes the guest
 * physical base to *phys_out. Returns NULL if the guest cannot obtain that
 * page, in which case the caller should skip.
 */
void *rig_alloc_page_near_ram_top(uint64_t ram_top, uint64_t *phys_out);

/*
 * Allocate a page as high as possible below the top of guest memory, or a
 * plain page when the top cannot be determined. Use it only for buffers
 * that stay within the page. Writes the guest physical base to *phys_out.
 */
void *rig_alloc_page_high(uint64_t *phys_out);

#endif /* RIG_UTIL_H */

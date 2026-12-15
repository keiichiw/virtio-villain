/* SPDX-License-Identifier: Apache-2.0 */
/*
 * P0087: Packed indirect table whose entry count exceeds 16 bits.
 *
 * Spec 2.8.7 defines a packed indirect table of len / 16 entries that the
 * device reads in order. Build a table of 65539 entries, whose low 16
 * bits are 3. The first three entries form a valid block read and every
 * later entry is a one byte writable buffer on a sink page. The list is
 * longer than the Queue Size, so the device may refuse it. A device that
 * honors the length either rejects the list or writes the status into
 * the sink. A device that truncates the count to 16 bits completes the
 * read with the status in the third entry and leaves the sink untouched.
 * That fails the test.
 *
 * The table must be guest physically contiguous. The test looks for owned
 * pages with consecutive frame numbers and skips when it finds none.
 */
#include "virtio/virtio_test.h"

#define P0087_ENTRIES (UINT16_MAX + 4U)
#define P0087_TABLE_SIZE (P0087_ENTRIES * sizeof(struct vring_packed_desc))
#define P0087_PAGES ((P0087_TABLE_SIZE + PAGE_SIZE - 1) / PAGE_SIZE)
#define P0087_SCAN_PAGES 8192U
#define P0087_SINK 0xa5

struct frame {
    uint64_t pfn;
    uint8_t *page;
};

static int by_frame(const void *left, const void *right)
{
    uint64_t a = ((const struct frame *)left)->pfn;
    uint64_t b = ((const struct frame *)right)->pfn;
    return (a > b) - (a < b);
}

/*
 * Keep P0087_PAGES owned pages with consecutive frame numbers in pages and
 * release the rest of the scan. Return the guest physical base or 0.
 */
static uint64_t contiguous_pages(uint8_t **pages)
{
    size_t size = (size_t)P0087_SCAN_PAGES * PAGE_SIZE;
    uint8_t *region = mmap(NULL, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_LOCKED, -1, 0);
    if (region == MAP_FAILED)
        return 0;
    memset(region, 0, size);

    size_t map_size = P0087_SCAN_PAGES * sizeof(uint64_t);
    size_t frames_size = P0087_SCAN_PAGES * sizeof(struct frame);
    uint64_t *map = rig_alloc_pages(map_size / PAGE_SIZE);
    struct frame *frames = rig_alloc_pages(frames_size / PAGE_SIZE);
    int fd = open("/proc/self/pagemap", O_RDONLY);
    off_t offset = (off_t)((uintptr_t)region / PAGE_SIZE * sizeof(uint64_t));
    int read_ok = fd >= 0 && pread(fd, map, map_size, offset) == (ssize_t)map_size;
    if (fd >= 0)
        close(fd);

    unsigned start = 0, found = 0;
    for (unsigned i = 0; read_ok && i < P0087_SCAN_PAGES; i++) {
        uint64_t present = map[i] >> 63;
        frames[i] = (struct frame){present ? map[i] & ((1ULL << 55) - 1) : 0,
                                   region + (size_t)i * PAGE_SIZE};
    }
    if (read_ok)
        qsort(frames, P0087_SCAN_PAGES, sizeof(*frames), by_frame);
    for (unsigned i = 1; read_ok && i < P0087_SCAN_PAGES && !found; i++) {
        if (!frames[i - 1].pfn || frames[i].pfn != frames[i - 1].pfn + 1)
            start = i;
        else if (i - start + 1 == P0087_PAGES)
            found = 1;
    }

    uint64_t base = 0;
    if (found) {
        base = frames[start].pfn * PAGE_SIZE;
        for (unsigned i = 0; i < P0087_SCAN_PAGES; i++) {
            if (i >= start && i < start + P0087_PAGES)
                pages[i - start] = frames[i].page;
            else
                munmap(frames[i].page, PAGE_SIZE);
        }
    } else {
        munmap(region, size);
    }
    munmap(map, map_size);
    munmap(frames, frames_size);
    return base;
}

static struct vring_packed_desc *table_entry(uint8_t **pages, uint32_t index)
{
    size_t offset = (size_t)index * sizeof(struct vring_packed_desc);
    return (struct vring_packed_desc *)(pages[offset / PAGE_SIZE] + offset % PAGE_SIZE);
}

static test_result_t test_packed_indirect_count_wrap(struct virtio_dev *dev,
                                                     struct vring_packed *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_F_INDIRECT_DESC))
        return TEST_SKIP;

    uint8_t *pages[P0087_PAGES];
    uint64_t table = contiguous_pages(pages);
    if (!table)
        TSKIP("no %zu owned pages with consecutive frame numbers",
              (size_t)P0087_PAGES);

    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_IN, 0);
    uint8_t *data = rig_alloc_pages(1);
    uint8_t *status = rig_alloc_pages(1);
    uint8_t *sink = rig_alloc_pages(1);
    *status = 0xff;
    *sink = P0087_SINK;

    const uint64_t buffers[] = {
        rig_virt_to_phys(hdr), rig_virt_to_phys(data),
        rig_virt_to_phys(status), rig_virt_to_phys(sink),
    };
    const uint32_t lengths[] = {sizeof(*hdr), 512, 1, 1};
    for (uint32_t i = 0; i < P0087_ENTRIES; i++) {
        struct vring_packed_desc *entry = table_entry(pages, i);
        unsigned kind = i < 3 ? i : 3;
        entry->addr = buffers[kind];
        entry->len = lengths[kind];
        entry->id = 0;
        entry->flags = kind ? VRING_PACKED_DESC_F_WRITE : 0;
    }

    uint8_t wrap = vr->wrap_counter;
    uint16_t head = vr->next_avail;
    vring_packed_set_desc(vr, head, table, (uint32_t)P0087_TABLE_SIZE, 0,
                          VRING_PACKED_DESC_F_INDIRECT);
    vring_packed_advance(vr);

    test_result_t result = vv_kick_and_wait_packed(dev, vr, 0, head, wrap,
                                                   VV_TIMEOUT_MS);
    if (result == TEST_PASS && *status == VIRTIO_BLK_S_OK && *sink == P0087_SINK)
        TFAIL("device completed the read from %u of %u indirect entries",
              P0087_ENTRIES & UINT16_MAX, P0087_ENTRIES);
    return result;
}

REGISTER_TEST_PACKED_REQUIRES(P0087, VIRTIO_PCI_DEVICE_BLK,
                              test_packed_indirect_count_wrap,
                              "Packed indirect table longer than 65535 entries",
                              VIRTIO_SPEC_V1_2, "2.8.7",
                              1ULL << VIRTIO_F_INDIRECT_DESC);

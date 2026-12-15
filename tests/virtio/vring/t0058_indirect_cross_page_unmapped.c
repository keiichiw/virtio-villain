/* SPDX-License-Identifier: Apache-2.0 */
/*
 * T0058: indirect_cross_page_unmapped
 *
 * Place the final entry of an indirect table at the first guest physical
 * address above RAM that no resource claims. The header and data entries
 * end a page the test owns below that hole and the data entry chains to
 * the entry in the hole. The device must reject the chain or fault
 * gracefully rather than crash when it reads the unbacked entry.
 *
 * Unmapping a guest virtual page leaves its guest physical memory backed,
 * so the inaccessible range comes from the guest memory map. The test
 * skips when no owned page lies within reach of the hole through a 16 bit
 * next index.
 */
#include "virtio/virtio_test.h"

static test_result_t test_indirect_cross_page(struct virtio_dev *dev,
                                              struct vring *vr)
{
    if (!virtio_pci_feature_offered(dev, VIRTIO_F_INDIRECT_DESC))
        return TEST_SKIP;

    uint64_t hole = rig_parse_ram_top();
    uint64_t page_phys;
    uint8_t *page = hole ? rig_alloc_page_near_ram_top(hole, &page_phys) : NULL;
    if (!page)
        TSKIP("no owned page below the guest memory hole");

    struct vring_desc *indirect =
        (struct vring_desc *)(page + PAGE_SIZE - 2 * sizeof(*indirect));
    uint64_t table = page_phys + PAGE_SIZE - 2 * sizeof(*indirect);
    uint64_t last = (hole - table + sizeof(*indirect) - 1) / sizeof(*indirect);
    if (last >= UINT16_MAX)
        TSKIP("guest memory hole at 0x%llx is beyond indirect reach of 0x%llx",
              (unsigned long long)hole, (unsigned long long)table);

    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_IN, 0);
    uint8_t *data = rig_alloc_pages(1);
    indirect[0].addr = rig_virt_to_phys(hdr);
    indirect[0].len = sizeof(*hdr);
    indirect[0].flags = VRING_DESC_F_NEXT;
    indirect[0].next = 1;
    indirect[1].addr = rig_virt_to_phys(data);
    indirect[1].len = 512;
    indirect[1].flags = VRING_DESC_F_NEXT | VRING_DESC_F_WRITE;
    indirect[1].next = (uint16_t)last;

    vring_raw_set_desc(vr, 0, table, (uint32_t)((last + 1) * sizeof(*indirect)),
                       VRING_DESC_F_INDIRECT, 0);
    return vv_submit_and_wait(dev, vr, 0);
}

REGISTER_TEST_REQUIRES(T0058, VIRTIO_PCI_DEVICE_BLK, test_indirect_cross_page,
                       "Indirect table entry in the guest memory hole",
                       VIRTIO_SPEC_V1_2, "2.7.5.3",
                       (1ULL << VIRTIO_F_INDIRECT_DESC), 0);

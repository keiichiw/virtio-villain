/* SPDX-License-Identifier: Apache-2.0 */
/*
 * P0034: Packed indirect table crossing into the guest memory hole.
 *
 * The device reads every entry of a packed indirect table. Place the
 * table in the last 16 bytes below the first guest physical address above
 * RAM that no resource claims, so only the header entry is backed and the
 * two remaining entries lie in the hole. Spec 2.8.7: the device must
 * handle the inaccessible entries without crashing.
 *
 * Unmapping a guest virtual page leaves its guest physical memory backed.
 * The test skips unless it owns the page directly below the hole, because
 * the device would otherwise read entries from memory the test does not
 * control.
 */
#include "virtio/virtio_test.h"

static test_result_t test_packed_indirect_page_boundary(struct virtio_dev *dev,
                                                        struct vring_packed *vr)
{
    uint64_t hole = rig_parse_ram_top();
    uint64_t page_phys;
    uint8_t *page = hole ? rig_alloc_page_near_ram_top(hole, &page_phys) : NULL;
    if (!page || page_phys != hole - PAGE_SIZE)
        TSKIP("the page below the guest memory hole is not available");

    struct virtio_blk_outhdr *hdr = blk_hdr(VIRTIO_BLK_T_IN, 0);
    struct vring_packed_desc *indirect =
        (struct vring_packed_desc *)(page + PAGE_SIZE - sizeof(*indirect));
    indirect->addr = rig_virt_to_phys(hdr);
    indirect->len = sizeof(*hdr);
    indirect->id = 0;
    indirect->flags = 0;

    uint8_t wrap = vr->wrap_counter;
    uint16_t check_idx = vr->next_avail;
    vring_packed_set_desc(vr, vr->next_avail, hole - sizeof(*indirect),
                          3 * sizeof(*indirect), 0, VRING_PACKED_DESC_F_INDIRECT);
    vring_packed_advance(vr);

    return vv_kick_and_wait_packed(dev, vr, 0, check_idx, wrap,
                                   VV_TIMEOUT_MS);
}

REGISTER_TEST_PACKED(P0034, VIRTIO_PCI_DEVICE_BLK,
                     test_packed_indirect_page_boundary,
                     "Packed indirect table crossing into the guest memory hole",
                     VIRTIO_SPEC_V1_2, "2.8.7");

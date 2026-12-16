/* SPDX-License-Identifier: Apache-2.0 */
/*
 * P0066: desc_len_span_end_ram
 *
 * Packed twin of T0073. Place a packed data buffer so it ends exactly
 * at the last valid byte of guest RAM. The transfer is legal, but it
 * exercises whether the device range check is off by one at the top of
 * the memory slot. The device must complete or reject cleanly without
 * reading one byte past the slot. The device writes the buffer, so the
 * test skips unless it owns the page directly below the end of guest
 * memory.
 */
#include "virtio/virtio_test.h"
#include "virtio/packed_util.h"

static test_result_t test_packed_desc_len_span_end_ram(struct virtio_dev *dev,
                                                      struct vring_packed *vr)
{
    uint64_t ram_top = rig_parse_ram_top();
    uint64_t page_phys;
    if (!ram_top || !rig_alloc_page_near_ram_top(ram_top, &page_phys))
        return TEST_SKIP;
    return pk_blk_chain(dev, vr, VIRTIO_BLK_T_IN, page_phys + PAGE_SIZE - 512,
                        512, VRING_PACKED_DESC_F_WRITE);
}

REGISTER_TEST_PACKED(P0066, VIRTIO_PCI_DEVICE_BLK,
                     test_packed_desc_len_span_end_ram,
                     "Packed descriptor buffer spanning to exact end of RAM",
                     VIRTIO_SPEC_V1_2, "2.8.6");

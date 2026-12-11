/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <string.h>

#include "virtio/virtio_test.h"

int vv_wait_scale = 1;

static _Alignas(8) struct virtio_pci_common_cfg cfg;
static struct vring *active_ring;
static struct vring_packed_desc *active_packed_desc;
static struct vring_packed_desc submitted_descs[3];
static uint16_t advertised_queue_size;
static uint32_t device_features_hi;
static int reject_features_ok;
static int inject_needs_reset_on_attach;
static int allow_kick_before_driver_ok;
static int complete_on_kick;
static int wedge_on_kick;
static int packed_complete_on_kick;
static unsigned kicks;
static unsigned reset_calls;
static unsigned attach_calls;
static unsigned packed_attach_calls;
static unsigned packed_submit_calls;
static unsigned packed_submit_count;
static uint16_t packed_submit_head;
static uint8_t packed_submit_wrap;
static unsigned usleep_calls;
static unsigned kick_usleep_calls;
static uint16_t expected_kick_queue;
static uint16_t last_attached_size;

extern void __real_vring_attach(struct virtio_dev *dev, struct vring *vr,
                                uint16_t queue);
extern void __real_vring_packed_attach(struct virtio_dev *dev,
                                       struct vring_packed *vr,
                                       uint16_t queue);
extern int __real_vring_packed_submit_chain(
    struct vring_packed *vr, const struct vring_packed_desc *descriptors,
    unsigned count, uint16_t id, uint16_t *head, uint8_t *head_wrap);

ssize_t __wrap_pread(int fd, void *buffer, size_t count, off_t offset)
{
    (void)fd;
    assert(count == sizeof(uint64_t));
    *(uint64_t *)buffer = (1ULL << 63) | ((uint64_t)offset / 8);
    return sizeof(uint64_t);
}

int __wrap_usleep(useconds_t interval)
{
    (void)interval;
    usleep_calls++;
    if (kicks > 0)
        kick_usleep_calls++;
    if (reject_features_ok && (cfg.device_status & VIRTIO_STATUS_FEATURES_OK))
        cfg.device_status &= (uint8_t)~VIRTIO_STATUS_FEATURES_OK;
    return 0;
}

void virtio_pci_reset(struct virtio_dev *dev)
{
    (void)dev;
    reset_calls++;
    cfg.device_status = 0;
    cfg.queue_enable = 0;
    cfg.queue_size = advertised_queue_size;
    cfg.device_feature = device_features_hi;
}

void __wrap_vring_attach(struct virtio_dev *dev, struct vring *vr,
                         uint16_t queue)
{
    assert(!(cfg.device_status & VIRTIO_STATUS_DRIVER_OK));
    attach_calls++;
    last_attached_size = vr->size;
    active_ring = vr;
    __real_vring_attach(dev, vr, queue);
    if (inject_needs_reset_on_attach)
        cfg.device_status |= VIRTIO_STATUS_NEEDS_RESET;
}

void __wrap_vring_packed_attach(struct virtio_dev *dev,
                                struct vring_packed *vr,
                                uint16_t queue)
{
    assert(!(cfg.device_status & VIRTIO_STATUS_DRIVER_OK));
    packed_attach_calls++;
    last_attached_size = vr->size;
    active_packed_desc = vr->desc;
    __real_vring_packed_attach(dev, vr, queue);
}

int __wrap_vring_packed_submit_chain(
    struct vring_packed *vr, const struct vring_packed_desc *descriptors,
    unsigned count, uint16_t id, uint16_t *head, uint8_t *head_wrap)
{
    packed_submit_calls++;
    packed_submit_count = count;
    int rc = __real_vring_packed_submit_chain(vr, descriptors, count, id,
                                              head, head_wrap);
    if (rc == 0) {
        packed_submit_head = *head;
        packed_submit_wrap = *head_wrap;
        for (unsigned i = 0; i < count && i < 3; i++)
            submitted_descs[i] = vr->desc[(*head + i) % vr->size];
    }
    return rc;
}

void virtio_pci_kick(struct virtio_dev *dev, uint16_t queue)
{
    (void)dev;
    assert(queue == expected_kick_queue);
    if (allow_kick_before_driver_ok)
        assert(!(cfg.device_status & VIRTIO_STATUS_DRIVER_OK));
    else
        assert((cfg.device_status & VIRTIO_STATUS_DRIVER_OK) != 0);
    kicks++;
    if (wedge_on_kick) {
        cfg.device_status = 0;
        return;
    }
    if (packed_complete_on_kick && active_packed_desc != NULL) {
        uint16_t used_flags = packed_submit_wrap
            ? (VRING_PACKED_DESC_F_AVAIL | VRING_PACKED_DESC_F_USED)
            : 0;
        active_packed_desc[packed_submit_head].flags = used_flags;
        return;
    }
    if (complete_on_kick && active_ring != NULL) {
        uint16_t slot = active_ring->used->idx % active_ring->size;
        active_ring->used->ring[slot] =
            (struct vring_used_elem){ .id = 0, .len = 1 };
        active_ring->used->idx++;
    }
}

static void reset_fixture(uint16_t max_q, uint32_t features_hi)
{
    memset(&cfg, 0, sizeof(cfg));
    advertised_queue_size = max_q;
    device_features_hi = features_hi;
    cfg.device_feature = features_hi;
    cfg.device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                        VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK;
    cfg.num_queues = 1;
    cfg.queue_size = max_q;

    active_ring = NULL;
    active_packed_desc = NULL;
    memset(submitted_descs, 0, sizeof(submitted_descs));
    reject_features_ok = 0;
    inject_needs_reset_on_attach = 0;
    allow_kick_before_driver_ok = 0;
    complete_on_kick = 0;
    wedge_on_kick = 0;
    packed_complete_on_kick = 0;
    kicks = 0;
    reset_calls = 0;
    attach_calls = 0;
    packed_attach_calls = 0;
    packed_submit_calls = 0;
    packed_submit_count = 0;
    packed_submit_head = 0;
    packed_submit_wrap = 0;
    usleep_calls = 0;
    kick_usleep_calls = 0;
    expected_kick_queue = 0;
    last_attached_size = 0;
    vv_wait_scale = 1;
}

static test_result_t run_dev_test(const char *name, struct virtio_dev *dev)
{
    struct test_entry *entry = test_find(name);
    assert(entry != NULL);
    test_dev_fn fn = (test_dev_fn)entry->fn;
    test_result_t r = fn(dev);
    active_ring = NULL;
    return r;
}

static test_result_t run_vring_test(const char *name, struct virtio_dev *dev,
                                    struct vring *vr)
{
    struct test_entry *entry = test_find(name);
    assert(entry != NULL);
    test_fn fn = (test_fn)entry->fn;
    test_result_t r = fn(dev, vr);
    active_ring = NULL;
    return r;
}

static test_result_t run_packed_test(const char *name, struct virtio_dev *dev,
                                     struct vring_packed *pvr)
{
    struct test_entry *entry = test_find(name);
    assert(entry != NULL);
    test_packed_fn fn = (test_packed_fn)entry->fn;
    test_result_t r = fn(dev, pvr);
    active_ring = NULL;
    active_packed_desc = NULL;
    return r;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *scenario = argv[1];

    const uint32_t base_hi = (1u << (VIRTIO_F_VERSION_1 - 32));
    const uint32_t packed_iommu_hi =
        (1u << (VIRTIO_F_VERSION_1 - 32)) |
        (1u << (VIRTIO_F_ACCESS_PLATFORM - 32)) |
        (1u << (VIRTIO_F_RING_PACKED - 32));

    struct virtio_dev dev = {
        .common = &cfg,
        .common_length = sizeof(cfg),
    };

    if (!strcmp(scenario, "D0035-clamp-8")) {
        reset_fixture(8, base_hi);
        complete_on_kick = 1;
        struct vring initial;
        vring_alloc(&initial, 8);
        initial.queue = 0;
        active_ring = &initial;

        test_result_t r = run_vring_test("D0035", &dev, &initial);
        assert(r == TEST_PASS);
        assert(reset_calls == 1);
        assert(attach_calls == 1);
        assert(last_attached_size == 8);
        assert(cfg.queue_size == 8);
        assert(usleep_calls >= 1);
        assert(kicks == 2);
    } else if (!strcmp(scenario, "D0035-zero-q")) {
        reset_fixture(0, base_hi);
        complete_on_kick = 1;
        struct vring initial;
        vring_alloc(&initial, 8);
        initial.queue = 0;
        active_ring = &initial;

        test_result_t r = run_vring_test("D0035", &dev, &initial);
        assert(r == TEST_FAIL);
        assert(attach_calls == 0);
        assert(usleep_calls >= 1);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "D0035-features-rejected")) {
        reset_fixture(8, base_hi);
        reject_features_ok = 1;
        complete_on_kick = 1;
        struct vring initial;
        vring_alloc(&initial, 8);
        initial.queue = 0;
        active_ring = &initial;

        test_result_t r = run_vring_test("D0035", &dev, &initial);
        assert(r == TEST_FAIL);
        assert(attach_calls == 0);
        assert(usleep_calls >= 1);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "T0086-features-rejected")) {
        reset_fixture(16, base_hi);
        reject_features_ok = 1;

        test_result_t r = run_dev_test("T0086", &dev);
        assert(r == TEST_FAIL);
        assert(kicks == 0);
    } else if (!strcmp(scenario, "T0086-clamp-8")) {
        reset_fixture(8, base_hi);

        test_result_t r = run_dev_test("T0086", &dev);
        assert(r == TEST_REJECT);
        assert(cfg.queue_size == 8);
        assert(cfg.queue_enable == 1);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "T0086-small-q2")) {
        reset_fixture(2, base_hi);

        test_result_t r = run_dev_test("T0086", &dev);
        assert(r == TEST_SKIP);
        assert(kicks == 0);
    } else if (!strcmp(scenario, "T0086-zero-q")) {
        reset_fixture(0, base_hi);

        test_result_t r = run_dev_test("T0086", &dev);
        assert(r == TEST_FAIL);
        assert(kicks == 0);
    } else if (!strcmp(scenario, "S0020-preserves-needs-reset")) {
        reset_fixture(8, base_hi);
        inject_needs_reset_on_attach = 1;
        complete_on_kick = 1;

        test_result_t r = run_dev_test("S0020", &dev);
        assert(r == TEST_PASS);
        assert(attach_calls == 1);
        assert(last_attached_size == 8);
        assert(cfg.queue_size == 8);
        assert((cfg.device_status & VIRTIO_STATUS_NEEDS_RESET) != 0);
        assert((cfg.device_status & VIRTIO_STATUS_DRIVER_OK) != 0);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "S0094-clamp-8")) {
        reset_fixture(8, base_hi);
        allow_kick_before_driver_ok = 1;
        struct vring dummy = { 0 };

        test_result_t r = run_vring_test("S0094", &dev, &dummy);
        assert(r == TEST_PASS);
        assert(attach_calls == 1);
        assert(last_attached_size == 8);
        assert(cfg.queue_size == 8);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "S0094-zero-q")) {
        reset_fixture(0, base_hi);
        allow_kick_before_driver_ok = 1;
        struct vring dummy = { 0 };

        test_result_t r = run_vring_test("S0094", &dev, &dummy);
        assert(r == TEST_FAIL);
        assert(attach_calls == 0);
        assert(kicks == 0);
    } else if (!strcmp(scenario, "P0074-clamp-8")) {
        reset_fixture(8, packed_iommu_hi);
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_REJECT);
        assert(packed_attach_calls == 1);
        assert(packed_submit_calls == 1);
        assert(packed_submit_count == 3);
        assert(last_attached_size == 8);
        assert(cfg.queue_size == 8);
        assert(submitted_descs[0].len == sizeof(struct virtio_blk_outhdr));
        assert((submitted_descs[0].flags &
                (VRING_PACKED_DESC_F_NEXT | VRING_PACKED_DESC_F_WRITE |
                 VRING_PACKED_DESC_F_AVAIL | VRING_PACKED_DESC_F_USED)) ==
               (VRING_PACKED_DESC_F_NEXT | VRING_PACKED_DESC_F_AVAIL));
        assert(submitted_descs[1].len == 512);
        assert((submitted_descs[1].flags &
                (VRING_PACKED_DESC_F_NEXT | VRING_PACKED_DESC_F_WRITE |
                 VRING_PACKED_DESC_F_AVAIL | VRING_PACKED_DESC_F_USED)) ==
               (VRING_PACKED_DESC_F_NEXT | VRING_PACKED_DESC_F_WRITE |
                VRING_PACKED_DESC_F_AVAIL));
        assert(submitted_descs[2].len == 1);
        assert((submitted_descs[2].flags &
                (VRING_PACKED_DESC_F_NEXT | VRING_PACKED_DESC_F_WRITE |
                 VRING_PACKED_DESC_F_AVAIL | VRING_PACKED_DESC_F_USED)) ==
               (VRING_PACKED_DESC_F_WRITE | VRING_PACKED_DESC_F_AVAIL));
        assert(kicks == 1);
    } else if (!strcmp(scenario, "P0074-unscaled-reject")) {
        reset_fixture(8, packed_iommu_hi);
        vv_wait_scale = 10;
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_REJECT);
        assert(packed_submit_calls == 1);
        assert(kicks == 1);
        assert(kick_usleep_calls == (unsigned)(VV_TIMEOUT_MS / 10));
    } else if (!strcmp(scenario, "P0074-wedged")) {
        reset_fixture(8, packed_iommu_hi);
        wedge_on_kick = 1;
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_WEDGED);
        assert(packed_submit_calls == 1);
        assert(kicks == 1);
    } else if (!strcmp(scenario, "P0074-unexpected-pass")) {
        reset_fixture(8, packed_iommu_hi);
        packed_complete_on_kick = 1;
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_PASS);
        assert(packed_submit_calls == 1);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);
    } else if (!strcmp(scenario, "vv-kick-expect-reject-packed")) {
        struct vring_packed_desc descs[4] = { 0 };
        struct vring_packed pvr = {
            .desc = descs,
            .size = 4,
            .queue = 2,
        };
        const uint16_t used1 =
            VRING_PACKED_DESC_F_AVAIL | VRING_PACKED_DESC_F_USED;

        /* wrap=1 already used before kick -> immediate TEST_PASS */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        descs[1].flags = used1;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 1, 1, 0) == TEST_PASS);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);

        /* wrap=1 stale wrap (flags=0) -> TEST_REJECT */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        descs[1].flags = 0;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 1, 1, 0) ==
               TEST_REJECT);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);

        /* wrap=0 used (flags=0) -> immediate TEST_PASS */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        descs[2].flags = 0;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 2, 0, 0) == TEST_PASS);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);

        /* wrap=0 stale wrap (AVAIL|USED) -> TEST_REJECT */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        descs[2].flags = used1;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 2, 0, 0) ==
               TEST_REJECT);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);

        /* wrap=1 synchronous completion during kick -> immediate TEST_PASS */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        descs[3].flags = VRING_PACKED_DESC_F_AVAIL;
        active_packed_desc = descs;
        packed_submit_head = 3;
        packed_submit_wrap = 1;
        packed_complete_on_kick = 1;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 3, 1, 0) == TEST_PASS);
        assert(kicks == 1);
        assert(kick_usleep_calls == 0);

        /* Silent live device stays unscaled under vv_wait_scale */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        vv_wait_scale = 10;
        descs[0].flags = VRING_PACKED_DESC_F_AVAIL;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 0, 1, 20) ==
               TEST_REJECT);
        assert(kicks == 1);
        assert(kick_usleep_calls == 2);

        /* Reset device (status == 0) reports TEST_WEDGED */
        reset_fixture(4, packed_iommu_hi);
        expected_kick_queue = 2;
        wedge_on_kick = 1;
        descs[0].flags = VRING_PACKED_DESC_F_AVAIL;
        assert(vv_kick_expect_reject_packed(&dev, &pvr, 0, 1, 20) ==
               TEST_WEDGED);
        assert(kicks == 1);
        assert(kick_usleep_calls == 2);
    } else if (!strcmp(scenario, "P0074-small-q2")) {
        reset_fixture(2, packed_iommu_hi);
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_SKIP);
        assert(packed_attach_calls == 0);
        assert(kicks == 0);
    } else if (!strcmp(scenario, "P0074-zero-q")) {
        reset_fixture(0, packed_iommu_hi);
        struct vring_packed dummy = { 0 };

        test_result_t r = run_packed_test("P0074", &dev, &dummy);
        assert(r == TEST_FAIL);
        assert(packed_attach_calls == 0);
        assert(kicks == 0);
    } else {
        assert(!"unknown scenario");
    }

    return 0;
}

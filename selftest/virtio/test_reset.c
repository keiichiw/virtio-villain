/* SPDX-License-Identifier: Apache-2.0 */
/* Renaming main removes its implicit return. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#define main guest_main
#include "../../bin/virtio/init.c"
#undef main
#pragma GCC diagnostic pop

#include <assert.h>
#include <errno.h>

#include "virtio/blk_reset_helpers.h"
#include "../../tests/virtio/net/n0108_mq_config_queue_reset.c"
#include "../../tests/virtio/net/n0130_iommu_tx_straddle.c"

static struct virtio_pci_common_cfg cfg;
static struct vring *control;
static const char *scenario;
static unsigned waits;
static unsigned kicks;
static unsigned feature_inits;
static unsigned feature_io;
static uint32_t feature_words[4];

static int access_platform_init(struct virtio_dev *dev)
{
    assert(dev->common == &cfg);
    feature_inits++;
    if (!strcmp(scenario, "features-control-failure") ||
        (!strcmp(scenario, "features-recovery-failure") && feature_inits == 2))
        return -1;
    cfg.device_status = VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                        VIRTIO_STATUS_FEATURES_OK;
    return 0;
}

static void access_platform_reset(struct virtio_dev *dev)
{
    assert(dev->common == &cfg && feature_inits == 1);
    cfg.device_status = 0;
}

static void access_platform_write32(volatile void *address, uint32_t value)
{
    if (address == &cfg.driver_feature) {
        assert(cfg.driver_feature_select < 4);
        feature_words[cfg.driver_feature_select] = value;
    }
    rig_mmio_write32(address, value);
}

static uint8_t access_platform_status(const volatile void *address)
{
    assert(address == &cfg.device_status);
    if (cfg.device_status & VIRTIO_STATUS_FEATURES_OK) {
        assert(!(cfg.device_status & VIRTIO_STATUS_DRIVER_OK));
        assert(feature_words[0] == 0 &&
               feature_words[1] == (1u << (VIRTIO_F_VERSION_1 - 32)) &&
               feature_words[2] == 0 && feature_words[3] == 0);
        if (strncmp(scenario, "features-accept-", 16))
            cfg.device_status &= ~VIRTIO_STATUS_FEATURES_OK;
        if (!strcmp(scenario, "features-invalid-status"))
            cfg.device_status &= ~VIRTIO_STATUS_DRIVER;
    }
    return cfg.device_status;
}

#define virtio_pci_init access_platform_init
#define virtio_pci_reset access_platform_reset
#define rig_mmio_write32 access_platform_write32
#define rig_mmio_read8 access_platform_status
#include "virtio/access_platform_helpers.h"
#undef rig_mmio_read8
#undef rig_mmio_write32
#undef virtio_pci_reset
#undef virtio_pci_init

static test_result_t access_platform_io(struct virtio_dev *dev,
                                         struct vring *queues)
{
    assert(dev->common == &cfg && feature_inits == 2);
    assert(cfg.device_status == (VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                                 VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK));
    assert(queues[0].queue == 0 && queues[1].queue == 1);
    assert(queues[0].used->idx == 0 && queues[1].used->idx == 0);
    feature_io++;
    return !strcmp(scenario, "features-io-failure") ? TEST_FAIL : TEST_PASS;
}

static void check_access_platform(void)
{
    cfg.num_queues = 2;
    cfg.queue_size = 16;
    cfg.device_feature = (1u << (VIRTIO_F_VERSION_1 - 32)) |
                         (1u << (VIRTIO_F_ACCESS_PLATFORM - 32));
    int required = strcmp(scenario, "features-accept-optional") &&
                   strcmp(scenario, "features-reject-optional");
    test_result_t expected = TEST_FAIL;
    unsigned inits = 1, io = 0;
    if (!strcmp(scenario, "features-absent")) {
        cfg.device_feature = 0;
        expected = TEST_SKIP;
        inits = 0;
    } else if (!strcmp(scenario, "features-reject") ||
               !strcmp(scenario, "features-reject-optional") ||
               !strcmp(scenario, "features-accept-optional")) {
        expected = !strcmp(scenario, "features-reject-optional") ?
                   TEST_REJECT : TEST_PASS;
        inits = 2;
        io = 1;
    } else if (!strcmp(scenario, "features-recovery-failure")) {
        inits = 2;
    } else if (!strcmp(scenario, "features-io-failure")) {
        inits = 2;
        io = 1;
    }
    struct virtio_dev dev = {.common = &cfg};
    assert(vv_check_access_platform_omission(&dev, required,
                                             access_platform_io) == expected);
    assert(feature_inits == inits && feature_io == io);
}

static void check_translation_probe(void)
{
    struct iommu_dma ctx = {.endpoint = 32};
    ctx.events.used = rig_alloc_pages(1);
    ctx.events.used->idx = 1;
    ctx.events.used->ring[0].len = sizeof(struct virtio_iommu_fault);
    struct virtio_iommu_fault fault = {
        .reason = VIRTIO_IOMMU_FAULT_R_MAPPING,
        .flags = VIRTIO_IOMMU_FAULT_F_ADDRESS,
        .endpoint = ctx.endpoint,
        .address = TX_PROBE_IOVA,
    };
    enum tx_outcome outcome = TX_RETURNED;
    test_result_t expected = TEST_PASS;
    if (!strcmp(scenario, "fault-no-progress")) {
        outcome = TX_NOPROGRESS;
    } else if (!strcmp(scenario, "fault-wedge")) {
        ctx.events.used->idx = 0;
        outcome = TX_WEDGED;
    } else if (!strcmp(scenario, "fault-absent")) {
        ctx.events.used->idx = 0;
        expected = TEST_REJECT;
    } else if (!strcmp(scenario, "fault-wrong-endpoint")) {
        fault.endpoint++;
        expected = TEST_FAIL;
    } else if (!strcmp(scenario, "fault-wrong-address")) {
        fault.address++;
        expected = TEST_FAIL;
    } else if (!strcmp(scenario, "fault-no-address")) {
        fault.flags = 0;
        expected = TEST_FAIL;
    } else if (!strcmp(scenario, "fault-short")) {
        ctx.events.used->ring[0].len--;
        expected = TEST_FAIL;
    } else {
        assert(!strcmp(scenario, "fault-valid"));
    }
    assert(translation_probe_result(&ctx, &fault, outcome) == expected);
}

static void check_packed_init(void)
{
    struct virtio_dev dev = {.common = &cfg};
    cfg.device_status = 0;
    cfg.device_feature = !strcmp(scenario, "packed-supported") ?
                         (1u << (VIRTIO_F_VERSION_1 - 32)) |
                         (1u << (VIRTIO_F_RING_PACKED - 32)) : 0;
    int result = virtio_pci_init_packed(&dev);
    if (!strcmp(scenario, "packed-supported")) {
        assert(result == 0);
        assert(cfg.device_status ==
               (VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
                VIRTIO_STATUS_FEATURES_OK));
        assert(cfg.driver_feature & (1u << (VIRTIO_F_RING_PACKED - 32)));
    } else {
        assert(result == -ENOTSUP);
        assert(cfg.device_status ==
               (VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER));
        assert(cfg.driver_feature == 0 && cfg.queue_enable == 0);
    }
}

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
    waits++;
    cfg.queue_enable = 0;
    if (waits >= 2 && strcmp(scenario, "timeout") &&
        strcmp(scenario, "mq-reset-failure"))
        cfg.queue_reset = 0;
    return 0;
}

void __wrap_virtio_pci_kick(struct virtio_dev *dev, uint16_t queue)
{
    (void)dev;
    assert(queue == 4);
    kicks++;
    struct virtio_net_ctrl_hdr *header = (void *)(uintptr_t)control->desc[0].addr;
    struct virtio_net_ctrl_mq_pairs *pairs = (void *)(uintptr_t)control->desc[1].addr;
    uint8_t *status = (void *)(uintptr_t)control->desc[2].addr;
    assert(header->class == VIRTIO_NET_CTRL_MQ);
    assert(header->command == VIRTIO_NET_CTRL_MQ_VQ_PAIRS_SET);
    assert(pairs->virtqueue_pairs == 1);
    if (strcmp(scenario, "mq-missing-ack"))
        *status = !strcmp(scenario, "mq-error-ack") ? VIRTIO_NET_ERR : VIRTIO_NET_OK;
    control->used->ring[0].id = 0;
    control->used->ring[0].len = !strcmp(scenario, "mq-bad-length") ? 2 : 1;
    control->used->idx = 1;
}

static void check_canaries(void)
{
    struct vring ring = {.used = rig_alloc_pages(1)};
    struct vv_host_sync sync = {
        .ring = &ring, .data = rig_alloc_pages(1), .status = rig_alloc_pages(1),
    };
    uint8_t *buffers[] = {sync.data, sync.status, (uint8_t *)ring.used};
    blk_reset_poison(&sync);
    assert(blk_reset_check(&sync) == TEST_PASS);
    for (unsigned buffer = 0; buffer < 3; buffer++) {
        buffers[buffer][PAGE_SIZE - 1] ^= 1;
        assert(blk_reset_check(&sync) == TEST_FAIL);
        buffers[buffer][PAGE_SIZE - 1] ^= 1;
    }
    assert(blk_reset_check(&sync) == TEST_PASS);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    scenario = argv[1];
    if (!strncmp(scenario, "features-", 9)) {
        check_access_platform();
        return 0;
    }
    if (!strncmp(scenario, "fault-", 6)) {
        check_translation_probe();
        return 0;
    }
    if (!strcmp(scenario, "xfail")) {
        struct test_entry test = {.flags = TEST_FLAG_XFAIL};
        assert(virtio_apply_xfail(&test, TEST_PASS) == TEST_XPASS);
        assert(virtio_apply_xfail(&test, TEST_FAIL) == TEST_XFAIL);
        assert(virtio_apply_xfail(&test, TEST_WEDGED) == TEST_XFAIL);
        assert(virtio_apply_xfail(&test, TEST_REJECT) == TEST_REJECT);
        assert(virtio_apply_xfail(&test, TEST_SKIP) == TEST_SKIP);
        test.flags = 0;
        assert(virtio_apply_xfail(&test, TEST_FAIL) == TEST_FAIL);
        assert(virtio_apply_xfail(&test, TEST_PASS) == TEST_PASS);
        return 0;
    }
    if (!strncmp(scenario, "packed-", 7)) {
        check_packed_init();
        return 0;
    }
    cfg.queue_enable = 1;
    cfg.queue_size = 4;
    cfg.num_queues = 5;
    cfg.device_feature = (1u << (VIRTIO_F_RING_RESET % 32)) |
                         (1u << VIRTIO_NET_F_MQ) | (1u << VIRTIO_NET_F_CTRL_VQ);
    struct virtio_dev dev = {.common = &cfg, .common_length = sizeof(cfg)};
    if (!strcmp(scenario, "canaries")) {
        check_canaries();
    } else if (!strncmp(scenario, "mq-", 3)) {
        struct virtio_net_config net = {.max_virtqueue_pairs = 2};
        dev.device_cfg = &net;
        dev.device_cfg_length = sizeof(net);
        struct vring ring;
        vring_alloc(&ring, 4);
        ring.queue = 4;
        control = &ring;
        test_result_t result = test_net_mq_during_reset(&dev, &ring);
        assert(result == (!strcmp(scenario, "mq-good") ? TEST_PASS : TEST_FAIL));
        assert(kicks == (!strcmp(scenario, "mq-reset-failure") ? 0u : 1u));
    } else if (!strcmp(scenario, "absent")) {
        dev.common_length = offsetof(struct virtio_pci_common_cfg, queue_reset);
        cfg.queue_select = 7;
        assert(virtio_pci_queue_reset(&dev, 2) == -1);
        assert(cfg.queue_select == 7 && cfg.queue_reset == 0 && waits == 0);
    } else {
        int result = virtio_pci_queue_reset(&dev, 2);
        assert(cfg.queue_select == 2);
        if (!strcmp(scenario, "timeout")) {
            assert(result == -1 && waits == 1000 && cfg.queue_reset == 1);
        } else {
            assert(result == 0 && waits == 2 && cfg.queue_reset == 0);
        }
    }
    return 0;
}

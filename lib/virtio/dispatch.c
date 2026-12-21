/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Shared Virtio test catalog, verdict remapping and test dispatch used by
 * both the guest init binary (bin/virtio/init.c) and the userspace oracle
 * runner (bin/virtio/oracle.c).
 */
#include "virtio/virtio_dispatch.h"
#include "rig/catalog.h"
#include "virtio/virtio_mmio.h"
#include "virtio/virtio_pci.h"
#include "virtio/vring.h"
#include "virtio/vring_packed.h"

#include <errno.h>
#include <string.h>

#define QUEUE_SIZE    16u
#define VV_MAX_QUEUES 16u

void virtio_list_tests_tsv(FILE *out)
{
    int n = test_count();
    for (int i = 0; i < n; i++) {
        struct test_entry *t = test_get(i);
        char version[16];
        snprintf(version, sizeof(version), "%u.%u",
                 t->spec_version >> 8, t->spec_version & 0xff);
        rig_catalog_write(out, t->name, t->desc, version, t->spec_section);
        fprintf(out, "\t0x%04x\t%u\t0x%016llx%016llx\t%u\n",
                t->device_id, t->flags,
                (unsigned long long)(t->required_features >> 64),
                (unsigned long long)t->required_features,
                t->min_queues);
    }
}

test_result_t virtio_apply_xfail(const struct test_entry *t, test_result_t r)
{
    if (!(t->flags & TEST_FLAG_XFAIL))
        return r;
    if (r == TEST_PASS)
        return TEST_XPASS;
    if (r == TEST_FAIL || r == TEST_WEDGED)
        return TEST_XFAIL;
    return r;
}

uint16_t virtio_queue_size_for(struct virtio_dev *dev, uint16_t q)
{
    dev->common->queue_select = q;
    __sync_synchronize();
    uint16_t max = dev->common->queue_size;
    if (max != 0 && QUEUE_SIZE > max)
        return max;
    return QUEUE_SIZE;
}

uint16_t virtio_test_queue_for(const struct test_entry *t, uint16_t nq)
{
    if (t->queue_idx == 0xFF)
        return nq - 1;
    if (t->queue_idx > 0)
        return t->queue_idx - 1;
    if (nq > 1 && (t->device_id == VIRTIO_PCI_DEVICE_NET ||
                   t->device_id == VIRTIO_PCI_DEVICE_VSOCK))
        return 1;
    return 0;
}

static test_result_t dispatch_split(struct test_entry *t)
{
    struct virtio_dev dev;

    if (virtio_pci_find(t->device_id, &dev) < 0) {
        printf("[SKIP] %s (no device 0x%04x)\n", t->name, t->device_id);
        return TEST_SKIP;
    }

    if (virtio_pci_init_features(&dev, t->required_features) < 0) {
        printf("[FAIL] %s (device init failed)\n", t->name);
        return TEST_FAIL;
    }

    uint16_t nq = dev.common->num_queues;
    if (nq == 0)
        nq = 1;

    struct vring queues[VV_MAX_QUEUES];
    for (uint16_t q = 0; q < nq && q < VV_MAX_QUEUES; q++) {
        vring_alloc(&queues[q], virtio_queue_size_for(&dev, q));
        vring_attach(&dev, &queues[q], q);
    }

    uint16_t test_q = virtio_test_queue_for(t, nq);
    if (test_q >= nq || test_q >= VV_MAX_QUEUES) {
        printf("[SKIP] %s (queue %u absent)\n", t->name, test_q);
        return TEST_SKIP;
    }
    if ((t->flags & TEST_FLAG_DUAL_Q) && nq > VV_MAX_QUEUES) {
        printf("[SKIP] %s (queue %u absent)\n", t->name, nq - 1);
        return TEST_SKIP;
    }

    dev.common->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    test_result_t result;
    if (t->flags & TEST_FLAG_CONTROL_Q) {
        test_dual_q_fn fn = (test_dual_q_fn)t->fn;
        result = fn(&dev, &queues[0], &queues[test_q]);
    } else if (t->flags & TEST_FLAG_DUAL_Q) {
        test_dual_q_fn fn = (test_dual_q_fn)t->fn;
        result = fn(&dev, &queues[test_q], &queues[nq - 1]);
    } else if (t->flags & TEST_FLAG_DEV_ONLY) {
        test_dev_fn fn = (test_dev_fn)t->fn;
        result = fn(&dev);
    } else {
        test_fn fn = (test_fn)t->fn;
        result = fn(&dev, &queues[test_q]);
    }
    result = virtio_apply_xfail(t, result);
    printf("[%s] %s\n", rig_result_name(result), t->name);

    virtio_pci_reset(&dev);
    return result;
}

static test_result_t dispatch_packed(struct test_entry *t)
{
    struct virtio_dev dev;

    if (virtio_pci_find(t->device_id, &dev) < 0) {
        printf("[SKIP] %s (no device 0x%04x)\n", t->name, t->device_id);
        return TEST_SKIP;
    }

    int init_result = virtio_pci_init_packed_features(&dev, (uint64_t)t->required_features);
    if (init_result == -ENOTSUP) {
        printf("[SKIP] %s (packed queues not supported)\n", t->name);
        return TEST_SKIP;
    }
    if (init_result < 0) {
        printf("[FAIL] %s (packed device init failed)\n", t->name);
        return TEST_FAIL;
    }

    uint16_t nq = dev.common->num_queues;
    if (nq == 0)
        nq = 1;

    struct vring_packed queues[VV_MAX_QUEUES];
    for (uint16_t q = 0; q < nq && q < VV_MAX_QUEUES; q++) {
        vring_packed_alloc(&queues[q], virtio_queue_size_for(&dev, q));
        vring_packed_attach(&dev, &queues[q], q);
    }

    uint16_t test_q = virtio_test_queue_for(t, nq);
    if (test_q >= nq || test_q >= VV_MAX_QUEUES) {
        printf("[SKIP] %s (queue %u absent)\n", t->name, test_q);
        return TEST_SKIP;
    }
    if ((t->flags & TEST_FLAG_DUAL_Q) && nq > VV_MAX_QUEUES) {
        printf("[SKIP] %s (queue %u absent)\n", t->name, nq - 1);
        return TEST_SKIP;
    }

    dev.common->device_status |= VIRTIO_STATUS_DRIVER_OK;
    __sync_synchronize();

    test_packed_fn fn = (test_packed_fn)t->fn;
    test_result_t result = virtio_apply_xfail(t, fn(&dev, &queues[test_q]));
    printf("[%s] %s\n", rig_result_name(result), t->name);

    virtio_pci_reset(&dev);
    return result;
}

static test_result_t dispatch_mmio(struct test_entry *t)
{
    struct virtio_mmio_dev dev;
    test_mmio_fn fn = (test_mmio_fn)t->fn;
    uint32_t device_id = 0;
    if (!(t->flags & TEST_FLAG_MMIO)) {
        extern const struct mmio_test_variant __start_mmio_variants[]
            __attribute__((weak));
        extern const struct mmio_test_variant __stop_mmio_variants[]
            __attribute__((weak));
        fn = NULL;
        if (__start_mmio_variants && __stop_mmio_variants) {
            for (const struct mmio_test_variant *v = __start_mmio_variants;
                 v < __stop_mmio_variants; v++) {
                if (strcmp(t->name, v->name) == 0) {
                    fn = v->fn;
                    device_id = v->device_id;
                    break;
                }
            }
        }
        if (!fn) {
            printf("[SKIP] %s (no MMIO implementation)\n", t->name);
            return TEST_SKIP;
        }
    }

    if (virtio_mmio_find_type(&dev, device_id) < 0) {
        printf("[SKIP] %s (no MMIO device found)\n", t->name);
        return TEST_SKIP;
    }
    if (device_id && dev.device_id != device_id) {
        printf("[SKIP] %s (no MMIO device type %u)\n", t->name, device_id);
        return TEST_SKIP;
    }

    test_result_t result = virtio_apply_xfail(t, fn(&dev));
    printf("[%s] %s\n", rig_result_name(result), t->name);

    virtio_mmio_reset(&dev);
    return result;
}

test_result_t virtio_dispatch_test(struct test_entry *t, bool force_mmio)
{
    test_result_t r;
    if (force_mmio || (t->flags & TEST_FLAG_MMIO))
        r = dispatch_mmio(t);
    else if (t->flags & TEST_FLAG_PACKED)
        r = dispatch_packed(t);
    else
        r = dispatch_split(t);
    fflush(stdout);
    return r;
}

/* SPDX-License-Identifier: Apache-2.0 */
#ifndef VIRTIO_DISPATCH_H
#define VIRTIO_DISPATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "virtio/virtio_test.h"

/* Print TAB-separated test catalog matching the Python runner contract. */
void virtio_list_tests_tsv(FILE *out);

/* Apply TEST_FLAG_XFAIL verdict remapping. */
test_result_t virtio_apply_xfail(const struct test_entry *t, test_result_t r);

/* Clamp the requested queue size to the device maximum. */
uint16_t virtio_queue_size_for(struct virtio_dev *dev, uint16_t q);

/* Select the virtqueue index driven by a registered test. */
uint16_t virtio_test_queue_for(const struct test_entry *t, uint16_t nq);

/*
 * Run a single registered Virtio test (MMIO, packed PCI, or split PCI),
 * print its verdict line to stdout, reset the device, and return the
 * final (post-XFAIL) verdict.
 */
test_result_t virtio_dispatch_test(struct test_entry *t, bool force_mmio);

#endif /* VIRTIO_DISPATCH_H */

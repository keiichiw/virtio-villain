/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_GUEST_H
#define MACHINE_GUEST_H

#include "rig/appliance.h"
#include "machine/spec.h"

#define MACHINE_CONTRACT "machine-guest-v1"
#define MACHINE_ERROR_SIZE 256

/* Report one violation and continue, so a test lists every offending item. */
#define MACHINE_REPORT(failures, fmt, ...) do { \
    printf(RIG_TAG "-fail %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
    fflush(stdout); \
    ++(failures); \
} while (0)

#define REGISTER_MACHINE_TEST(id, fn, description, document, section) \
    RIG_REGISTER_TEST_SPEC(machine_registry, id, fn, description, document, section)

extern const struct rig_test_entry __start_machine_registry[];
extern const struct rig_test_entry __stop_machine_registry[];

#endif

/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TLFS_GUEST_H
#define TLFS_GUEST_H

#include <stdint.h>
#include "rig/appliance.h"
#include "tlfs/spec.h"

#define TLFS_CONTRACT "tlfs-guest-v1"
#define TLFS_EXIT_PORT 0x80

enum tlfs_instruction {
    TLFS_CPUID,
    TLFS_RDMSR,
};

struct tlfs_registers {
    uint32_t eax, ebx, ecx, edx;
};

/* Each probe starts a fresh child with the same enabled feature profile. */
test_result_t tlfs_probe(enum tlfs_instruction instruction, struct tlfs_registers *regs);
int tlfs_preflight(void);
void tlfs_install_payload(void *dest, enum tlfs_instruction instruction);

#define REGISTER_TLFS_TEST(id, fn, description, edition, section) \
    RIG_REGISTER_TEST_SPEC(tlfs_registry, id, fn, description, edition, section)

#define REGISTER_TLFS_TEST_XFAIL(id, fn, description, edition, section) \
    RIG_REGISTER_TEST_SPEC_XFAIL(tlfs_registry, id, fn, description, edition, section)

extern const struct rig_test_entry __start_tlfs_registry[];
extern const struct rig_test_entry __stop_tlfs_registry[];

#endif

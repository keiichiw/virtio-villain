/* SPDX-License-Identifier: Apache-2.0 */
#define RIG_TAG "tlfs"
#include "tlfs/guest.h"

static test_result_t guest_os_id(void *context)
{
    (void)context;
    struct tlfs_registers regs = {.eax = TLFS_HV_CPUID_FEATURES};
    test_result_t result = tlfs_probe(TLFS_CPUID, &regs);
    if (result != TEST_PASS)
        return result;
    if (!(regs.eax & TLFS_HV_ACCESS_HYPERCALL))
        TFAIL("child CPUID: expected hypercall MSR access, actual EAX=0x%x", regs.eax);
    regs = (struct tlfs_registers){.eax = UINT32_MAX, .ecx = TLFS_HV_MSR_GUEST_OS_ID,
                                  .edx = UINT32_MAX};
    result = tlfs_probe(TLFS_RDMSR, &regs);
    if (result != TEST_PASS)
        return result;
    if (regs.eax || regs.edx)
        TFAIL("initial guest OS ID: expected 0, actual EDX:EAX=0x%x:%08x", regs.edx, regs.eax);
    return TEST_PASS;
}

REGISTER_TLFS_TEST(TL0022, guest_os_id, "Guest OS ID MSR starts at zero",
                   TLFS_SPEC_V6_0B, "2.6");

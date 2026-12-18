/* SPDX-License-Identifier: Apache-2.0 */
#define RIG_TAG "tlfs"
#include "tlfs/guest.h"

static test_result_t vp_index(void *context)
{
    (void)context;
    struct tlfs_registers regs = {.eax = TLFS_HV_CPUID_INTERFACE};
    test_result_t result = tlfs_probe(TLFS_CPUID, &regs);
    if (result != TEST_PASS)
        return result;
    if (regs.eax != TLFS_HV_INTERFACE)
        TFAIL("child CPUID interface: expected Hv#1, actual EAX=0x%x", regs.eax);
    regs = (struct tlfs_registers){.eax = TLFS_HV_CPUID_FEATURES};
    result = tlfs_probe(TLFS_CPUID, &regs);
    if (result != TEST_PASS)
        return result;
    if (!(regs.eax & TLFS_HV_ACCESS_VP_INDEX))
        TFAIL("child CPUID: expected VP index access, actual EAX=0x%x", regs.eax);
    regs = (struct tlfs_registers){.eax = UINT32_MAX, .ecx = TLFS_HV_MSR_VP_INDEX,
                                  .edx = UINT32_MAX};
    result = tlfs_probe(TLFS_RDMSR, &regs);
    if (result != TEST_PASS)
        return result;
    if (regs.eax || regs.edx)
        TFAIL("child VP index: expected 0, actual EDX:EAX=0x%x:%08x", regs.edx, regs.eax);
    return TEST_PASS;
}

REGISTER_TLFS_TEST(TL0021, vp_index, "Guest reads the advertised VP index MSR",
                   TLFS_SPEC_V6_0B, "2.4");

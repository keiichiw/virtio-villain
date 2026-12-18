/* SPDX-License-Identifier: Apache-2.0 */
/*
 * TL0023: KVM enforces the VP index feature bit for guest MSR access.
 *
 * TLFS 6.0b section 2.4 defines the AccessVpIndex privilege in CPUID.
 * Requires KVM_CAP_HYPERV_ENFORCE_CPUID to enforce the guest feature bits.
 */
#define RIG_TAG "tlfs"
#include "tlfs/kvm.h"

static test_result_t vp_index_enforcement(void *context)
{
    (void)context;
    struct tlfs_registers regs;
    int guest_gp;
    test_result_t result = tlfs_kvm_probe_vp_index(1, &guest_gp, &regs);
    if (result != TEST_PASS)
        return result;
    if (guest_gp || regs.eax || regs.edx)
        TFAIL("advertised VP index MSR: expected VP index 0, actual #GP=%d EDX:EAX=0x%x:%08x",
              guest_gp, regs.edx, regs.eax);

    result = tlfs_kvm_probe_vp_index(0, &guest_gp, &regs);
    if (result != TEST_PASS)
        return result;
    if (!guest_gp)
        TFAIL("unadvertised VP index MSR: expected #GP, actual EDX:EAX=0x%x:%08x",
              regs.edx, regs.eax);
    return TEST_PASS;
}

REGISTER_TLFS_TEST(TL0023, vp_index_enforcement, "KVM enforces the VP index CPUID feature bit",
                   TLFS_SPEC_V6_0B, "2.4");

/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 10.2.3 maps the TPR MSR to the APIC TPR. The guest runs in 32 bit mode. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TPR_ALIAS);
}

REGISTER_TLFS_TEST(TL0049, test, "TPR MSR aliases the local APIC task priority",
                   TLFS_SPEC_V6_0B, "10.2.3");

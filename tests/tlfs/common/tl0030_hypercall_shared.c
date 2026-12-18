/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 3.13 defines a single hypercall interface MSR per partition. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_HYPERCALL_SHARED);
}

REGISTER_TLFS_TEST(TL0030, test, "Hypercall page register is shared across VPs",
                   TLFS_SPEC_V6_0B, "3.13");

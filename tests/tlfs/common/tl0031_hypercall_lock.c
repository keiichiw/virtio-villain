/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 3.13 prevents hypercall page relocation while locked. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_HYPERCALL_LOCK);
}

REGISTER_TLFS_TEST(TL0031, test, "Locked hypercall page cannot be relocated", TLFS_SPEC_V6_0B, "3.13");

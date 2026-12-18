/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 3.13 requires a nonzero guest OS ID to enable the page. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_HYPERCALL_LIFECYCLE);
}

REGISTER_TLFS_TEST(TL0024, test, "Guest OS ID controls hypercall page activation",
                   TLFS_SPEC_V6_0B, "3.13");

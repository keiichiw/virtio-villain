/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.7 starts the reference TSC MSR at zero with read write fields. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TSC_PAGE_CONTROL);
}

REGISTER_TLFS_TEST(TL0052, test, "Reference TSC page register keeps its programmed value",
                   TLFS_SPEC_V6_0B, "12.7");

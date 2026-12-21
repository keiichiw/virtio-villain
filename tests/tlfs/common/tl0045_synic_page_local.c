/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 gives each VP its own copy of the SynIC MSRs. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SYNIC_PAGE_LOCAL);
}

REGISTER_TLFS_TEST(TL0045, test, "SynIC page registers are local to each VP",
                   TLFS_SPEC_V6_0B, "11.8");

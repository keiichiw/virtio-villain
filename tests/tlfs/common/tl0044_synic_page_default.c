/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 gives SIEFP and SIMP an initial value of zero. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SYNIC_PAGE_DEFAULT);
}

REGISTER_TLFS_TEST(TL0044, test, "SynIC page registers start disabled", TLFS_SPEC_V6_0B, "11.8");

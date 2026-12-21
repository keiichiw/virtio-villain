/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 7.9 accumulates the run time of a VP in 100 ns units. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_VP_RUNTIME);
}

REGISTER_TLFS_TEST(TL0051, test, "VP runtime advances while the VP executes",
                   TLFS_SPEC_V6_0B, "7.9");

/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 defines independent SINT registers for each VP. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SINT_LOCAL);
}

REGISTER_TLFS_TEST(TL0033, test, "SynIC interrupt configuration is local to each VP",
                   TLFS_SPEC_V6_0B, "11.8");

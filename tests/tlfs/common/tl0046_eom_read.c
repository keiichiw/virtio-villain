/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 returns zero for EOM reads and ignores writes with empty queues. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_EOM_READ);
}

REGISTER_TLFS_TEST(TL0046, test, "EOM register reads zero with empty message queues",
                   TLFS_SPEC_V6_0B, "11.8");

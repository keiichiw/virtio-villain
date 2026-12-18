/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.5 makes a zero count disable the timer even with AutoEnable. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_STOP);
}

REGISTER_TLFS_TEST(TL0035, test, "Zero count disables an enabled synthetic timer",
                   TLFS_SPEC_V6_0B, "12.5");

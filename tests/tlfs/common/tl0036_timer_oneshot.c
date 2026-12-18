/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.5 disables a one shot timer after reaching its absolute deadline. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_ONESHOT);
}

REGISTER_TLFS_TEST(TL0036, test, "One shot timer delivers no earlier than its deadline and disables",
                   TLFS_SPEC_V6_0B, "12.5");

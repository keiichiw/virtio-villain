/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.5 makes a nonzero count enable the timer only with AutoEnable. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_AUTOENABLE);
}

REGISTER_TLFS_TEST(TL0034, test, "Synthetic timer count respects AutoEnable", TLFS_SPEC_V6_0B, "12.5");

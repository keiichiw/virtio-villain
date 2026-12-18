/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.5 gives each timer configuration register an initial value of zero. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_DEFAULT);
}

REGISTER_TLFS_TEST(TL0028, test, "All synthetic timers start disabled", TLFS_SPEC_V6_0B, "12.5");

/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.5 keeps a periodic timer enabled across expirations. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_PERIODIC);
}

REGISTER_TLFS_TEST(TL0037, test, "Periodic timer delivers repeatedly and remains enabled",
                   TLFS_SPEC_V6_0B, "12.5");

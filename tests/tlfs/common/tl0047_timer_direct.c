/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.2 asserts the APIC vector of a direct timer instead of a message. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_TIMER_DIRECT);
}

REGISTER_TLFS_TEST(TL0047, test, "Direct synthetic timer interrupts its APIC vector",
                   TLFS_SPEC_V6_0B, "12.2");

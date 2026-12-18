/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.4 defines the reference counter MSR as read only. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_CLOCK_READ_ONLY);
}

REGISTER_TLFS_TEST(TL0029, test, "Partition reference counter rejects guest writes",
                   TLFS_SPEC_V6_0B, "12.4");

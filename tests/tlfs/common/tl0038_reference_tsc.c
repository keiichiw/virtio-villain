/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.7 defines how to read reference time from a stable TSC page. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_REFERENCE_TSC);
}

REGISTER_TLFS_TEST(TL0038, test, "Reference TSC page tracks the partition reference counter",
                   TLFS_SPEC_V6_0B, "12.7");

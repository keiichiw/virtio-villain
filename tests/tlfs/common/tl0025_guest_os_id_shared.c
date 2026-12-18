/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 2.6 defines one guest OS ID for the partition. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_OS_ID_SHARED);
}

REGISTER_TLFS_TEST(TL0025, test, "Guest OS ID is shared across VPs", TLFS_SPEC_V6_0B, "2.6");

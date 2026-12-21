/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 defines SynIC version 0x00000001. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SYNIC_VERSION);
}

REGISTER_TLFS_TEST(TL0042, test, "SynIC version register reports version one",
                   TLFS_SPEC_V6_0B, "11.8");

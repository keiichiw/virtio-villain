/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 gives SCONTROL an initial value of zero. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SYNIC_DEFAULT);
}

REGISTER_TLFS_TEST(TL0032, test, "SynIC control starts disabled", TLFS_SPEC_V6_0B, "11.8");

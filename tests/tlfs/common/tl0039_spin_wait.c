/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 14.5 permits only HV_STATUS_SUCCESS from HvNotifyLongSpinWait. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SPIN_WAIT);
}

REGISTER_TLFS_TEST(TL0039, test, "Long spin wait hypercall through the hypercall page succeeds",
                   TLFS_SPEC_V6_0B, "14.5");

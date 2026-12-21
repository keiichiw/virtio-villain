/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 10.2.3 raises #GP for reads of the write only EOI MSR. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_EOI_WRITE_ONLY);
}

REGISTER_TLFS_TEST(TL0050, test, "EOI MSR rejects guest reads", TLFS_SPEC_V6_0B, "10.2.3");

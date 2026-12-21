/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 raises #GP for writes to the read only SVERSION register. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SYNIC_VERSION_READ_ONLY);
}

REGISTER_TLFS_TEST(TL0043, test, "SynIC version register rejects guest writes",
                   TLFS_SPEC_V6_0B, "11.8");

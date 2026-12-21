/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 9.4 flushes each listed GVA before HvFlushVirtualAddressList returns. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_FLUSH_LIST);
}

REGISTER_TLFS_TEST(TL0041, test, "Address list flush completes every listed page",
                   TLFS_SPEC_V6_0B, "9.4");

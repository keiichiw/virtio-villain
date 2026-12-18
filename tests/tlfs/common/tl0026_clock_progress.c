/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 12.4 defines a monotonically increasing reference counter. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_CLOCK_PROGRESS);
}

REGISTER_TLFS_TEST(TL0026, test, "Partition reference counter advances", TLFS_SPEC_V6_0B, "12.4");

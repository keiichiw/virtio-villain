/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 gives each SINT register an initial value of 0x10000. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SINT_DEFAULT);
}

REGISTER_TLFS_TEST(TL0027, test, "All SynIC interrupt sources start masked", TLFS_SPEC_V6_0B, "11.8");

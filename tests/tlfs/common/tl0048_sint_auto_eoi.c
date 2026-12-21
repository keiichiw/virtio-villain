/* SPDX-License-Identifier: Apache-2.0 */
/* TLFS 6.0b section 11.8 performs an implicit EOI for interrupts from a SINT with AutoEOI. */
#include "tlfs/state.h"

static test_result_t test(void *context)
{
    (void)context;
    return tlfs_run_state(TLFS_SINT_AUTO_EOI);
}

REGISTER_TLFS_TEST(TL0048, test, "AutoEOI SynIC interrupts leave the vector out of service",
                   TLFS_SPEC_V6_0B, "11.8");

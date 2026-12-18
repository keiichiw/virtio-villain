/* SPDX-License-Identifier: Apache-2.0 */
#include "tlfs/guest.h"
#ifdef TLFS_MSHV
#include "tlfs/mshv.h"
#endif

int main(int argc, char **argv)
{
    const struct rig_appliance suite = {
        .contract = TLFS_CONTRACT,
#ifdef TLFS_MSHV
        .tag = "mshv",
        .context_size = sizeof(struct mshv_fixture),
        .init_context = mshv_init_context,
        .cleanup = mshv_cleanup_context,
#else
        .tag = "tlfs",
#endif
        .protocol_prefix = "TLFS",
        .begin = __start_tlfs_registry,
        .end = __stop_tlfs_registry,
        .preflight = tlfs_preflight,
    };
    return rig_appliance_main(argc, argv, &suite);
}

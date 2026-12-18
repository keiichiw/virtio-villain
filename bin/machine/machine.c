/* SPDX-License-Identifier: Apache-2.0 */
#include "machine/guest.h"

int main(int argc, char **argv)
{
    const struct rig_appliance suite = {
        .contract = MACHINE_CONTRACT,
        .tag = "machine",
        .protocol_prefix = "MACHINE",
        .begin = __start_machine_registry,
        .end = __stop_machine_registry,
    };
    return rig_appliance_main(argc, argv, &suite);
}

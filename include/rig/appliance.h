/* SPDX-License-Identifier: Apache-2.0 */
#ifndef RIG_APPLIANCE_H
#define RIG_APPLIANCE_H

#include <stddef.h>
#include "rig/test.h"

/*
 * tag prefixes diagnostics (TAG-infra), kernel command line options
 * (TAG.run=) and the SMBIOS version (TAG:). protocol_prefix prefixes the
 * verdict records (PREFIX-BEGIN). Both come from the suite.
 */
struct rig_appliance {
    const char *contract;
    const char *tag;
    const char *protocol_prefix;
    const struct rig_test_entry *begin;
    const struct rig_test_entry *end;
    size_t context_size;
    int (*preflight)(void);
    void (*init_context)(void *context);
    test_result_t (*cleanup)(void *context);
};

void rig_list_tests(const struct rig_appliance *suite);
int rig_run_tests(const struct rig_appliance *suite, const char *selection,
                 const char *run_id, int infrastructure_ready);
/*
 * Announce that the running test restarts the guest or powers it off. The host
 * accepts a second boot of the same test after the first, and a launcher that
 * exits with status 0 after the second passes the test. Without that effect
 * the test continues and returns its verdict as usual.
 */
void rig_appliance_restart(void);
void rig_appliance_poweroff(void);
int rig_appliance_main(int argc, char **argv, const struct rig_appliance *suite);

#endif

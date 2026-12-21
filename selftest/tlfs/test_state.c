/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdlib.h>

/* Included for the private guest status values. */
#include "../../lib/tlfs/state.c"

static void *memory;

test_result_t tlfs_execute_state(const struct tlfs_state_setup *setup)
{
    struct tlfs_state_entry entry;
    return tlfs_prepare_state(memory, setup, &entry);
}

int main(void)
{
    memory = calloc(1, TLFS_STATE_SIZE);
    assert(memory);
    unsigned cases = 0;
    for (const struct rig_test_entry *test = __start_tlfs_registry;
         test < __stop_tlfs_registry; ++test, ++cases)
        assert(test->fn(NULL) == TEST_PASS);
    assert(cases);

    struct tlfs_state *state = (void *)((uint8_t *)memory + TLFS_STATE_DATA - TLFS_STATE_BASE);
    state->status = GP_EXPECTED;
    assert(tlfs_finish_state(memory, TLFS_STATE_GP_PORT, 0) == TEST_PASS);
    assert(tlfs_finish_state(memory, TLFS_STATE_FAULT_PORT, 14) == TEST_FAIL);
    state->status = GP_MISSING;
    assert(tlfs_finish_state(memory, TLFS_EXIT_PORT, 0) == TEST_FAIL);
    state->status = NOT_RECOMMENDED;
    assert(tlfs_finish_state(memory, TLFS_EXIT_PORT, 0) == TEST_SKIP);
    state->status = 0;
    assert(tlfs_finish_state(memory, TLFS_EXIT_PORT, 0) == TEST_INFRA);
    free(memory);
    return 0;
}

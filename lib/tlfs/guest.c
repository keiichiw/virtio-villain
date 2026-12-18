/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>

#include "tlfs/guest.h"

void tlfs_install_payload(void *dest, enum tlfs_instruction instruction)
{
    /* CPUID or RDMSR, then OUT imm8, AL. These encodings do not depend on mode. */
    const uint8_t code[] = {0x0f, instruction == TLFS_CPUID ? 0xa2 : 0x32,
                            0xe6, TLFS_EXIT_PORT, 0xf4};
    memcpy(dest, code, sizeof(code));
}

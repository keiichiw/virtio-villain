/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TLFS_KVM_H
#define TLFS_KVM_H

#include "tlfs/guest.h"

test_result_t tlfs_kvm_probe_vp_index(int advertise, int *guest_gp, struct tlfs_registers *regs);

#endif

/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_SRIOV_H
#define MACHINE_SRIOV_H

#include <stddef.h>
#include <stdint.h>
#include "machine/pci.h"
#include "machine/port.h"

/* SR-IOV Extended Capability, PCIe Base 6.4 section 9.4.3 */
#define PCI_EXT_CAP_ID_SRIOV 0x0010
#define PCI_SRIOV_CONTROL 0x08
#define PCI_SRIOV_VF_ENABLE 0x0001
#define PCI_SRIOV_VF_MSE 0x0008
#define PCI_SRIOV_ARI 0x0010
#define PCI_SRIOV_INITIAL_VFS 0x0c
#define PCI_SRIOV_TOTAL_VFS 0x0e
#define PCI_SRIOV_NUM_VFS 0x10
#define PCI_SRIOV_FIRST_VF 0x14
#define PCI_SRIOV_VF_STRIDE 0x16
#define PCI_SRIOV_SUPPORTED_PAGES 0x1c
#define PCI_SRIOV_SYSTEM_PAGE 0x20
#define PCI_SRIOV_VF_BAR0 0x24
/* VFs answer 100 ms after VF Enable was set, section 9.4.3.3.1. */
#define PCI_SRIOV_SETTLE_US 100000

/* A physical function without a driver, the port above it and its ECAM allocation. */
struct machine_sriov {
    struct machine_function function;
    int fd;
    unsigned capability;
    struct machine_function port;
    int port_fd;
    uint8_t port_express;
    struct machine_ecam region;
};

/* Return 1 and the first such function below a port that supports ARI Forwarding, 0 or -1. */
int machine_sriov_find(struct machine_sriov *sriov, char *error, size_t error_size);
void machine_sriov_release(struct machine_sriov *sriov);
int machine_sriov_forwarding(const struct machine_sriov *sriov, int enabled, char *error,
                             size_t error_size);
/* Set NumVFs with VFs disabled, then ARI Capable Hierarchy and VF Enable. count 0 only disables. */
int machine_sriov_enable(const struct machine_sriov *sriov, unsigned count, char *error,
                         size_t error_size);
/* Configuration space of VF number index from 0, or NULL outside the ECAM allocation. */
volatile uint8_t *machine_sriov_config(const struct machine_sriov *sriov, unsigned index);

#endif

/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_PORT_H
#define MACHINE_PORT_H

#include <stddef.h>
#include <stdint.h>
#include "machine/pci.h"

/* Type 1 Configuration Space Header, PCIe Base 6.4 section 7.5.1.3 */
#define PCI_PRIMARY_BUS 0x18
#define PCI_SECONDARY_BUS 0x19
#define PCI_SUBORDINATE_BUS 0x1a
#define PCI_SEC_LATENCY_TIMER 0x1b
#define PCI_IO_BASE 0x1c
#define PCI_IO_LIMIT 0x1d
#define PCI_SEC_STATUS 0x1e
#define PCI_SEC_STATUS_ZERO 0x06ff
#define PCI_MEMORY_BASE 0x20
#define PCI_MEMORY_LIMIT 0x22
#define PCI_PREF_MEMORY_BASE 0x24
#define PCI_PREF_MEMORY_LIMIT 0x26
#define PCI_PREF_BASE_UPPER32 0x28
#define PCI_PREF_LIMIT_UPPER32 0x2c
#define PCI_IO_BASE_UPPER16 0x30
#define PCI_IO_LIMIT_UPPER16 0x32
#define PCI_BRIDGE_CONTROL 0x3e
#define PCI_BRIDGE_CTL_RW 0x0007
#define PCI_BRIDGE_CTL_BUS_RESET 0x0040
#define PCI_BRIDGE_CTL_ZERO 0xffa0
#define PCI_WINDOW_UNIT (UINT64_C(1) << 20)

/* PCI Express Capability, PCIe Base 6.4 section 7.5.3 */
#define PCI_EXP_FLAGS 0x02
#define PCI_EXP_FLAGS_VERSION 0x000f
#define PCI_EXP_FLAGS_TYPE 0x00f0
#define PCI_EXP_FLAGS_SLOT 0x0100
#define PCI_EXP_TYPE_ENDPOINT 0x0
#define PCI_EXP_TYPE_LEGACY_ENDPOINT 0x1
#define PCI_EXP_TYPE_ROOT_PORT 0x4
#define PCI_EXP_TYPE_UPSTREAM 0x5
#define PCI_EXP_TYPE_DOWNSTREAM 0x6
#define PCI_EXP_TYPE_PCIE_BRIDGE 0x7
#define PCI_EXP_TYPE_PCI_BRIDGE 0x8
#define PCI_EXP_TYPE_RC_ENDPOINT 0x9
#define PCI_EXP_TYPE_RC_EVENT_COLLECTOR 0xa
#define PCI_EXP_DEVCAP 0x04
#define PCI_EXP_DEVCAP_FLR 0x10000000
#define PCI_EXP_DEVCTL 0x08
#define PCI_EXP_DEVCTL_FLR 0x8000
#define PCI_EXP_DEVSTA 0x0a
#define PCI_EXP_DEVSTA_TRPND 0x0020
#define PCI_EXP_LNKCAP 0x0c
#define PCI_EXP_LNKCAP_SPEED 0x0000000f
#define PCI_EXP_LNKCAP_WIDTH 0x000003f0
#define PCI_EXP_LNKCAP_DLLLA 0x00100000
#define PCI_EXP_LNKCTL 0x10
#define PCI_EXP_LNKCTL_LD 0x0010
#define PCI_EXP_LNKCTL_RL 0x0020
#define PCI_EXP_LNKSTA 0x12
#define PCI_EXP_LNKSTA_SPEED 0x000f
#define PCI_EXP_LNKSTA_WIDTH 0x03f0
#define PCI_EXP_LNKSTA_DLLLA 0x2000
#define PCI_EXP_SLTCAP 0x14
#define PCI_EXP_SLTCAP_ABP 0x00000001
#define PCI_EXP_SLTCAP_PCP 0x00000002
#define PCI_EXP_SLTCAP_MRLSP 0x00000004
#define PCI_EXP_SLTCAP_AIP 0x00000008
#define PCI_EXP_SLTCAP_PIP 0x00000010
#define PCI_EXP_SLTCAP_HPC 0x00000040
#define PCI_EXP_SLTCAP_EIP 0x00020000
#define PCI_EXP_SLTCAP_NCCS 0x00040000
#define PCI_EXP_SLTCAP_PSN_SHIFT 19
#define PCI_EXP_SLTCTL 0x18
#define PCI_EXP_SLTCTL_CCIE 0x0010
#define PCI_EXP_SLTCTL_AIC 0x00c0
#define PCI_EXP_SLTCTL_AIC_ON 0x0040
#define PCI_EXP_SLTCTL_AIC_OFF 0x00c0
#define PCI_EXP_SLTCTL_PIC 0x0300
#define PCI_EXP_SLTCTL_PIC_OFF 0x0300
#define PCI_EXP_SLTCTL_PCC 0x0400
#define PCI_EXP_SLTCTL_DLLSCE 0x1000
#define PCI_EXP_SLTSTA 0x1a
#define PCI_EXP_SLTSTA_ABP 0x0001
#define PCI_EXP_SLTSTA_PFD 0x0002
#define PCI_EXP_SLTSTA_MRLSC 0x0004
#define PCI_EXP_SLTSTA_RW1C 0x011f
#define PCI_EXP_SLTSTA_CC 0x0010
#define PCI_EXP_SLTSTA_RO 0x00e0
#define PCI_EXP_SLTSTA_MRLSS 0x0020
#define PCI_EXP_SLTSTA_PDS 0x0040
#define PCI_EXP_SLTSTA_EIS 0x0080
#define PCI_EXP_SLTSTA_DLLSC 0x0100
#define PCI_EXP_SLTSTA_RSVDZ 0xfe00
/* A hot-plug command completes within 1 second, PCIe Base 6.4 section 6.7.3.2. */
#define PCI_EXP_COMMAND_TIMEOUT_MS 1000
#define PCI_EXP_RTCTL 0x1c
#define PCI_EXP_RTCAP 0x1e
#define PCI_EXP_RTSTA 0x20
#define PCI_EXP_DEVCAP2 0x24
#define PCI_EXP_DEVCTL2 0x28
#define PCI_EXP_DEVCTL2_ARI 0x0020
#define PCI_EXP_DEVSTA2 0x2a
#define PCI_EXP_LNKCAP2 0x2c
#define PCI_EXP_LNKCAP2_SPEEDS 0x000000fe
#define PCI_EXP_LNKCTL2 0x30
#define PCI_EXP_LNKSTA2 0x32

/* MSI-X Capability, PCIe Base 6.4 section 7.7.2 */
#define PCI_MSIX_FLAGS 0x02
#define PCI_MSIX_FLAGS_ENABLE 0x8000
#define PCI_MSIX_FLAGS_MASKALL 0x4000

/* A PCI Express function with a Type 1 header. */
struct machine_port {
    struct machine_function function;
    int fd;
    uint8_t express;
    uint16_t flags;
    uint8_t secondary, subordinate;
};

int machine_ports(struct machine_port **ports, size_t *count, char *error, size_t error_size);
void machine_ports_release(struct machine_port *ports, size_t count);
unsigned machine_port_type(const struct machine_port *port);
/* Return 1 for a Root Port or a Switch Downstream Port. */
int machine_port_downstream(const struct machine_port *port);
/* Return 1 when function lies in the bus range of port. */
int machine_port_below(const struct machine_port *port, const struct machine_function *function);
/* Return 1 when Linux enumerated a function on the secondary bus of port. */
int machine_port_occupied(const struct machine_port *port,
                          const struct machine_function *functions, size_t count);

/*
 * Issue one hot-plug command through Slot Control and follow the command
 * completion rules of PCIe Base 6.4 section 6.7.3.2. Command Completed is
 * cleared before the write. A hot-plug capable port that supports command
 * completion has 1 second to set it again, and it is then cleared. Return 1
 * when the command completed or needs no completion, 0 on timeout and -1 on
 * error.
 */
int machine_slot_command(const struct machine_port *port, uint16_t control,
                         char *error, size_t error_size);

/* Checked accessors of one register through the sysfs config file. */
int machine_cfg_read(int fd, unsigned offset, size_t size, uint32_t *value,
                     char *error, size_t error_size);
int machine_cfg_write(int fd, unsigned offset, size_t size, uint32_t value,
                      char *error, size_t error_size);
/*
 * Write value into the bits of mask and keep the other bits as read, read
 * the register back and restore it. The restore writes every bit as read,
 * so registers with RW1C bits that may be set need another method.
 */
int machine_cfg_try(int fd, unsigned offset, size_t size, uint32_t mask, uint32_t value,
                    uint32_t *readback, char *error, size_t error_size);

/*
 * Find extended capability id behind offset after, or the first one when after
 * is 0. Return 1 and its offset, 0 when absent and -1 on error.
 */
int machine_extended_capability(int fd, uint16_t id, unsigned after, unsigned *offset,
                                char *error, size_t error_size);

/* Any function with its config file open. express is 0 without a PCI Express Capability. */
struct machine_express {
    struct machine_function function;
    int fd;
    uint8_t express;
    uint16_t flags;
};

int machine_express_functions(struct machine_express **functions, size_t *count,
                              char *error, size_t error_size);
void machine_express_release(struct machine_express *functions, size_t count);
unsigned machine_express_type(const struct machine_express *function);
/* Return 1 for the Device/Port Types that own the Upstream Port of a Link, 7.5.3.2. */
int machine_express_upstream(unsigned type);
/* Return 1 for Root Ports, Switch Downstream Ports and PCI to PCI Express Bridges. */
int machine_express_downstream(unsigned type);

#endif

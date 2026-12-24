/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0044: Link Capabilities, Control and Status follow their attributes.
 *
 * PCIe Base 6.4 section 7.5.3.6 requires ASPM Optionality Compliance in all
 * Functions and Link Bandwidth Notification in Root Ports and Switch
 * Downstream Ports with Links wider than x1 or several speeds. Upstream
 * Ports hardwire Surprise Down Error Reporting, Data Link Layer Link Active
 * Reporting and Link Bandwidth Notification to 0b. Section 7.5.3.7 makes
 * Common Clock Configuration and Extended Synch read write and keeps Retrain
 * Link reading 0b. Upstream Ports reserve Link Disable and Retrain Link. The
 * Link Bandwidth interrupt enables are read write exactly when Link Bandwidth
 * Notification is supported. ASPM Control keeps each state that both ends of
 * the Link support, the CST check of TD_1_5. Section 7.5.3.8 clears Link
 * Training on Downstream Ports outside training and reserves the bandwidth
 * status bits without the notification capability. Section 7.5.3.19 lets
 * only 2.5 GT/s components hardwire Target Link Speed. Other components hold
 * a supported speed there by default, and Downstream Ports and Function 0 of
 * an Upstream Port keep every supported speed written to it.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define LNKCAP_ASPM 0x00000c00
#define LNKCAP_SURPRISE 0x00080000
#define LNKCAP_LBN 0x00200000
#define LNKCAP_OPTIONALITY 0x00400000
#define LNKCAP_RESERVED 0x00800000
#define LNKCTL_ASPM 0x0003
#define LNKCTL_RCB 0x0008
#define LNKCTL_CCC 0x0040
#define LNKCTL_ES 0x0080
#define LNKCTL_LBMIE 0x0400
#define LNKCTL_LABIE 0x0800
#define LNKSTA_TRAINING 0x0800
#define LNKSTA_BANDWIDTH 0xc000
#define LNKCTL2_SPEED 0x000f

struct link {
    const struct machine_express *function;
    const char *name;
    unsigned base, type;
    uint32_t capabilities, control, status, speeds;
};

static unsigned vector(const struct link *link)
{
    return (link->speeds & PCI_EXP_LNKCAP2_SPEEDS) >> 1;
}

static int many_speeds(const struct link *link)
{
    unsigned speeds = vector(link);
    return speeds ? (speeds & (speeds - 1)) != 0 : (link->capabilities & PCI_EXP_LNKCAP_SPEED) > 1;
}

static const struct machine_express *partner(const struct machine_express *functions,
                                             size_t count, const struct machine_express *self)
{
    unsigned type = machine_express_type(self);
    char error[MACHINE_ERROR_SIZE];
    for (size_t i = 0; i < count; ++i) {
        const struct machine_express *other = &functions[i];
        if (!other->express || other->function.domain != self->function.domain)
            continue;
        if (machine_express_downstream(type)) {
            uint32_t buses;
            if (machine_cfg_read(self->fd, PCI_SECONDARY_BUS, 1, &buses, error, sizeof(error)) == 0 &&
                buses && other->function.bus == buses && other->function.device == 0 &&
                other->function.function == 0)
                return other;
        } else if (machine_express_downstream(machine_express_type(other))) {
            uint32_t buses;
            if (machine_cfg_read(other->fd, PCI_SECONDARY_BUS, 1, &buses, error, sizeof(error)) == 0 &&
                buses == self->function.bus)
                return other;
        }
    }
    return NULL;
}

static int try16(const struct link *link, unsigned offset, uint32_t mask, uint32_t value,
                 uint32_t *readback, char *error, size_t error_size)
{
    return machine_cfg_try(link->function->fd, link->base + offset, 2, mask, value, readback,
                           error, error_size);
}

static unsigned check_capabilities(const struct link *link)
{
    unsigned failures = 0;
    uint32_t caps = link->capabilities;
    if (!(caps & LNKCAP_OPTIONALITY)) {
        MACHINE_REPORT(failures, "%s Link Capabilities 0x%08" PRIx32 " clears ASPM Optionality"
                       " Compliance, which all Functions set", link->name, caps);
        unsigned aspm = (caps & LNKCAP_ASPM) >> 10;
        if (aspm != 1 && aspm != 3)
            MACHINE_REPORT(failures, "%s ASPM Support %u needs ASPM Optionality Compliance",
                           link->name, aspm);
    }
    if (caps & LNKCAP_RESERVED)
        MACHINE_REPORT(failures, "%s Link Capabilities 0x%08" PRIx32 " sets reserved bit 23",
                       link->name, caps);
    if (machine_express_upstream(link->type) &&
        (caps & (LNKCAP_SURPRISE | PCI_EXP_LNKCAP_DLLLA | LNKCAP_LBN)))
        MACHINE_REPORT(failures, "%s is an Upstream Port but reports Downstream Port"
                       " capabilities 0x%08" PRIx32, link->name,
                       caps & (LNKCAP_SURPRISE | PCI_EXP_LNKCAP_DLLLA | LNKCAP_LBN));
    unsigned width = (caps & PCI_EXP_LNKCAP_WIDTH) >> 4;
    if ((link->type == PCI_EXP_TYPE_ROOT_PORT || link->type == PCI_EXP_TYPE_DOWNSTREAM) &&
        (width > 1 || many_speeds(link)) && !(caps & LNKCAP_LBN))
        MACHINE_REPORT(failures, "%s supports x%u or several speeds without Link Bandwidth"
                       " Notification", link->name, width);
    return failures;
}

static unsigned check_control(const struct link *link, unsigned shared_aspm, char *error,
                              size_t error_size, int *status)
{
    unsigned failures = 0;
    uint32_t readback;
    int downstream = machine_express_downstream(link->type);
    int notification = downstream && (link->capabilities & LNKCAP_LBN);
    if (link->control & PCI_EXP_LNKCTL_RL)
        MACHINE_REPORT(failures, "%s Retrain Link reads 1", link->name);
    for (unsigned value = 0; value < 4; ++value) {
        if (value & ~shared_aspm)
            continue;
        if (try16(link, PCI_EXP_LNKCTL, LNKCTL_ASPM, value, &readback, error, error_size) < 0)
            goto fail;
        if ((readback & LNKCTL_ASPM) != value)
            MACHINE_REPORT(failures, "%s ASPM Control reads %" PRIu32 " after a write of %u,"
                           " which both ends of the Link support", link->name,
                           readback & LNKCTL_ASPM, value);
    }
    static const struct {
        uint32_t mask;
        const char *name;
    } rw[] = {{LNKCTL_CCC, "Common Clock Configuration"}, {LNKCTL_ES, "Extended Synch"}};
    for (size_t i = 0; i < sizeof(rw) / sizeof(rw[0]); ++i) {
        uint32_t set, clear;
        if (try16(link, PCI_EXP_LNKCTL, rw[i].mask, rw[i].mask, &set, error, error_size) < 0 ||
            try16(link, PCI_EXP_LNKCTL, rw[i].mask, 0, &clear, error, error_size) < 0)
            goto fail;
        if (!(set & rw[i].mask) || (clear & rw[i].mask))
            MACHINE_REPORT(failures, "%s %s is read write but does not keep written values",
                           link->name, rw[i].name);
    }
    if (try16(link, PCI_EXP_LNKCTL, LNKCTL_LBMIE | LNKCTL_LABIE, LNKCTL_LBMIE | LNKCTL_LABIE,
              &readback, error, error_size) < 0)
        goto fail;
    readback &= LNKCTL_LBMIE | LNKCTL_LABIE;
    if (notification && readback != (LNKCTL_LBMIE | LNKCTL_LABIE))
        MACHINE_REPORT(failures, "%s Link Bandwidth interrupt enables read 0x%04" PRIx32
                       " after writing ones although Link Bandwidth Notification is supported",
                       link->name, readback);
    else if (!notification && readback)
        MACHINE_REPORT(failures, "%s keeps Link Bandwidth interrupt enables 0x%04" PRIx32
                       " without Link Bandwidth Notification", link->name, readback);
    if (link->type == PCI_EXP_TYPE_ROOT_PORT) {
        if (try16(link, PCI_EXP_LNKCTL, LNKCTL_RCB, ~link->control, &readback, error,
                  error_size) < 0)
            goto fail;
        if ((readback ^ link->control) & LNKCTL_RCB)
            MACHINE_REPORT(failures, "%s Read Completion Boundary of a Root Port is read only"
                           " but changes on a write", link->name);
    }
    if (machine_express_upstream(link->type)) {
        if (try16(link, PCI_EXP_LNKCTL, PCI_EXP_LNKCTL_LD | PCI_EXP_LNKCTL_RL,
                  PCI_EXP_LNKCTL_LD | PCI_EXP_LNKCTL_RL, &readback, error, error_size) < 0)
            goto fail;
        if (readback & (PCI_EXP_LNKCTL_LD | PCI_EXP_LNKCTL_RL))
            MACHINE_REPORT(failures, "%s keeps Link Disable or Retrain Link 0x%04" PRIx32
                           " written on an Upstream Port, where they are reserved", link->name,
                           readback & (PCI_EXP_LNKCTL_LD | PCI_EXP_LNKCTL_RL));
    }
    if (downstream && (link->status & LNKSTA_TRAINING))
        MACHINE_REPORT(failures, "%s Link Training is set outside link training", link->name);
    if (!notification && (link->status & LNKSTA_BANDWIDTH))
        MACHINE_REPORT(failures, "%s Link Status 0x%04" PRIx32 " sets bandwidth status bits"
                       " without Link Bandwidth Notification", link->name, link->status);
    return failures;
fail:
    *status = -1;
    return failures;
}

static unsigned check_speed(const struct link *link, char *error, size_t error_size,
                            int *status)
{
    unsigned failures = 0, speeds = vector(link);
    unsigned maximum = link->capabilities & PCI_EXP_LNKCAP_SPEED;
    if (!many_speeds(link))
        return 0;
    uint32_t control;
    if (machine_cfg_read(link->function->fd, link->base + PCI_EXP_LNKCTL2, 2, &control, error,
                         error_size) < 0) {
        *status = -1;
        return 0;
    }
    unsigned target = control & LNKCTL2_SPEED;
    int supported = speeds ? target && target <= 7 && (speeds & (1u << (target - 1))) :
                             target && target <= maximum;
    if (!supported)
        MACHINE_REPORT(failures, "%s Target Link Speed %u is no supported speed of a component"
                       " with several speeds", link->name, target);
    else if (target != maximum)
        printf(RIG_TAG "-note %s Target Link Speed %u differs from the Max Link Speed %u\n",
               link->name, target, maximum);
    int controls = machine_express_downstream(link->type) ||
                   link->function->function.function == 0;
    for (unsigned speed = 1; controls && speeds && speed <= 7; ++speed) {
        if (!(speeds & (1u << (speed - 1))))
            continue;
        uint32_t readback;
        if (try16(link, PCI_EXP_LNKCTL2, LNKCTL2_SPEED, speed, &readback, error,
                  error_size) < 0) {
            *status = -1;
            break;
        }
        if ((readback & LNKCTL2_SPEED) != speed)
            MACHINE_REPORT(failures, "%s Target Link Speed reads %" PRIu32 " after a write of"
                           " the supported speed %u", link->name, readback & LNKCTL2_SPEED,
                           speed);
    }
    return failures;
}

static test_result_t link_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct link link = {.function = &functions[i], .base = functions[i].express,
                            .type = machine_express_type(&functions[i]),
                            .name = machine_pci_name(&functions[i].function)};
        if (!link.base || link.type == PCI_EXP_TYPE_RC_ENDPOINT ||
            link.type == PCI_EXP_TYPE_RC_EVENT_COLLECTOR)
            continue;
        int fd = functions[i].fd;
        if (machine_cfg_read(fd, link.base + PCI_EXP_LNKCAP, 4, &link.capabilities, error,
                             sizeof(error)) < 0 ||
            machine_cfg_read(fd, link.base + PCI_EXP_LNKCTL, 2, &link.control, error,
                             sizeof(error)) < 0 ||
            machine_cfg_read(fd, link.base + PCI_EXP_LNKSTA, 2, &link.status, error,
                             sizeof(error)) < 0) {
            status = -1;
            break;
        }
        int version2 = (functions[i].flags & PCI_EXP_FLAGS_VERSION) >= 2;
        if (version2 && machine_cfg_read(fd, link.base + PCI_EXP_LNKCAP2, 4, &link.speeds, error,
                                         sizeof(error)) < 0) {
            status = -1;
            break;
        }
        ++checked;
        unsigned shared = 0;
        const struct machine_express *other = partner(functions, count, &functions[i]);
        uint32_t remote;
        if (other && machine_cfg_read(other->fd, other->express + PCI_EXP_LNKCAP, 4, &remote,
                                      error, sizeof(error)) == 0)
            shared = ((link.capabilities & remote) & LNKCAP_ASPM) >> 10;
        failures += check_capabilities(&link);
        failures += check_control(&link, shared, error, sizeof(error), &status);
        if (status == 0 && version2)
            failures += check_speed(&link, error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a PCI Express Link");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0044, link_registers,
                      "Link Capabilities, Control and Status follow their attributes",
                      MACHINE_PCIE_6_4, "7.5.3.6");

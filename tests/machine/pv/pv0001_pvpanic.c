/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PV0001: A pvpanic event from the guest reaches the host.
 *
 * The pvpanic specification of QEMU defines a PCI function with one byte in
 * BAR 0. A read returns the events that the device recognizes. Bit 1 tells
 * the host that the guest panicked and handles the panic itself, so the host
 * reports it and the guest keeps running. A write ignores the bits that the
 * device does not recognize. The test sends bit 1 alone and then together
 * with every unknown bit. The sidecar follows the event stream of the VMM and
 * presses the power button when it sees each event.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"
#include "rig/pci.h"

#define VENDOR_REDHAT 0x1b36
#define DEVICE_PVPANIC 0x0011
#define PANICKED 0x01
#define CRASH_LOADED 0x02
#define MAX_BUTTONS 8
#define EVENT_TIMEOUT_MS 15000

/* Send value and wait for the host. Return 1 when it saw the event. */
static int send_event(uint64_t address, uint8_t value, const char *request, char *error,
                      size_t error_size)
{
    int buttons[MAX_BUTTONS];
    size_t count = machine_power_buttons(buttons, MAX_BUTTONS);
    if (!count) {
        snprintf(error, error_size, "no Power Button input device receives the host signal");
        return -1;
    }
    machine_host_request(request);
    /* The sidecar starts to count events after this line. */
    sleep(1);
    if (machine_space_write(ACPI_SPACE_MEMORY, address, 1, value, error, error_size) < 0)
        return -1;
    return machine_power_button_wait(buttons, count, EVENT_TIMEOUT_MS);
}

static test_result_t pvpanic(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], slot[256];
    struct machine_bar bar;
    if (pci_find_device(VENDOR_REDHAT, DEVICE_PVPANIC, slot, sizeof(slot)) != 0)
        TSKIP("the VM has no pvpanic function");
    int fd = pci_cfg_open(slot);
    if (fd < 0)
        TINFRA("cannot open the configuration space of %s", slot);
    pci_enable(slot);
    int status = machine_command_update(fd, 0, PCI_COMMAND_MEMORY, NULL, error, sizeof(error)) < 0
                 ? -1 : machine_bar_read(fd, 0, &bar, error, sizeof(error));
    close(fd);
    uint32_t events;
    if (status < 0 || machine_space_read(ACPI_SPACE_MEMORY, bar.address, 1, &events, error,
                                         sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    printf(RIG_TAG "-note pvpanic recognizes events 0x%02" PRIx32 "\n", events);
    if (!(events & PANICKED))
        MACHINE_REPORT(failures, "pvpanic does not recognize a guest panic, events 0x%02" PRIx32,
                       events);
    if (!(events & CRASH_LOADED) || !machine_host_available()) {
        printf(RIG_TAG "-note the host does not follow the event with bit 1\n");
        return failures ? TEST_FAIL : TEST_PASS;
    }
    static const struct {
        int unknown;
        const char *request, *name;
    } writes[] = {{0, "expect-crash-loaded", "bit 1"},
                  {1, "expect-masked", "bit 1 with unknown bits"}};
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t value = (uint8_t)(CRASH_LOADED | (writes[i].unknown ? ~events : 0));
        int seen = send_event(bar.address, value, writes[i].request, error, sizeof(error));
        if (seen < 0)
            TINFRA("%s", error);
        if (!seen)
            MACHINE_REPORT(failures, "the host sees no event for %s, a write of 0x%02x",
                           writes[i].name, value);
    }
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PV0001, pvpanic, "A pvpanic event from the guest reaches the host",
                      MACHINE_QEMU_PVPANIC, "PCI Interface");

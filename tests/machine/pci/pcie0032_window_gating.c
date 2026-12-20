/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0032: Closed bridge windows stop memory accesses below a port.
 *
 * PCIe Base 6.4 section 7.5.1.3.8 forwards memory transactions through a
 * port only inside its Memory Base and Memory Limit, and section 7.5.1.3.9
 * does the same for the 64-bit Memory Base and Limit. A Limit below the Base
 * leaves no range to forward. Section 7.5.1.1.3 makes Memory Space Enable of
 * a Type 1 function control its response to memory accesses on its primary
 * side. For each port with a decoding function directly below it, the test
 * closes the window that holds the BAR of the function in three ways: it
 * clears Memory Space Enable of the port, programs the Limit below the Base
 * and narrows the window so that it no longer covers the BAR. A read through
 * the BAR must then miss the value that the function holds and a write must
 * not reach the function. After the window is restored, the function must
 * read back the value it held before.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/port.h"

#define HELD 0x77696e64u
#define LOST 0x6c6f7374u
#define WINDOW_MASK 0xfff0u

struct window {
    const char *name;
    unsigned base, limit, upper_base, upper_limit;
};

static const struct window memory = {"Memory", PCI_MEMORY_BASE, PCI_MEMORY_LIMIT, 0, 0};
static const struct window wide = {"64-bit Memory", PCI_PREF_MEMORY_BASE, PCI_PREF_MEMORY_LIMIT,
                                   PCI_PREF_BASE_UPPER32, PCI_PREF_LIMIT_UPPER32};

/* Bridge registers 04h and 20h to 2Fh, which every closing step restores. */
struct saved {
    uint32_t command, windows[4];
};

static int save(int fd, struct saved *saved, char *error, size_t error_size)
{
    if (machine_cfg_read(fd, PCI_COMMAND, 2, &saved->command, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; i < 4; ++i)
        if (machine_cfg_read(fd, PCI_MEMORY_BASE + 4 * i, 4, &saved->windows[i], error,
                             error_size) < 0)
            return -1;
    return 0;
}

static int restore(int fd, const struct saved *saved, char *error, size_t error_size)
{
    for (unsigned i = 0; i < 4; ++i)
        if (machine_cfg_write(fd, PCI_MEMORY_BASE + 4 * i, 4, saved->windows[i], error,
                              error_size) < 0)
            return -1;
    return machine_cfg_write(fd, PCI_COMMAND, 2, saved->command, error, error_size);
}

static int read_window(int fd, const struct window *window, uint64_t *start, uint64_t *end,
                       char *error, size_t error_size)
{
    uint32_t base, limit, upper_base = 0, upper_limit = 0;
    if (machine_cfg_read(fd, window->base, 2, &base, error, error_size) < 0 ||
        machine_cfg_read(fd, window->limit, 2, &limit, error, error_size) < 0)
        return -1;
    if (window->upper_base && (base & 0xf) == 1 &&
        (machine_cfg_read(fd, window->upper_base, 4, &upper_base, error, error_size) < 0 ||
         machine_cfg_read(fd, window->upper_limit, 4, &upper_limit, error, error_size) < 0))
        return -1;
    *start = (uint64_t)upper_base << 32 | (uint64_t)(base & WINDOW_MASK) << 16;
    *end = (uint64_t)upper_limit << 32 | (uint64_t)(limit & WINDOW_MASK) << 16 | 0xfffff;
    return 0;
}

static int write_window(int fd, const struct window *window, uint64_t start, uint64_t end,
                        char *error, size_t error_size)
{
    if (machine_cfg_write(fd, window->base, 2, (uint32_t)(start >> 16) & WINDOW_MASK, error,
                          error_size) < 0 ||
        machine_cfg_write(fd, window->limit, 2, (uint32_t)(end >> 16) & WINDOW_MASK, error,
                          error_size) < 0)
        return -1;
    if (!window->upper_base)
        return 0;
    return machine_cfg_write(fd, window->upper_base, 4, (uint32_t)(start >> 32), error,
                             error_size) < 0 ||
           machine_cfg_write(fd, window->upper_limit, 4, (uint32_t)(end >> 32), error,
                             error_size) < 0 ? -1 : 0;
}

/*
 * Read and write through the BAR while it is closed, then restore the
 * bridge and check that only the held value survives.
 */
static int check_closed(int fd, const struct saved *saved, const struct machine_probe *probe,
                        const char *how, unsigned *failures, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    uint64_t address = machine_probe_register(probe, probe->bar.address);
    uint32_t value = 0, after = 0;
    int read = machine_phys_try_read32(address, &value, error, error_size);
    int written = read < 0 ? -1 : machine_phys_try_write32(address, LOST, error, error_size);
    if (restore(fd, saved, error, error_size) < 0 || written < 0)
        return -1;
    int reread = machine_phys_try_read32(address, &after, error, error_size);
    if (reread < 0)
        return -1;
    if (read && value == HELD)
        MACHINE_REPORT(*failures, "%s still decodes at 0x%" PRIx64 " after its port %s", name,
                       address, how);
    if (reread && after == LOST)
        MACHINE_REPORT(*failures, "%s took a write at 0x%" PRIx64 " after its port %s", name,
                       address, how);
    else if (!reread || after != HELD)
        MACHINE_REPORT(*failures, "%s reads 0x%08" PRIx32 " at 0x%" PRIx64 " after its port"
                       " reopened from %s, expected 0x%08" PRIx32, name, after, address, how,
                       HELD);
    return machine_phys_try_write32(address, HELD, error, error_size) < 0 ? -1 : 0;
}

static int check_port(const struct machine_port *port, const struct machine_probe *probe,
                      unsigned *failures, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    uint64_t address = machine_probe_register(probe, probe->bar.address);
    uint64_t bar_end = probe->bar.address + probe->size - 1;
    struct saved saved;
    uint32_t value = 0;
    if (save(port->fd, &saved, error, error_size) < 0 ||
        machine_phys_try_write32(address, HELD, error, error_size) < 0 ||
        machine_phys_try_read32(address, &value, error, error_size) < 0)
        return -1;
    if (value != HELD) {
        snprintf(error, error_size, "%s does not decode at 0x%" PRIx64 " before the test", name,
                 address);
        return -1;
    }
    if (machine_cfg_write(port->fd, PCI_COMMAND, 2, saved.command & ~(uint32_t)PCI_COMMAND_MEMORY,
                          error, error_size) < 0 ||
        check_closed(port->fd, &saved, probe, "cleared Memory Space Enable", failures, error,
                     error_size) < 0)
        return -1;
    const struct window *windows[] = {&memory, &wide}, *window = NULL;
    uint64_t start = 0, end = 0;
    for (size_t i = 0; !window && i < 2; ++i) {
        if (read_window(port->fd, windows[i], &start, &end, error, error_size) < 0)
            return -1;
        if (start <= probe->bar.address && bar_end <= end)
            window = windows[i];
    }
    if (!window) {
        printf(RIG_TAG "-note %s: no window of its port covers its BAR at 0x%" PRIx64 "\n",
               name, probe->bar.address);
        return 0;
    }
    char how[96];
    snprintf(how, sizeof(how), "programmed the %s Limit below the Base", window->name);
    if (write_window(port->fd, window, ~(PCI_WINDOW_UNIT - 1), PCI_WINDOW_UNIT - 1, error,
                     error_size) < 0 ||
        check_closed(port->fd, &saved, probe, how, failures, error, error_size) < 0)
        return -1;
    uint64_t first = probe->bar.address & ~(PCI_WINDOW_UNIT - 1);
    uint64_t narrow_start = start, narrow_end = first - 1;
    if (first == start) {
        narrow_start = (bar_end | (PCI_WINDOW_UNIT - 1)) + 1;
        narrow_end = narrow_start > end ? narrow_start + PCI_WINDOW_UNIT - 1 : end;
    }
    snprintf(how, sizeof(how), "narrowed the %s window to 0x%" PRIx64 "-0x%" PRIx64,
             window->name, narrow_start, narrow_end);
    if (write_window(port->fd, window, narrow_start, narrow_end, error, error_size) < 0)
        return -1;
    return check_closed(port->fd, &saved, probe, how, failures, error, error_size);
}

static test_result_t window_gating(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    struct machine_probe *probes;
    size_t port_count, probe_count, checked = 0;
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    int status = 0;
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        if (!machine_port_downstream(&ports[p]) || !ports[p].secondary)
            continue;
        for (size_t i = 0; status == 0 && i < probe_count; ++i) {
            if (probes[i].function.domain != ports[p].function.domain ||
                probes[i].function.bus != ports[p].secondary)
                continue;
            status = machine_probe_enable(&probes[i], error, sizeof(error));
            if (status == 0)
                status = check_port(&ports[p], &probes[i], &failures, error, sizeof(error));
            ++checked;
            break;
        }
    }
    machine_probes_release(probes, probe_count);
    machine_ports_release(ports, port_count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no Downstream Port has a function with an MSI-X table directly below it");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0032, window_gating,
                      "Closed bridge windows and Memory Space Enable stop memory below a port",
                      MACHINE_PCIE_6_4, "7.5.1.3.8");

/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PV0002: Hostile pvmemcontrol requests leave the VMM and guest RAM intact.
 *
 * The experimental pvmemcontrol function of Cloud Hypervisor lets the guest
 * control the host memory behind its RAM. The interface is defined by
 * devices/src/pvmemcontrol.rs. The guest resets the transport in BAR 0,
 * registers a buffer per CPU and gets a connection number, which it writes
 * to run the request in that buffer. The test sends the commands out of
 * order, registers buffers outside RAM and thousands of buffers, and runs
 * every function on ranges behind RAM, on a device BAR and with lengths that
 * wrap. Those must fail. Functions on its own page must succeed, where
 * DONTNEED returns zeros.
 */
#include <endian.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"
#include "rig/platform.h"
#include "rig/util.h"

#define VENDOR_GOOGLE 0x1ae0
#define DEVICE_PVMEMCONTROL 0x0087
#define PAYLOAD 0
#define COMMAND 8
#define COMMAND_RESET 0x060fe6d2u
#define COMMAND_REGISTER 0x0e359539u
#define COMMAND_READY 0x0ca8d227u
#define COMMAND_DISCONNECT 0x030f5da0u
#define COMMAND_ACK 0x03cf5196u
#define COMMAND_ERROR 0x01fba249u
#define FUNCTION_INFO 0
#define FUNCTION_DONTNEED 1
#define FUNCTION_MPROTECT_NONE 9
#define FUNCTION_MPROTECT_RW 12
#define FUNCTION_BATCH 17
#define FUNCTIONS 19
#define MANY_BUFFERS 4096
#define CANARY_SIZE (4u << 20)
#define UNANSWERED 0xdeadbeefu

struct request {
    uint64_t function, address, length, argument;
};

struct answer {
    uint32_t error, code;
    uint64_t value, arguments[2];
};

struct device {
    struct rig_phys_mapping mapping;
    volatile uint8_t *registers;
    union {
        struct request request;
        struct answer answer;
    } volatile *buffer;
    uint32_t connection;
};

static unsigned failures;

static uint32_t command(const struct device *device, uint32_t value)
{
    rig_mmio_write32(device->registers + COMMAND, value);
    return rig_mmio_read32(device->registers + COMMAND);
}

static void payload(const struct device *device, uint64_t value)
{
    rig_mmio_write32(device->registers + PAYLOAD, (uint32_t)value);
    rig_mmio_write32(device->registers + PAYLOAD + 4, (uint32_t)(value >> 32));
}

static uint32_t register_buffer(const struct device *device, uint64_t address)
{
    payload(device, address);
    return command(device, COMMAND_REGISTER);
}

static int connect_device(struct device *device)
{
    int ok = command(device, COMMAND_RESET) == COMMAND_ACK &&
             register_buffer(device, rig_virt_to_phys((void *)(uintptr_t)device->buffer)) ==
             COMMAND_ACK;
    device->connection = rig_mmio_read32(device->registers + PAYLOAD);
    return ok && command(device, COMMAND_READY) == COMMAND_ACK;
}

/* Run a request. Return its errno, or UNANSWERED when the device wrote no answer. */
static uint32_t run(const struct device *device, uint64_t function, uint64_t address,
                    uint64_t length)
{
    device->buffer->request.address = htole64(address);
    device->buffer->request.length = htole64(length);
    device->buffer->request.argument = 0;
    device->buffer->request.function = htole64(function);
    __sync_synchronize();
    rig_mmio_write32(device->registers + COMMAND, device->connection);
    __sync_synchronize();
    /* An unanswered request still holds its address and length. */
    if (device->buffer->request.address == htole64(address) && address &&
        device->buffer->request.length == htole64(length) &&
        device->buffer->request.function == htole64(function))
        return UNANSWERED;
    return le32toh(device->buffer->answer.error);
}

static void check_alive(struct device *device, const char *after)
{
    int connected = connect_device(device);
    uint32_t error = connected ? run(device, FUNCTION_INFO, 0, 0) : UNANSWERED;
    uint64_t page = le64toh(device->buffer->answer.value);
    if (!connected || error || page < 4096 || (page & (page - 1)))
        MACHINE_REPORT(failures, "after %s the information request returns error %" PRIu32
                       " and page size %" PRIu64, after, error, page);
}

static void check_transport(struct device *device, uint64_t behind)
{
    static const uint32_t commands[] = {COMMAND_REGISTER, COMMAND_READY, COMMAND_ACK,
                                        COMMAND_ERROR, 0x80000000, UINT32_MAX, 0, 1};
    command(device, COMMAND_DISCONNECT);
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i)
        if (command(device, commands[i]) != COMMAND_ERROR)
            MACHINE_REPORT(failures, "command 0x%08" PRIx32 " without a reset is not refused",
                           commands[i]);
    const uint64_t addresses[] = {behind, behind - 8, UINT64_MAX, UINT64_MAX - 31,
                                  UINT64_C(1) << 63};
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i) {
        command(device, COMMAND_RESET);
        if (register_buffer(device, addresses[i]) != COMMAND_ERROR)
            MACHINE_REPORT(failures, "a buffer at 0x%" PRIx64 " outside RAM is accepted",
                           addresses[i]);
    }
    command(device, COMMAND_RESET);
    uint64_t own = rig_virt_to_phys((void *)(uintptr_t)device->buffer);
    for (unsigned i = 0; i < MANY_BUFFERS; ++i)
        register_buffer(device, own);
    for (unsigned size = 1; size <= 4; size *= 2)
        for (unsigned offset = 0; offset < 16; offset += size) {
            if (size == 1)
                rig_mmio_write8(device->registers + offset, 0xff);
            else if (size == 2)
                rig_mmio_write16(device->registers + offset, 0xffff);
            else if (offset != COMMAND)
                rig_mmio_write32(device->registers + offset, UINT32_MAX);
        }
    check_alive(device, "commands out of order");
}

static void check_ranges(struct device *device, uint64_t behind, uint64_t bar, uint8_t *page)
{
    uint64_t own = rig_virt_to_phys(page);
    const struct {
        uint64_t address, length;
    } ranges[] = {{behind, 4096}, {behind - 4096, 8192}, {bar, 4096}, {UINT64_MAX - 4095, 4096},
                  {UINT64_C(1) << 63, 4096}, {own, UINT64_MAX}, {own, UINT64_MAX - own + 1},
                  {own, INT64_MAX}};
    for (uint64_t function = 1; function < FUNCTIONS; ++function)
        for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i) {
            uint32_t error = run(device, function, ranges[i].address, ranges[i].length);
            if (!error)
                MACHINE_REPORT(failures, "function %" PRIu64 " accepts 0x%" PRIx64 " bytes at 0x%"
                               PRIx64, function, ranges[i].length, ranges[i].address);
        }
    static const uint64_t functions[] = {FUNCTIONS, 1000, UINT64_C(1) << 32, UINT64_MAX};
    for (size_t i = 0; i < sizeof(functions) / sizeof(functions[0]); ++i)
        if (!run(device, functions[i], own, 4096))
            MACHINE_REPORT(failures, "the unknown function 0x%" PRIx64 " succeeds", functions[i]);
    /* A batch lists ranges of 16 bytes each. The list names bad ranges. */
    uint64_t list[] = {htole64(behind), htole64(4096), htole64(own), htole64(UINT64_MAX)};
    memcpy(page, list, sizeof(list));
    static const uint64_t lengths[] = {2, 257, UINT64_C(1) << 60, UINT64_MAX};
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
        run(device, FUNCTION_BATCH, own, lengths[i]);
    run(device, FUNCTION_BATCH, own + 1, 2);
    check_alive(device, "ranges outside RAM");
}

static void check_own_page(struct device *device, uint8_t *page)
{
    uint64_t own = rig_virt_to_phys(page);
    memset(page, 0x5a, PAGE_SIZE);
    uint32_t error = run(device, FUNCTION_DONTNEED, own, PAGE_SIZE);
    if (error) {
        MACHINE_REPORT(failures, "DONTNEED on an own page returns error %" PRIu32, error);
    } else {
        for (size_t i = 0; i < PAGE_SIZE; ++i)
            if (page[i]) {
                MACHINE_REPORT(failures, "a page reads 0x%02x at offset %zu after DONTNEED",
                               page[i], i);
                break;
            }
    }
    memset(page, 0xa5, PAGE_SIZE);
    if (run(device, FUNCTION_MPROTECT_NONE, own, PAGE_SIZE) ||
        run(device, FUNCTION_MPROTECT_RW, own, PAGE_SIZE))
        MACHINE_REPORT(failures, "the access to an own page cannot be removed and restored");
    if (page[0] != 0xa5 || page[PAGE_SIZE - 1] != 0xa5)
        MACHINE_REPORT(failures, "a page loses its content without access for a moment");
}

static test_result_t pvmemcontrol(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], slot[256];
    struct machine_bar bar;
    struct device device = {.buffer = rig_alloc_pages(1)};
    if (pci_find_device(VENDOR_GOOGLE, DEVICE_PVMEMCONTROL, slot, sizeof(slot)) != 0)
        TSKIP("the VM has no pvmemcontrol function");
    int fd = pci_cfg_open(slot);
    if (fd < 0)
        TINFRA("cannot open the configuration space of %s", slot);
    pci_enable(slot);
    int status = machine_command_update(fd, 0, PCI_COMMAND_MEMORY, NULL, error, sizeof(error)) < 0
                 ? -1 : machine_bar_read(fd, 0, &bar, error, sizeof(error));
    close(fd);
    if (status < 0)
        TINFRA("%s", error);
    if (rig_phys_map(&device.mapping, bar.address, 16) < 0)
        TINFRA("cannot map BAR 0 at 0x%" PRIx64, bar.address);
    device.registers = device.mapping.base;
    uint64_t behind = rig_parse_ram_top();
    uint8_t *page = rig_alloc_pages(1), *canary = malloc(CANARY_SIZE);
    if (!canary || !behind)
        TINFRA("cannot prepare the memory ranges");
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        canary[i] = (uint8_t)(i * 7 + 3);
    check_alive(&device, "the start");
    check_transport(&device, behind);
    check_ranges(&device, behind, bar.address, page);
    check_own_page(&device, page);
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        if (canary[i] != (uint8_t)(i * 7 + 3)) {
            MACHINE_REPORT(failures, "the RAM pattern changed at offset %zu", i);
            break;
        }
    free(canary);
    rig_phys_unmap(&device.mapping);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PV0002, pvmemcontrol,
                      "Hostile pvmemcontrol requests leave the VMM and guest RAM intact",
                      MACHINE_CLOUD_HYPERVISOR, "devices/src/pvmemcontrol.rs");

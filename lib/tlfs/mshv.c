/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include "tlfs/mshv.h"
#include "tlfs/state.h"

int tlfs_preflight(void)
{
    return mshv_preflight();
}

static test_result_t run_probe(struct mshv_fixture *f, struct mshv_paging_fixture *tables,
                               enum tlfs_instruction instruction, struct tlfs_registers *regs)
{
    const uint8_t flags = (1U << MSHV_SET_MEM_BIT_WRITABLE) | (1U << MSHV_SET_MEM_BIT_EXECUTABLE);
    if (mshv_create_configured(f, MSHV_PARTITION_FLAGS_NONE,
                               MSHV_TLFS_BASIC_FEATURES | MSHV_HV_FEATURE_HYPERCALL_REGS) != TEST_PASS ||
        mshv_map_page_tables(f, tables, flags) != TEST_PASS)
        return TEST_INFRA;
    const struct hv_register_assoc initial[] = {
        {.name = MSHV_RIP, .value.reg64 = MSHV_GVA_VIRTUAL_BASE},
        {.name = MSHV_RSP, .value.reg64 = MSHV_GVA_VIRTUAL_BASE + 2 * MSHV_HV_PAGE_SIZE},
        {.name = MSHV_RFLAGS, .value.reg64 = 2},
        {.name = MSHV_RAX, .value.reg64 = regs->eax},
        {.name = MSHV_RBX, .value.reg64 = regs->ebx},
        {.name = MSHV_RCX, .value.reg64 = regs->ecx},
        {.name = MSHV_RDX, .value.reg64 = regs->edx},
        {.name = MSHV_SS, .value.segment = {
            .limit = UINT32_MAX, .selector = 0x10, .attributes = 0xc093}},
        {.name = MSHV_DS, .value.segment = {
            .limit = UINT32_MAX, .selector = 0x10, .attributes = 0xc093}},
        {.name = MSHV_ES, .value.segment = {
            .limit = UINT32_MAX, .selector = 0x10, .attributes = 0xc093}},
        {.name = MSHV_LDTR, .value.segment = {.limit = 0xffff, .attributes = 0x82}},
        {.name = MSHV_TR, .value.segment = {
            .limit = 0xffff, .selector = 0x18, .attributes = 0x8b}},
    };
    tlfs_install_payload((uint8_t *)tables->memory + 4 * MSHV_HV_PAGE_SIZE, instruction);
    struct mshv_install_intercept intercept = {
        .access_type_mask = HV_INTERCEPT_ACCESS_MASK_READ | HV_INTERCEPT_ACCESS_MASK_WRITE,
        .intercept_type = HV_INTERCEPT_TYPE_X64_IO_PORT,
        .intercept_parameter = TLFS_EXIT_PORT,
    };
    if (mshv_set_registers(f->vp, 0, initial, sizeof(initial) / sizeof(*initial)) != TEST_PASS ||
        mshv_expect_ioctl(f->partition, MSHV_INSTALL_INTERCEPT, &intercept,
                          "install TLFS completion I/O intercept", 0) != TEST_PASS)
        return TEST_INFRA;

    struct mshv_run_vp run = {0};
    if (mshv_expect_ioctl(f->vp, MSHV_RUN_VP, &run, "run TLFS child", 0) != TEST_PASS)
        return TEST_INFRA;
    struct hv_message message;
    memcpy(&message, run.msg_buf, sizeof(message));
    struct hv_x64_io_port_intercept_message io;
    if (message.header.message_type != HVMSG_X64_IO_PORT_INTERCEPT ||
        message.header.payload_size < sizeof(io) ||
        message.header.payload_size > sizeof(message.payload))
        TFAIL("missing child completion: instruction=%d Hyper-V message=0x%x payload=%u",
              instruction, message.header.message_type, message.header.payload_size);
    memcpy(&io, message.payload, sizeof(io));
    if (io.header.rip != MSHV_GVA_VIRTUAL_BASE + 2 || io.port_number != TLFS_EXIT_PORT ||
        io.header.intercept_access_type != HV_INTERCEPT_ACCESS_WRITE || (io.access_info & 0x1f) != 1)
        TFAIL("unexpected child I/O intercept: port=0x%x access=%u info=0x%x",
              io.port_number, io.header.intercept_access_type, io.access_info);

    const uint32_t names[] = {MSHV_RAX, MSHV_RBX, MSHV_RCX, MSHV_RDX};
    union hv_register_value values[4];
    if (mshv_get_registers(f->vp, 0, names, values, 4) != TEST_PASS)
        return TEST_INFRA;
    *regs = (struct tlfs_registers){values[0].reg64, values[1].reg64,
                                    values[2].reg64, values[3].reg64};
    puts("tlfs-profile provider=mshv target=Hyper-V features=vp-index,hypercall-msrs");
    return TEST_PASS;
}

test_result_t tlfs_probe(enum tlfs_instruction instruction, struct tlfs_registers *regs)
{
    struct mshv_fixture fixture;
    struct mshv_paging_fixture tables = {0};
    mshv_init_context(&fixture);
    test_result_t result = run_probe(&fixture, &tables, instruction, regs);
    test_result_t unmap = mshv_release_page_tables(&fixture, &tables);
    test_result_t cleanup = mshv_cleanup(&fixture);
    return unmap == TEST_PASS && cleanup == TEST_PASS ? result : TEST_INFRA;
}

static test_result_t run_state_vp(int vp, unsigned index, bool start_ap, void *memory,
                                  const struct tlfs_state_entry *entry)
{
    const uint16_t code = entry->long_mode ? 0xa09b : 0xc09b;
    const struct hv_register_assoc initial[] = {
        {.name = MSHV_CR3, .value.reg64 = entry->cr3},
        {.name = MSHV_CR4, .value.reg64 = entry->cr4},
        {.name = MSHV_EFER, .value.reg64 = entry->efer},
        {.name = MSHV_CR0, .value.reg64 = entry->cr0},
        {.name = MSHV_CS, .value.segment = {
            .limit = UINT32_MAX, .selector = entry->code, .attributes = code}},
        {.name = MSHV_SS, .value.segment = {
            .limit = UINT32_MAX, .selector = entry->data, .attributes = 0xc093}},
        {.name = MSHV_DS, .value.segment = {
            .limit = UINT32_MAX, .selector = entry->data, .attributes = 0xc093}},
        {.name = MSHV_ES, .value.segment = {
            .limit = UINT32_MAX, .selector = entry->data, .attributes = 0xc093}},
        {.name = MSHV_LDTR, .value.segment = {.limit = 0xffff, .attributes = 0x82}},
        {.name = MSHV_TR, .value.segment = {.limit = 0xffff, .selector = 24, .attributes = 0x8b}},
        {.name = MSHV_GDTR, .value.table = {.limit = entry->gdt_limit, .base = entry->gdt}},
        {.name = MSHV_IDTR, .value.table = {.limit = entry->idt_limit, .base = entry->idt}},
        {.name = MSHV_RIP, .value.reg64 = entry->rip},
        {.name = MSHV_RSP, .value.reg64 = entry->rsp},
        {.name = MSHV_RFLAGS, .value.reg64 = 2},
    };
    if (mshv_set_registers(vp, index, initial, sizeof(initial) / sizeof(*initial)) != TEST_PASS)
        return TEST_INFRA;
    if (start_ap) {
        /* A secondary VP with a local APIC starts suspended until SIPI. */
        const struct hv_register_assoc runnable = {.name = MSHV_INTERNAL_ACTIVITY_STATE};
        if (mshv_set_registers(vp, index, &runnable, 1) != TEST_PASS)
            return TEST_INFRA;
    }
    struct mshv_run_vp run = {0};
    if (mshv_expect_ioctl(vp, MSHV_RUN_VP, &run, "run TLFS state VP", 0) != TEST_PASS)
        return TEST_INFRA;
    struct hv_message message;
    memcpy(&message, run.msg_buf, sizeof(message));
    struct hv_x64_io_port_intercept_message io;
    if (message.header.message_type != HVMSG_X64_IO_PORT_INTERCEPT ||
        message.header.payload_size < sizeof(io) ||
        message.header.payload_size > sizeof(message.payload))
        TFAIL("missing state completion: VP%u Hyper-V message=0x%x payload=%u",
              index, message.header.message_type, message.header.payload_size);
    memcpy(&io, message.payload, sizeof(io));
    if (io.header.intercept_access_type != HV_INTERCEPT_ACCESS_WRITE || (io.access_info & 0x1f) != 1)
        TFAIL("unexpected TLFS state I/O intercept: port=0x%x", io.port_number);
    return tlfs_finish_state(memory, io.port_number, (uint8_t)io.rax);
}

static uint64_t synthetic_features(const struct tlfs_state_setup *setup)
{
    const struct {
        uint32_t privilege;
        uint64_t feature;
    } privileges[] = {
        {TLFS_ACCESS_VP_RUNTIME, MSHV_HV_FEATURE_VP_RUNTIME},
        {TLFS_ACCESS_CLOCK, MSHV_HV_FEATURE_REFERENCE_COUNTER},
        {TLFS_ACCESS_SYNIC, MSHV_HV_FEATURE_SYNIC},
        {TLFS_ACCESS_TIMER, MSHV_HV_FEATURE_SYNTHETIC_TIMERS},
        {TLFS_ACCESS_APIC, MSHV_HV_FEATURE_APIC_MSRS},
        {TLFS_HV_ACCESS_HYPERCALL, MSHV_HV_FEATURE_HYPERCALL_REGS},
        {TLFS_ACCESS_TSC_PAGE, MSHV_HV_FEATURE_REFERENCE_TSC},
    };
    uint64_t synthetic = MSHV_TLFS_BASIC_FEATURES;
    for (unsigned i = 0; i < sizeof(privileges) / sizeof(*privileges); ++i)
        if (setup->privileges & privileges[i].privilege)
            synthetic |= privileges[i].feature;
    if (setup->features & TLFS_FEATURE_DIRECT_TIMERS)
        synthetic |= MSHV_HV_FEATURE_DIRECT_TIMERS;
    if (setup->hypercalls & TLFS_CALL_FLUSH)
        synthetic |= MSHV_HV_FEATURE_FLUSH_HYPERCALLS;
    if (setup->hypercalls & TLFS_CALL_SPIN_WAIT)
        synthetic |= MSHV_HV_FEATURE_LONG_SPIN_WAIT;
    return synthetic;
}

test_result_t tlfs_execute_state(const struct tlfs_state_setup *setup)
{
    struct mshv_fixture fixture;
    int sibling = -1;
    void *memory = MAP_FAILED;
    int mapped = 0;
    test_result_t result = TEST_INFRA;
    mshv_init_context(&fixture);
    uint64_t flags = setup->privileges & (TLFS_ACCESS_SYNIC | TLFS_ACCESS_APIC) ?
                     1U << MSHV_PT_BIT_LAPIC : MSHV_PARTITION_FLAGS_NONE;
    if (mshv_create_configured(&fixture, flags, synthetic_features(setup)) != TEST_PASS)
        goto out;
    if (setup->vps == 2) {
        struct mshv_create_vp vp = {.vp_index = 1};
        sibling = ioctl(fixture.partition, MSHV_CREATE_VP, &vp);
        if (mshv_check_fd(sibling, "create state VP1") != TEST_PASS)
            goto out;
    }
    memory = mmap(NULL, TLFS_STATE_SIZE, PROT_READ | PROT_WRITE,
                  MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        perror("mmap MSHV state guest memory");
        goto out;
    }
    struct tlfs_state_entry entry;
    if (tlfs_prepare_state(memory, setup, &entry) != TEST_PASS)
        goto out;
    struct mshv_user_mem_region region = {
        .size = TLFS_STATE_SIZE, .guest_pfn = TLFS_STATE_BASE / TLFS_STATE_PAGE,
        .userspace_addr = (uintptr_t)memory,
        .flags = (1U << MSHV_SET_MEM_BIT_WRITABLE) | (1U << MSHV_SET_MEM_BIT_EXECUTABLE),
    };
    if (mshv_expect_ioctl(fixture.partition, MSHV_SET_GUEST_MEMORY, &region,
                          "map TLFS state guest RAM", 0) != TEST_PASS)
        goto out;
    mapped = 1;
    for (unsigned port = TLFS_EXIT_PORT; port <= TLFS_STATE_FAULT_PORT; ++port) {
        struct mshv_install_intercept intercept = {
            .access_type_mask = HV_INTERCEPT_ACCESS_MASK_READ | HV_INTERCEPT_ACCESS_MASK_WRITE,
            .intercept_type = HV_INTERCEPT_TYPE_X64_IO_PORT,
            .intercept_parameter = port,
        };
        if (mshv_expect_ioctl(fixture.partition, MSHV_INSTALL_INTERCEPT, &intercept,
                              "install TLFS state I/O intercept", 0) != TEST_PASS)
            goto out;
    }
    struct tlfs_state *state = (void *)((uint8_t *)memory + TLFS_STATE_DATA - TLFS_STATE_BASE);
    for (unsigned i = 0; i < setup->vps; ++i) {
        state->vp = i;
        state->status = state->step = 0;
        result = run_state_vp(i == 0 ? fixture.vp : sibling, i, i != 0 && flags != 0, memory,
                              &entry);
        if (result != TEST_PASS)
            break;
    }
out:
    if (mshv_close(&sibling, "cleanup state VP1") != TEST_PASS)
        result = TEST_INFRA;
    if (mapped) {
        region.flags = 1U << MSHV_SET_MEM_BIT_UNMAP;
        if (mshv_expect_ioctl(fixture.partition, MSHV_SET_GUEST_MEMORY, &region,
                              "unmap TLFS state guest RAM", 0) != TEST_PASS)
            result = TEST_INFRA;
    }
    if (mshv_cleanup(&fixture) != TEST_PASS)
        result = TEST_INFRA;
    if (memory != MAP_FAILED && munmap(memory, TLFS_STATE_SIZE) != 0) {
        perror("munmap MSHV state guest memory");
        result = TEST_INFRA;
    }
    return result;
}

/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>

#include "tlfs/mshv.h"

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

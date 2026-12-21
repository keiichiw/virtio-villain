/* SPDX-License-Identifier: Apache-2.0 */
#include <fcntl.h>
#include <linux/kvm.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "tlfs/kvm.h"
#include "tlfs/state.h"

#define KVM_DEVICE "/dev/kvm"
#define GUEST_PAGE 4096
#define GUEST_CODE 0x100
#define GUEST_GP_HANDLER 0x200
#define GUEST_GP_VECTOR 13
#define GUEST_GP_PORT (TLFS_EXIT_PORT + 1)

static int checked_ioctl(int fd, unsigned long request, unsigned long arg, const char *name)
{
    int result = ioctl(fd, request, arg);
    if (result < 0)
        perror(name);
    return result;
}

#define KVM_CALL(fd, request, arg) checked_ioctl(fd, request, (unsigned long)(arg), #request)

int tlfs_preflight(void)
{
    int fd = open(KVM_DEVICE, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror(KVM_DEVICE);
        return -1;
    }
    int version = KVM_CALL(fd, KVM_GET_API_VERSION, 0);
    close(fd);
    if (version != KVM_API_VERSION) {
        fprintf(stderr, "Expected KVM API version %d, got %d\n", KVM_API_VERSION, version);
        return -1;
    }
    return 0;
}

static test_result_t configure_cpuid(int fd, int vcpu, uint32_t privileges, uint32_t features,
                                     bool state)
{
    struct {
        struct kvm_cpuid2 header;
        struct kvm_cpuid_entry2 entries[64];
    } table = {.header.nent = 62};
    int query_fd = fd;
    int supported = KVM_CALL(fd, KVM_CHECK_EXTENSION, KVM_CAP_SYS_HYPERV_CPUID);
    if (supported < 0)
        return TEST_INFRA;
    if (!supported) {
        supported = KVM_CALL(fd, KVM_CHECK_EXTENSION, KVM_CAP_HYPERV_CPUID);
        if (supported < 0)
            return TEST_INFRA;
        if (!supported) {
            puts("tlfs-skip KVM does not provide Hyper-V CPUID");
            return TEST_SKIP;
        }
        query_fd = vcpu;
    }
    if (KVM_CALL(query_fd, KVM_GET_SUPPORTED_HV_CPUID, &table.header) < 0)
        return TEST_INFRA;
    if (table.header.nent > sizeof(table.entries) / sizeof(*table.entries) - 2) {
        fprintf(stderr, "Invalid KVM Hyper-V CPUID entry count: %u\n", table.header.nent);
        return TEST_INFRA;
    }
    uint32_t available = 0;
    for (unsigned i = 0; i < table.header.nent; ++i) {
        struct kvm_cpuid_entry2 *entry = &table.entries[i];
        if (entry->function == TLFS_HV_CPUID_FEATURES) {
            available = entry->eax;
            entry->eax &= privileges;
            entry->ebx = entry->ecx = 0;
            entry->edx &= features;
        }
    }
    if ((available & privileges) != privileges) {
        printf("tlfs-skip KVM Hyper-V CPUID lacks guest MSR access: EAX=0x%x\n", available);
        return TEST_SKIP;
    }
    struct kvm_cpuid_entry2 basic = {
        .function = 1, .ecx = UINT32_C(1) << 31,
    };
    if (state) {
        struct {
            struct kvm_cpuid2 header;
            struct kvm_cpuid_entry2 entries[256];
        } cpu = {.header.nent = 256};
        if (KVM_CALL(fd, KVM_GET_SUPPORTED_CPUID, &cpu.header) < 0)
            return TEST_INFRA;
        bool have_extended = false;
        for (unsigned i = 0; i < cpu.header.nent; ++i) {
            if (cpu.entries[i].function == 1) {
                basic = cpu.entries[i];
                basic.ecx |= UINT32_C(1) << 31;
            } else if (cpu.entries[i].function == 0x80000001) {
                table.entries[table.header.nent++] = cpu.entries[i];
                have_extended = true;
            }
        }
        if (!have_extended) {
            fputs("KVM does not provide extended CPU features for the TLFS state guest\n", stderr);
            return TEST_INFRA;
        }
    }
    table.entries[table.header.nent++] = basic;
    if (KVM_CALL(vcpu, KVM_SET_CPUID2, &table.header) < 0)
        return TEST_INFRA;
    return TEST_PASS;
}

static test_result_t probe(enum tlfs_instruction instruction, struct tlfs_registers *regs,
                           uint32_t features, int *guest_gp)
{
    int fd = open(KVM_DEVICE, O_RDWR | O_CLOEXEC);
    int vm = -1, vcpu = -1, run_size = 0;
    void *memory = MAP_FAILED;
    struct kvm_run *run = MAP_FAILED;
    test_result_t result = TEST_INFRA;
    if (fd < 0) {
        perror(KVM_DEVICE);
        goto out;
    }
    vm = KVM_CALL(fd, KVM_CREATE_VM, 0);
    if (vm < 0)
        goto out;
    memory = mmap(NULL, GUEST_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        perror("mmap KVM guest memory");
        goto out;
    }
    tlfs_install_payload((uint8_t *)memory + GUEST_CODE, instruction);
    if (guest_gp) {
        /* Real mode #GP vector and handler. A distinct I/O exit proves delivery. */
        const uint16_t vector[] = {GUEST_GP_HANDLER, 0};
        const uint8_t handler[] = {0xe6, GUEST_GP_PORT, 0xf4};
        memcpy((uint8_t *)memory + GUEST_GP_VECTOR * sizeof(vector), vector, sizeof(vector));
        memcpy((uint8_t *)memory + GUEST_GP_HANDLER, handler, sizeof(handler));
    }
    struct kvm_userspace_memory_region slot = {
        .memory_size = GUEST_PAGE, .userspace_addr = (uintptr_t)memory,
    };
    if (KVM_CALL(vm, KVM_SET_USER_MEMORY_REGION, &slot) < 0)
        goto out;
    vcpu = KVM_CALL(vm, KVM_CREATE_VCPU, 0);
    if (vcpu < 0)
        goto out;
    result = configure_cpuid(fd, vcpu, features, 0, false);
    if (result != TEST_PASS)
        goto out;
    result = TEST_INFRA;
    if (guest_gp) {
        int supported = KVM_CALL(fd, KVM_CHECK_EXTENSION, KVM_CAP_HYPERV_ENFORCE_CPUID);
        if (supported <= 0) {
            if (!supported) {
                puts("tlfs-skip KVM_CAP_HYPERV_ENFORCE_CPUID unavailable");
                result = TEST_SKIP;
            }
            goto out;
        }
        struct kvm_enable_cap cap = {.cap = KVM_CAP_HYPERV_ENFORCE_CPUID, .args = {1}};
        if (KVM_CALL(vcpu, KVM_ENABLE_CAP, &cap) < 0)
            goto out;
    }
    printf("tlfs-profile provider=kvm target=KVM features_eax=0x%x enforce_cpuid=%d\n",
           features, guest_gp != NULL);
    run_size = KVM_CALL(fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    if (run_size < (int)sizeof(*run)) {
        fprintf(stderr, "Invalid KVM vCPU mapping size: %d\n", run_size);
        goto out;
    }
    run = mmap(NULL, run_size, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
    if (run == MAP_FAILED) {
        perror("mmap KVM vCPU");
        goto out;
    }
    struct kvm_sregs sregs;
    if (KVM_CALL(vcpu, KVM_GET_SREGS, &sregs) < 0)
        goto out;
    sregs.cs.base = 0;
    sregs.cs.selector = 0;
    sregs.idt.base = 0;
    sregs.idt.limit = 0x3ff;
    struct kvm_regs gprs = {
        .rax = regs->eax, .rbx = regs->ebx, .rcx = regs->ecx, .rdx = regs->edx,
        .rip = GUEST_CODE, .rsp = GUEST_PAGE, .rflags = 2,
    };
    if (KVM_CALL(vcpu, KVM_SET_SREGS, &sregs) < 0 ||
        KVM_CALL(vcpu, KVM_SET_REGS, &gprs) < 0 ||
        KVM_CALL(vcpu, KVM_RUN, 0) < 0)
        goto out;
    if (run->exit_reason != KVM_EXIT_IO || run->io.direction != KVM_EXIT_IO_OUT ||
        (run->io.port != TLFS_EXIT_PORT && !(guest_gp && run->io.port == GUEST_GP_PORT)) ||
        run->io.size != 1 || run->io.count != 1) {
        printf("tlfs-fail missing child completion: instruction=%d KVM exit=%u\n",
               instruction, run->exit_reason);
        result = run->exit_reason == KVM_EXIT_SHUTDOWN ||
                 run->exit_reason == KVM_EXIT_EXCEPTION ? TEST_FAIL : TEST_INFRA;
        goto out;
    }
    if (KVM_CALL(vcpu, KVM_GET_REGS, &gprs) < 0)
        goto out;
    if (guest_gp)
        *guest_gp = run->io.port == GUEST_GP_PORT;
    *regs = (struct tlfs_registers){gprs.rax, gprs.rbx, gprs.rcx, gprs.rdx};
    result = TEST_PASS;
out:
    if (run != MAP_FAILED)
        munmap(run, run_size);
    if (vcpu >= 0)
        close(vcpu);
    if (vm >= 0)
        close(vm);
    if (memory != MAP_FAILED)
        munmap(memory, GUEST_PAGE);
    if (fd >= 0)
        close(fd);
    return result;
}

test_result_t tlfs_probe(enum tlfs_instruction instruction, struct tlfs_registers *regs)
{
    return probe(instruction, regs, TLFS_HV_ACCESS_HYPERCALL | TLFS_HV_ACCESS_VP_INDEX, NULL);
}

test_result_t tlfs_kvm_probe_vp_index(int advertise, int *guest_gp, struct tlfs_registers *regs)
{
    uint32_t features = TLFS_HV_ACCESS_HYPERCALL;
    if (advertise)
        features |= TLFS_HV_ACCESS_VP_INDEX;
    *regs = (struct tlfs_registers){.eax = UINT32_MAX, .ecx = TLFS_HV_MSR_VP_INDEX,
                                   .edx = UINT32_MAX};
    return probe(TLFS_RDMSR, regs, features, guest_gp);
}

static test_result_t run_state_vp(int vcpu, void *memory, int run_size, bool synic,
                                  const struct tlfs_state_entry *entry)
{
    struct kvm_sregs sregs;
    if (KVM_CALL(vcpu, KVM_GET_SREGS, &sregs) < 0)
        return TEST_INFRA;
    sregs.cs = (struct kvm_segment){
        .selector = entry->code, .limit = UINT32_MAX, .type = 11, .present = 1, .s = 1,
        .l = entry->long_mode, .db = !entry->long_mode, .g = 1,
    };
    sregs.ss = sregs.ds = sregs.es = (struct kvm_segment){
        .selector = entry->data, .limit = UINT32_MAX, .type = 3, .present = 1, .s = 1,
        .db = 1, .g = 1,
    };
    sregs.gdt.base = entry->gdt;
    sregs.gdt.limit = entry->gdt_limit;
    sregs.idt.base = entry->idt;
    sregs.idt.limit = entry->idt_limit;
    sregs.cr0 = entry->cr0;
    sregs.cr3 = entry->cr3;
    sregs.cr4 = entry->cr4;
    sregs.efer = entry->efer;
    struct kvm_regs regs = {.rip = entry->rip, .rsp = entry->rsp, .rflags = 2};
    if (KVM_CALL(vcpu, KVM_SET_SREGS, &sregs) < 0 || KVM_CALL(vcpu, KVM_SET_REGS, &regs) < 0)
        return TEST_INFRA;
    if (synic) {
        struct kvm_enable_cap cap = {.cap = KVM_CAP_HYPERV_SYNIC2};
        if (KVM_CALL(vcpu, KVM_ENABLE_CAP, &cap) < 0)
            return TEST_INFRA;
    }
    struct kvm_run *run = mmap(NULL, run_size, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
    if (run == MAP_FAILED) {
        perror("mmap KVM state vCPU");
        return TEST_INFRA;
    }
    test_result_t result = TEST_INFRA;
    for (unsigned i = 0; i < 32; ++i) {
        if (KVM_CALL(vcpu, KVM_RUN, 0) < 0)
            goto out;
        if (run->exit_reason == KVM_EXIT_HYPERV && run->hyperv.type == KVM_EXIT_HYPERV_SYNIC)
            continue;
        if (run->exit_reason == KVM_EXIT_IO && run->io.direction == KVM_EXIT_IO_OUT &&
            run->io.size == 1 && run->io.count == 1) {
            uint8_t value = *((uint8_t *)run + run->io.data_offset);
            result = tlfs_finish_state(memory, run->io.port, value);
            goto out;
        }
        printf("tlfs-fail missing state completion: KVM exit=%u\n", run->exit_reason);
        result = TEST_FAIL;
        goto out;
    }
    puts("tlfs-infra too many KVM SynIC exits");
out:
    if (munmap(run, run_size) != 0) {
        perror("munmap KVM state vCPU");
        return TEST_INFRA;
    }
    return result;
}

test_result_t tlfs_execute_state(const struct tlfs_state_setup *setup)
{
    int fd = open(KVM_DEVICE, O_RDWR | O_CLOEXEC);
    int vm = -1, vcpu[2] = {-1, -1};
    void *memory = MAP_FAILED;
    test_result_t result = TEST_INFRA;
    bool synic = setup->privileges & TLFS_ACCESS_SYNIC;
    bool lapic = setup->privileges & (TLFS_ACCESS_SYNIC | TLFS_ACCESS_APIC);
    if (fd < 0) {
        perror(KVM_DEVICE);
        return TEST_INFRA;
    }
    vm = KVM_CALL(fd, KVM_CREATE_VM, 0);
    if (vm < 0)
        goto out;
    if (synic) {
        int supported = KVM_CALL(fd, KVM_CHECK_EXTENSION, KVM_CAP_HYPERV_SYNIC2);
        if (supported <= 0) {
            if (!supported) {
                puts("tlfs-skip KVM_CAP_HYPERV_SYNIC2 unavailable");
                result = TEST_SKIP;
            }
            goto out;
        }
    }
    /* KVM implements the SynIC and the APIC MSRs only with an in-kernel local APIC. */
    if (lapic) {
        struct kvm_enable_cap cap = {.cap = KVM_CAP_SPLIT_IRQCHIP};
        if (KVM_CALL(vm, KVM_ENABLE_CAP, &cap) < 0)
            goto out;
    }
    memory = mmap(NULL, TLFS_STATE_SIZE, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        perror("mmap KVM state guest memory");
        goto out;
    }
    struct tlfs_state_entry entry;
    if (tlfs_prepare_state(memory, setup, &entry) != TEST_PASS)
        goto out;
    struct kvm_userspace_memory_region slot = {
        .guest_phys_addr = TLFS_STATE_BASE, .memory_size = TLFS_STATE_SIZE,
        .userspace_addr = (uintptr_t)memory,
    };
    if (KVM_CALL(vm, KVM_SET_USER_MEMORY_REGION, &slot) < 0)
        goto out;
    int run_size = KVM_CALL(fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    if (run_size < (int)sizeof(struct kvm_run)) {
        fprintf(stderr, "Invalid KVM vCPU mapping size: %d\n", run_size);
        goto out;
    }
    for (unsigned i = 0; i < setup->vps; ++i) {
        vcpu[i] = KVM_CALL(vm, KVM_CREATE_VCPU, i);
        if (vcpu[i] < 0)
            goto out;
        result = configure_cpuid(fd, vcpu[i], setup->privileges, setup->features, true);
        if (result != TEST_PASS)
            goto out;
        result = TEST_INFRA;
        if (i && lapic) {
            struct kvm_mp_state mp = {.mp_state = KVM_MP_STATE_RUNNABLE};
            if (KVM_CALL(vcpu[i], KVM_SET_MP_STATE, &mp) < 0)
                goto out;
        }
    }
    struct tlfs_state *state = (void *)((uint8_t *)memory + TLFS_STATE_DATA - TLFS_STATE_BASE);
    for (unsigned i = 0; i < setup->vps; ++i) {
        state->vp = i;
        state->status = state->step = 0;
        result = run_state_vp(vcpu[i], memory, run_size, synic, &entry);
        if (result != TEST_PASS)
            break;
    }
out:
    for (unsigned i = 0; i < 2; ++i)
        if (vcpu[i] >= 0)
            close(vcpu[i]);
    if (vm >= 0)
        close(vm);
    if (memory != MAP_FAILED && munmap(memory, TLFS_STATE_SIZE) != 0) {
        perror("munmap KVM state guest memory");
        result = TEST_INFRA;
    }
    close(fd);
    return result;
}

/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(__i386__)
#include <sys/io.h>
#endif
#include <termios.h>
#include <unistd.h>

#include "rig/util.h"
#include "virtio/virtio_pci.h"
#include "virtio/virtio_mmio.h"
#include "virtio/vring.h"
#include "virtio/vring_packed.h"
#include "virtio/virtio_test.h"
#include "virtio/virtio_dispatch.h"
#include "rig/cmdline.h"
#include "rig/guest.h"

/* Pretty listing for interactive use; columns adapt to terminal width. */
static void list_tests(void)
{
    int n = test_count();
    int name_w = 4, sec_w = 7;
    for (int i = 0; i < n; i++) {
        struct test_entry *t = test_get(i);
        int nl = (int)strlen(t->name);
        int sl = (int)strlen(t->spec_section);
        if (nl > name_w) name_w = nl;
        if (sl > sec_w) sec_w = sl;
    }
    int ver_w = 4;
    int width = rig_catalog_terminal_width(STDERR_FILENO);
    int fixed = name_w + 1 + ver_w + 1 + sec_w + 1;
    int desc_w = width - fixed;
    if (desc_w < 20) desc_w = 20;

    for (int i = 0; i < n; i++) {
        struct test_entry *t = test_get(i);
        char version[16];
        snprintf(version, sizeof(version), "%u.%u",
                 t->spec_version >> 8, t->spec_version & 0xff);
        rig_catalog_pretty_write(stdout, t->name, t->desc, version,
                                 t->spec_section, name_w, desc_w);
    }
}

/*
 * Map a final verdict to the init exit code. Only TEST_FAIL and the
 * synthetic TEST_XPASS surface as failures; XFAIL is the expected
 * outcome for a flagged test.
 */
static int verdict_failed(test_result_t r)
{
    return (r == TEST_FAIL || r == TEST_XPASS) ? 1 : 0;
}

/*
 * Parse vv.test= from /proc/cmdline.
 * Returns the test name, "all", "list", or NULL if not present.
 */
static const char *parse_cmdline_test(void)
{
    static char cmdline[4096], name[4096];
    if (!rig_cmdline_read(cmdline, sizeof(cmdline))
        || !rig_cmdline_value(cmdline, "vv.test", name, sizeof(name)))
        return NULL;
    return name;
}

/*
 * Multiplier for the positive wait timeout. The runner sets
 * vv.wait_scale on the kernel command line to the host
 * oversubscription factor. Referenced by the wait helpers in test.h.
 */
int vv_wait_scale = 1;

/*
 * Parse vv.wait_scale= from /proc/cmdline and apply it. Absent or
 * malformed leaves the default of 1, so an unloaded run is unchanged.
 */
static void parse_cmdline_wait_scale(void)
{
    char cmdline[4096], value[32];
    if (!rig_cmdline_read(cmdline, sizeof(cmdline))
        || !rig_cmdline_value(cmdline, "vv.wait_scale", value, sizeof(value)))
        return;
    int v = atoi(value);
    if (v > 0)
        vv_wait_scale = v;
}

static void shutdown(int failures)
{
    fflush(stdout);
    fflush(stderr);

    /*
     * The verdict marker we just printed sits in the kernel TTY
     * transmit buffer. Drain the local TTY layer first.
     */
    tcdrain(STDOUT_FILENO);
    tcdrain(STDERR_FILENO);

    /*
     * tcdrain only flushes the guest TTY into the hvc/virtio-console
     * virtqueue. The VMM still has to consume that virtqueue and push
     * the bytes into the host pipe. That step is asynchronous. If we
     * trigger the VMM exit immediately (port 0x501 on CH, ACPI off on
     * QEMU) the unread tail of the virtqueue is dropped on the floor
     * and the host scrapes a marker less console, classifying the
     * test as FAIL or WEDGED at random. Under heavy host parallelism
     * the race opens wide enough to lose the marker on every run.
     *
     * The host runner kills the VM as soon as it sees a result marker
     * on the console, so under the normal runner we do not have to
     * self exit at all. Wait here for that kill. As a fallback for
     * standalone use (no host scraper), bail out via the slow path
     * after a generous timeout so the byte stream has time to drain.
     */
    for (int i = 0; i < 20; i++)
        usleep(50 * 1000);

#if defined(__x86_64__) || defined(__i386__)
    int fd = open("/dev/port", O_WRONLY);
    if (fd >= 0) {
        uint8_t val = 0x01;
        lseek(fd, 0x501, SEEK_SET);
        ssize_t r = write(fd, &val, 1);
        (void)r;
        close(fd);
    } else {
        if (iopl(3) != 0)
            ioperm(0x501, 1, 1);
        outb(0x01, 0x501);
    }
#endif

    rig_guest_poweroff();
    _exit(failures ? 1 : 0);
}

static void print_banner(FILE *f)
{
    fprintf(f, "        _      _\n"
              " /\\   /(_)_ __| |_\n"
              " \\ \\ / / | '__| __|\n"
              "  \\ V /| | |  | |_\n"
              "   \\_/ |_|_|   \\__|\n"
              "   /\\   /(_) | | __ _(_)_ __\n"
              "   \\ \\ / / | | |/ _` | | '_ \\\n"
              "    \\ V /| | | | (_| | | | | |\n"
              "     \\_/ |_|_|_|\\__,_|_|_| |_|\n\n");
}

int main(int argc, char **argv)
{
    /* Optional banner on the host (--banner). Hidden by default to
     * keep machine-readable output (e.g. from --list) clean. */
    if (argc > 1 && strcmp(argv[1], "--banner") == 0) {
        print_banner(stdout);
        return 0;
    }

    /* Handle --list when run on the host */
    if (argc > 1 && strcmp(argv[1], "--list") == 0) {
        list_tests();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--list-tsv") == 0) {
        virtio_list_tests_tsv(stdout);
        return 0;
    }

    /* Refuse to run tests unless we are PID 1 (inside a VM) */
    if (!rig_guest_is_init()) {
        fprintf(stderr,
                "Usage: ./init --list | --list-tsv | --banner\n");
        fprintf(stderr, "Run './run -m <vmm>' to execute tests in a VM.\n");
        return 1;
    }

    /* Mount procfs and sysfs (we are PID 1 in initramfs) */
    rig_guest_mounts(1, NULL);

    printf("\n[vv] virt-villain\n\n");

    const char *test_name = parse_cmdline_test();
    int mmio_transport = 0;
    FILE *cmdline_file = fopen("/proc/cmdline", "r");
    if (cmdline_file) {
        char cmdline[4096];
        if (fgets(cmdline, sizeof(cmdline), cmdline_file))
            mmio_transport = strstr(cmdline, "vv.transport=mmio") != NULL;
        fclose(cmdline_file);
    }
    parse_cmdline_wait_scale();

    if (!test_name || strcmp(test_name, "all") == 0) {
        /* Run all tests */
        int failures = 0;
        int n = test_count();
        for (int i = 0; i < n; i++) {
            struct test_entry *te = test_get(i);
            failures += verdict_failed(
                virtio_dispatch_test(te, mmio_transport != 0));
        }
        printf("\n%d/%d tests passed\n", n - failures, n);
        shutdown(failures);
    }

    if (strcmp(test_name, "list") == 0) {
        list_tests();
        shutdown(0);
    }

    if (strcmp(test_name, "probe") == 0) {
        if (mmio_transport) {
            struct virtio_mmio_dev dev;
            if (virtio_mmio_find(&dev) < 0) {
                printf("[vv] MMIO capability probe could not find a device\n");
                shutdown(1);
            }
            uint64_t features = 0;
            for (unsigned w = 0; w < 2; w++) {
                mmio_write32(&dev, VIRTIO_MMIO_DEVICE_FEATURES_SEL, w);
                features |= (uint64_t)mmio_read32(
                    &dev, VIRTIO_MMIO_DEVICE_FEATURES) << (32 * w);
            }
            uint32_t nq;
            for (nq = 0; nq <= UINT16_MAX; nq++) {
                mmio_write32(&dev, VIRTIO_MMIO_QUEUE_SEL, nq);
                if (!mmio_read32(&dev, VIRTIO_MMIO_QUEUE_NUM_MAX))
                    break;
            }
            printf("PROBE\t0x%04x\t0x%016llx%016llx\t%u\t1\t0\n",
                   0x1040 + dev.device_id,
                   0ULL,
                   (unsigned long long)features, nq);
            shutdown(0);
        }
        /* Probe all known device types and report feature bits. */
        static const uint16_t dev_ids[] = {
#define X(name) VIRTIO_PCI_DEVICE_##name,
            VIRTIO_PCI_DEVICE_IDS(X)
#undef X
        };
        for (size_t i = 0; i < sizeof(dev_ids) / sizeof(dev_ids[0]); i++) {
            struct virtio_dev dev;
            if (virtio_pci_find(dev_ids[i], &dev) < 0)
                continue;
            volatile struct virtio_pci_common_cfg *cfg = dev.common;
            unsigned __int128 features = 0;
            for (unsigned w = 0; w < 4; w++) {
                cfg->device_feature_select = w;
                __sync_synchronize();
                features |= (unsigned __int128)cfg->device_feature << (32 * w);
            }
            uint16_t nq = cfg->num_queues;
            uint8_t has_isr = dev.isr ? 1 : 0;
            uint8_t has_cfg_cap = dev.pci_cfg_cap_offset ? 1 : 0;
            printf("PROBE\t0x%04x\t0x%016llx%016llx\t%u\t%u\t%u\n",
                   dev_ids[i],
                   (unsigned long long)(features >> 64),
                   (unsigned long long)features, nq,
                   has_isr, has_cfg_cap);
        }
        shutdown(0);
    }

    /*
     * Run one or more named tests. Multiple names are comma separated
     * on the kernel command line: vv.test=A,B,C. Each test gets a
     * full device reset cycle between runs.
     */
    int failures = 0;
    char *names = strdup(test_name);
    char *saveptr = NULL;
    char *tok = strtok_r(names, ",", &saveptr);
    while (tok) {
        struct test_entry *t = test_find(tok);
        if (!t) {
            printf("Unknown test: %s\n", tok);
            failures++;
            tok = strtok_r(NULL, ",", &saveptr);
            continue;
        }
        failures += verdict_failed(
            virtio_dispatch_test(t, mmio_transport != 0));
        tok = strtok_r(NULL, ",", &saveptr);
    }
    free(names);
    shutdown(failures);
}

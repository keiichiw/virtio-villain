/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CLI entry point for the x86-64 Linux userspace Virtio oracle runner.
 *
 * Test catalog listing, XFAIL remapping and split/packed/MMIO dispatch are
 * shared with bin/virtio/init.c via lib/virtio/dispatch.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "oracle_internal.h"

#include "rig/util.h"
#include "virtio/virtio_dispatch.h"
#include "virtio/virtio_pci.h"
#include "virtio/virtio_test.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int vv_wait_scale = 1;

static const char *g_oracle_path;
static bool g_singleport;
static bool g_no_emerg;

static int run_single_test(struct test_entry *t)
{
    bool is_mmio = (t->flags & TEST_FLAG_MMIO) != 0;
    uint16_t active_dev_id = (is_mmio || t->device_id == 0)
                             ? VIRTIO_PCI_DEVICE_BLK : t->device_id;

    ram_init_arena();
    mmio_bridge_init_traps();
    pci_emu_init(active_dev_id, is_mmio);
    atexit(pci_emu_cleanup);

    dev_client_set_config(g_oracle_path, active_dev_id, is_mmio,
                          g_singleport, g_no_emerg);
    mmio_bridge_start_worker();

    test_result_t r = virtio_dispatch_test(t, false);

    /*
     * Tear down SIGSEGV trap mappings before stopping the worker thread so
     * no late access can enter mmio_bridge_rpc() after shutdown.
     */
    mmio_bridge_cleanup_traps();
    int shutdown_rc = mmio_bridge_stop_worker();
    pci_emu_cleanup();
    ram_cleanup_arena();
    if (shutdown_rc < 0)
        return 1;
    return (r == TEST_FAIL || r == TEST_WEDGED || r == TEST_XPASS) ? 1 : 0;
}

static void print_usage(FILE *f, const char *prog)
{
    fprintf(f,
            "Usage:\n"
            "  %s --list | --list-tsv\n"
            "  %s [--oracle PATH] [--singleport] [--no-emerg] <TEST>\n"
            "\n"
            "Options:\n"
            "  --list, --list-tsv  Print compiled tests as TSV\n"
            "  --oracle PATH       Path to DEV_* oracle binary (overrides LEAN_VIRTIO_ORACLE)\n"
            "  --singleport        Configure console oracle without VIRTIO_CONSOLE_F_MULTIPORT\n"
            "  --no-emerg          Configure console oracle without VIRTIO_CONSOLE_F_EMERG_WRITE\n"
            "  -h, --help          Show this help\n",
            prog, prog);
}

int main(int argc, char **argv)
{
    const char *name = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout, argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "--list") == 0 ||
            strcmp(argv[i], "--list-tsv") == 0) {
            virtio_list_tests_tsv(stdout);
            return 0;
        }
        if (strcmp(argv[i], "--oracle") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "error: --oracle requires a path\n");
                return 2;
            }
            g_oracle_path = argv[++i];
        } else if (strcmp(argv[i], "--singleport") == 0) {
            g_singleport = true;
        } else if (strcmp(argv[i], "--no-emerg") == 0) {
            g_no_emerg = true;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(stderr, argv[0]);
            return 2;
        } else if (name) {
            fprintf(stderr, "error: unexpected extra argument: %s\n", argv[i]);
            print_usage(stderr, argv[0]);
            return 2;
        } else {
            name = argv[i];
        }
    }

    if (!name) {
        print_usage(stderr, argv[0]);
        return 2;
    }
    struct test_entry *t = test_find(name);
    if (!t) {
        fprintf(stderr, "Unknown test: %s\n", name);
        return 2;
    }
    return run_single_test(t);
}

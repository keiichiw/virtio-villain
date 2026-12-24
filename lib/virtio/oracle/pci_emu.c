/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Virtual PCI configuration space, temporary sysfs tree, and Rig PCI / IRQ /
 * MMIO discovery implementations for the userspace Virtio oracle runner.
 * Generic PCI capability traversal and MSI-X register helpers are linked from
 * lib/rig/pci_cap.c; synthetic guest memory lives in memory.c.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "oracle_internal.h"
#include "rig/util.h"
#include "rig/irq.h"
#include "rig/mmio.h"
#include "rig/pci.h"
#include "virtio/virtio_mmio.h"
#include "virtio/virtio_pci.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* =========================================================================
 * Virtual PCI Config Space, MSI-X Local State & Temporary Sysfs
 * ========================================================================= */

static uint8_t g_pci_cfg[2][256];
static uint32_t g_bar4_probe[2];
static uint32_t g_bar4_hi[2];
static uint8_t g_msix_table[MSIX_TABLE_BYTES];
static uint8_t g_msix_pba[MSIX_PBA_BYTES];

static uint16_t g_active_dev_id = VIRTIO_PCI_DEVICE_BLK;
static bool g_is_mmio;

static char g_sysfs_root[256];
static char g_sysfs_slot0[320];
static char g_sysfs_slot1[320];
static char g_sysfs_files[4][384];

bool pci_emu_msix_fn_masked(void)
{
    return (rd16(g_pci_cfg[0] + 0x9A) & 0x4000u) != 0;
}

uint8_t *pci_emu_msix_table(void) { return g_msix_table; }
uint8_t *pci_emu_msix_pba(void) { return g_msix_pba; }

void pci_emu_clear_pba_on_unmask(void)
{
    for (uint32_t v = 0; v < ORACLE_MAX_MSIX_VECTORS; ++v) {
        if (!(rd32(g_msix_table + v * 16u + 12u) & 1u))
            g_msix_pba[v / 8u] &= (uint8_t)~(1u << (v % 8u));
    }
}

void pci_emu_reset_msix_state(void)
{
    memset(g_msix_pba, 0, sizeof(g_msix_pba));
}

static void init_pci_cfg(int idx, uint16_t dev_id, uint32_t dev_cfg_len,
                         uint64_t bar4_phys)
{
    uint8_t *c = g_pci_cfg[idx];
    memset(c, 0, 256);
    wr16(c + 0x00, VIRTIO_PCI_VENDOR);
    wr16(c + 0x02, dev_id);
    wr16(c + 0x04, 0x0006);
    wr16(c + 0x06, 0x0010);
    c[0x08] = 0x01;
    c[0x0B] = 0x01;
    wr32(c + 0x20, (uint32_t)(bar4_phys | 4u));
    wr32(c + 0x24, (uint32_t)(bar4_phys >> 32));
    wr16(c + 0x2C, VIRTIO_PCI_VENDOR);
    wr16(c + 0x2E, dev_id >= 0x1040 ? dev_id - 0x1040 : dev_id);
    c[0x34] = 0x40;

    /* COMMON @ 0x40, NOTIFY @ 0x50, ISR @ 0x64, DEVCFG @ 0x74, PCI_CFG @ 0x84, MSI-X @ 0x98 */
    c[0x40] = 0x09; c[0x41] = 0x50; c[0x42] = 16;
    c[0x43] = VIRTIO_PCI_CAP_COMMON_CFG; c[0x44] = 4;
    wr32(c + 0x48, BAR_OFF_COMMON); wr32(c + 0x4C, 0x100);

    c[0x50] = 0x09; c[0x51] = 0x64; c[0x52] = 20;
    c[0x53] = VIRTIO_PCI_CAP_NOTIFY_CFG; c[0x54] = 4;
    wr32(c + 0x58, BAR_OFF_NOTIFY); wr32(c + 0x5C, 0x1000); wr32(c + 0x60, 4);

    c[0x64] = 0x09; c[0x65] = 0x74; c[0x66] = 16;
    c[0x67] = VIRTIO_PCI_CAP_ISR_CFG; c[0x68] = 4;
    wr32(c + 0x6C, BAR_OFF_ISR); wr32(c + 0x70, 0x1000);

    c[0x74] = 0x09; c[0x75] = 0x84; c[0x76] = 16;
    c[0x77] = VIRTIO_PCI_CAP_DEVICE_CFG; c[0x78] = 4;
    wr32(c + 0x7C, BAR_OFF_DEVCFG); wr32(c + 0x80, dev_cfg_len);

    c[0x84] = 0x09; c[0x85] = 0x98; c[0x86] = 20;
    c[0x87] = VIRTIO_PCI_CAP_PCI_CFG;

    c[0x98] = PCI_CAP_ID_MSIX; c[0x99] = 0x00;
    wr16(c + 0x9A, 7);
    wr32(c + 0x9C, BAR_OFF_MSIX_TABLE | 4u);
    wr32(c + 0xA0, BAR_OFF_MSIX_PBA | 4u);

    g_bar4_probe[idx] = (uint32_t)(bar4_phys | 4u);
    g_bar4_hi[idx] = (uint32_t)(bar4_phys >> 32);
}

static bool pci_cfg_region(uint8_t bar, uint32_t off, uint32_t *reg,
                           uint32_t *roff)
{
    if (bar != 4)
        return false;
    if (off < 0x1000u) { *reg = REG_PCI_COMMON; *roff = off; return true; }
    if (off < 0x2000u) { *reg = REG_PCI_ISR;    *roff = off - 0x1000u; return true; }
    if (off < 0x3000u) { *reg = REG_PCI_DEVCFG; *roff = off - 0x2000u; return true; }
    if (off < 0x4000u) { *reg = REG_PCI_NOTIFY; *roff = off - 0x3000u; return true; }
    return false;
}

static ssize_t synth_pread(int idx, void *buf, size_t cnt, off_t off)
{
    if (off < 0 || off >= 256)
        return 0;
    if (cnt > (size_t)(256 - off))
        cnt = (size_t)(256 - off);
    uint8_t *c = g_pci_cfg[idx];
    if (idx == 0 && off == 0x94 && (cnt == 1 || cnt == 2 || cnt == 4)) {
        uint32_t reg = 0, roff = 0, len = rd32(c + 0x90);
        uint64_t val = ((len == 1 || len == 2 || len == 4) &&
                        pci_cfg_region(c[0x88], rd32(c + 0x8C), &reg, &roff))
                       ? mmio_bridge_rpc(CMD_READ, reg, roff, len, 0) : 0;
        uint8_t tmp[4];
        wr32(tmp, (uint32_t)val);
        memcpy(buf, tmp, cnt);
        return (ssize_t)cnt;
    }
    if (off == 0x20 && cnt == 4) {
        wr32(buf, g_bar4_probe[idx]);
        return 4;
    }
    if (off == 0x24 && cnt == 4) {
        wr32(buf, g_bar4_hi[idx]);
        return 4;
    }
    memcpy(buf, c + off, cnt);
    return (ssize_t)cnt;
}

static ssize_t synth_pwrite(int idx, const void *buf, size_t cnt, off_t off)
{
    if (off < 0 || off >= 256)
        return 0;
    if (cnt > (size_t)(256 - off))
        cnt = (size_t)(256 - off);
    uint8_t *c = g_pci_cfg[idx];
    const uint8_t *in = (const uint8_t *)buf;

    if (off == 0x20 && cnt == 4) {
        uint64_t base = idx == 0 ? BAR4_PHYS_BASE : SIB_BAR4_PHYS_BASE;
        g_bar4_probe[idx] = (rd32(in) == 0xFFFFFFFFu)
                            ? (uint32_t)(~(BAR4_SIZE - 1ULL) | 4u)
                            : (uint32_t)(base | 4u);
        return 4;
    }
    if (off == 0x24 && cnt == 4) {
        g_bar4_hi[idx] = (rd32(in) == 0xFFFFFFFFu) ? 0xFFFFFFFFu : 0u;
        return 4;
    }
    if (off == 0x04 && (cnt == 2 || cnt == 4)) {
        wr16(c + 0x04, rd16(in) & 0x0407u);
        return (ssize_t)cnt;
    }
    if (off >= 0x88 && off < 0x94 && cnt <= (size_t)(0x94 - off)) {
        memcpy(c + off, in, cnt);
        return (ssize_t)cnt;
    }
    if (idx == 0 && off == 0x94 && (cnt == 1 || cnt == 2 || cnt == 4)) {
        uint32_t reg = 0, roff = 0, len = rd32(c + 0x90);
        uint64_t v = 0;
        for (size_t i = 0; i < cnt; ++i)
            v |= ((uint64_t)in[i]) << (8 * i);
        if ((len == 1 || len == 2 || len == 4) &&
            pci_cfg_region(c[0x88], rd32(c + 0x8C), &reg, &roff))
            (void)mmio_bridge_rpc(CMD_WRITE, reg, roff, len, v);
        return (ssize_t)cnt;
    }
    if ((off == 0x9A && cnt == 2) || (off == 0x98 && cnt == 4)) {
        uint16_t prev = rd16(c + 0x9A);
        uint16_t raw = (off == 0x9A) ? rd16(in) : (uint16_t)(rd32(in) >> 16);
        uint16_t nw = (prev & 0x3FFFu) | (raw & 0xC000u);
        wr16(c + 0x9A, nw);
        if (idx == 0) {
            if ((prev & 0x4000u) && !(nw & 0x4000u))
                pci_emu_clear_pba_on_unmask();
            (void)mmio_bridge_rpc(CMD_SET_MSIX, 0, 0, ORACLE_MAX_MSIX_VECTORS,
                                  (nw & 0x8000u) ? 1u : 0u);
        }
        return (ssize_t)cnt;
    }
    return (ssize_t)cnt;
}

static ssize_t cfg_pread(int fd, void *buf, size_t cnt, off_t off)
{
    if (fd == SYNTH_PCI_FD_PRIMARY)
        return synth_pread(0, buf, cnt, off);
    if (fd == SYNTH_PCI_FD_SIBLING)
        return synth_pread(1, buf, cnt, off);
    return pread(fd, buf, cnt, off);
}

static ssize_t cfg_pwrite(int fd, const void *buf, size_t cnt, off_t off)
{
    if (fd == SYNTH_PCI_FD_PRIMARY)
        return synth_pwrite(0, buf, cnt, off);
    if (fd == SYNTH_PCI_FD_SIBLING)
        return synth_pwrite(1, buf, cnt, off);
    return pwrite(fd, buf, cnt, off);
}

extern int __real_close(int fd);
extern int __real_usleep(useconds_t usec);

int __wrap_close(int fd);
int __wrap_usleep(useconds_t usec);
int __wrap_virtio_mmio_find(struct virtio_mmio_dev *dev);
int __wrap_virtio_mmio_find_type(struct virtio_mmio_dev *dev, uint32_t device_id);

int __wrap_close(int fd)
{
    if (fd == SYNTH_PCI_FD_PRIMARY || fd == SYNTH_PCI_FD_SIBLING)
        return 0;
    return __real_close(fd);
}

int __wrap_usleep(useconds_t u)
{
    return __real_usleep(u >= 10000 ? 100 : (u >= 1000 ? 20 : u));
}

void pci_emu_cleanup_sysfs_async(void)
{
    for (int i = 0; i < 4; ++i) {
        if (g_sysfs_files[i][0]) {
            unlink(g_sysfs_files[i]);
            g_sysfs_files[i][0] = '\0';
        }
    }
    if (g_sysfs_slot0[0]) {
        rmdir(g_sysfs_slot0);
        g_sysfs_slot0[0] = '\0';
    }
    if (g_sysfs_slot1[0]) {
        rmdir(g_sysfs_slot1);
        g_sysfs_slot1[0] = '\0';
    }
    if (g_sysfs_root[0]) {
        rmdir(g_sysfs_root);
        g_sysfs_root[0] = '\0';
    }
}

static void write_hex_file_exclusive(const char *path, uint16_t v)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0)
        rig_die("create sysfs file %s: %s", path, strerror(errno));
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        rig_die("fdopen sysfs file %s", path);
    }
    if (fprintf(f, "0x%04x\n", v) < 0 || fclose(f) != 0)
        rig_die("write sysfs file %s", path);
}

static void init_sysfs(uint16_t d0, uint16_t d1)
{
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !tmpdir[0])
        tmpdir = "/tmp";

    char tmpl[256];
    int n = snprintf(tmpl, sizeof(tmpl), "%s/vv_oracle_sysfs_XXXXXX", tmpdir);
    if (n < 0 || (size_t)n >= sizeof(tmpl))
        rig_die("TMPDIR path too long");
    if (!mkdtemp(tmpl))
        rig_die("mkdtemp sysfs root failed: %s", strerror(errno));
    snprintf(g_sysfs_root, sizeof(g_sysfs_root), "%s", tmpl);

    n = snprintf(g_sysfs_slot0, sizeof(g_sysfs_slot0), "%s/0000:00:01.0",
                 g_sysfs_root);
    if (n < 0 || (size_t)n >= sizeof(g_sysfs_slot0) ||
        mkdir(g_sysfs_slot0, 0700) != 0) {
        g_sysfs_slot0[0] = '\0';
        pci_emu_cleanup_sysfs_async();
        rig_die("mkdir sysfs slot0 failed");
    }
    n = snprintf(g_sysfs_slot1, sizeof(g_sysfs_slot1), "%s/0000:00:02.0",
                 g_sysfs_root);
    if (n < 0 || (size_t)n >= sizeof(g_sysfs_slot1) ||
        mkdir(g_sysfs_slot1, 0700) != 0) {
        g_sysfs_slot1[0] = '\0';
        pci_emu_cleanup_sysfs_async();
        rig_die("mkdir sysfs slot1 failed");
    }

    const struct {
        const char *dir;
        const char *name;
        uint16_t val;
    } entries[4] = {
        { g_sysfs_slot0, "vendor", VIRTIO_PCI_VENDOR },
        { g_sysfs_slot0, "device", d0 },
        { g_sysfs_slot1, "vendor", VIRTIO_PCI_VENDOR },
        { g_sysfs_slot1, "device", d1 },
    };
    for (int i = 0; i < 4; ++i) {
        n = snprintf(g_sysfs_files[i], sizeof(g_sysfs_files[i]), "%s/%s",
                     entries[i].dir, entries[i].name);
        if (n < 0 || (size_t)n >= sizeof(g_sysfs_files[i])) {
            g_sysfs_files[i][0] = '\0';
            pci_emu_cleanup_sysfs_async();
            rig_die("sysfs file path too long");
        }
        write_hex_file_exclusive(g_sysfs_files[i], entries[i].val);
    }
}

void pci_emu_init(uint16_t active_dev_id, bool is_mmio)
{
    g_active_dev_id = active_dev_id;
    g_is_mmio = is_mmio;
    memset(g_msix_table, 0, sizeof(g_msix_table));
    memset(g_msix_pba, 0, sizeof(g_msix_pba));

    uint32_t dlen = (active_dev_id == VIRTIO_PCI_DEVICE_RNG) ? 0
                  : (active_dev_id == VIRTIO_PCI_DEVICE_CONSOLE) ? 12 : 64;
    uint16_t sib_id = (active_dev_id == VIRTIO_PCI_DEVICE_CONSOLE)
                      ? VIRTIO_PCI_DEVICE_RNG : VIRTIO_PCI_DEVICE_CONSOLE;
    init_pci_cfg(0, active_dev_id, dlen, BAR4_PHYS_BASE);
    init_pci_cfg(1, sib_id, sib_id == VIRTIO_PCI_DEVICE_CONSOLE ? 12 : 0,
                 SIB_BAR4_PHYS_BASE);
    init_sysfs(active_dev_id, sib_id);
}

void pci_emu_cleanup(void)
{
    pci_emu_cleanup_sysfs_async();
}

/* =========================================================================
 * Rig PCI, IRQ and MMIO Discovery Implementations
 * ========================================================================= */

const char *pci_slot_bdf(const char *slot)
{
    const char *s = strrchr(slot, '/');
    return s ? s + 1 : slot;
}

int pci_rescan(void)
{
    return 0;
}

void pci_enable(const char *slot)
{
    (void)slot;
}

int pci_cfg_open(const char *slot)
{
    if (slot && strstr(slot, "0000:00:02.0"))
        return SYNTH_PCI_FD_SIBLING;
    return SYNTH_PCI_FD_PRIMARY;
}

volatile void *pci_map_bar(const char *slot, int bar)
{
    if (bar != 4)
        return NULL;
    if (slot && strstr(slot, "0000:00:02.0"))
        return (volatile void *)mmio_bridge_sib_bar4();
    return (volatile void *)mmio_bridge_bar4();
}

uint64_t pci_bar_phys(const char *slot, int bar)
{
    if (bar != 4)
        return 0;
    if (slot && strstr(slot, "0000:00:02.0"))
        return SIB_BAR4_PHYS_BASE;
    return BAR4_PHYS_BASE;
}

int pci_find_device_excluding(uint16_t vendor, uint16_t device,
                              const char *const *skip, size_t nskip,
                              char *slot, size_t len)
{
    if (vendor != VIRTIO_PCI_VENDOR)
        return -1;
    uint16_t sib = (g_active_dev_id == VIRTIO_PCI_DEVICE_CONSOLE)
                   ? VIRTIO_PCI_DEVICE_RNG : VIRTIO_PCI_DEVICE_CONSOLE;
    const char *cand = (device == g_active_dev_id) ? g_sysfs_slot0
                     : (device == sib ? g_sysfs_slot1 : NULL);
    if (!cand)
        return -1;
    const char *bdf = pci_slot_bdf(cand);
    for (size_t i = 0; i < nskip; ++i) {
        if (skip[i] && strcmp(skip[i], bdf) == 0)
            return -1;
    }
    snprintf(slot, len, "%s", cand);
    return 0;
}

int pci_find_device_except(uint16_t v, uint16_t d, const char *skip,
                           char *s, size_t n)
{
    return pci_find_device_excluding(v, d, &skip, 1, s, n);
}

int pci_find_device(uint16_t v, uint16_t d, char *s, size_t n)
{
    return pci_find_device_excluding(v, d, NULL, 0, s, n);
}

uint8_t pci_cfg_read8(int fd, uint32_t o)
{
    uint8_t v = 0;
    (void)cfg_pread(fd, &v, 1, o);
    return v;
}

uint16_t pci_cfg_read16(int fd, uint32_t o)
{
    uint16_t v = 0;
    (void)cfg_pread(fd, &v, 2, o);
    return v;
}

uint32_t pci_cfg_read32(int fd, uint32_t o)
{
    uint32_t v = 0;
    (void)cfg_pread(fd, &v, 4, o);
    return v;
}

void pci_cfg_write8(int fd, uint32_t o, uint8_t v)
{
    (void)cfg_pwrite(fd, &v, 1, o);
}

void pci_cfg_write32(int fd, uint32_t o, uint32_t v)
{
    (void)cfg_pwrite(fd, &v, 4, o);
}

int pci_cfg_read_checked(int fd, uint32_t o, void *v, size_t n,
                         char *e, size_t es)
{
    if (cfg_pread(fd, v, n, o) == (ssize_t)n)
        return 0;
    if (e && es)
        snprintf(e, es, "short read @ 0x%x", o);
    return -1;
}

int pci_cfg_write_checked(int fd, uint32_t o, const void *v, size_t n,
                          char *e, size_t es)
{
    if (cfg_pwrite(fd, v, n, o) == (ssize_t)n)
        return 0;
    if (e && es)
        snprintf(e, es, "short write @ 0x%x", o);
    return -1;
}

int __wrap_virtio_mmio_find_type(struct virtio_mmio_dev *dev,
                                 uint32_t device_id)
{
    if (!g_is_mmio)
        return -1;
    memset(dev, 0, sizeof(*dev));
    dev->phys_base = MMIO_PHYS_BASE;
    dev->size = VIRTIO_MMIO_REGION_SIZE;
    dev->base = (volatile void *)mmio_bridge_mmio();
    if (mmio_read32(dev, VIRTIO_MMIO_MAGIC_VALUE) != VIRTIO_MMIO_MAGIC)
        return -1;
    if (mmio_read32(dev, VIRTIO_MMIO_VERSION) < 1)
        return -1;
    dev->device_id = mmio_read32(dev, VIRTIO_MMIO_DEVICE_ID);
    return (device_id && dev->device_id != device_id) ? -1 : 0;
}

int __wrap_virtio_mmio_find(struct virtio_mmio_dev *dev)
{
    return __wrap_virtio_mmio_find_type(dev, 0);
}

int rig_irq_open(struct rig_irq *irq, const char *slot, unsigned vectors)
{
    (void)slot;
    (void)vectors;
    memset(irq, 0, sizeof(*irq));
    snprintf(irq->error, sizeof(irq->error),
             "userspace oracle runner has no kernel VFIO");
    return RIG_IRQ_UNAVAILABLE;
}

int rig_irq_close(struct rig_irq *irq)
{
    (void)irq;
    return 0;
}

int rig_irq_read(struct rig_irq *irq, unsigned vec, uint64_t *cnt)
{
    (void)irq;
    (void)vec;
    if (cnt)
        *cnt = 0;
    return -1;
}

# SPDX-License-Identifier: Apache-2.0
"""Physical resources from platform devices and device tree properties."""

import ctypes
import errno
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class Resource(ctypes.Structure):
    _fields_ = [("base", ctypes.c_uint64), ("size", ctypes.c_uint64)]


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class PlatformTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        library = Path(cls.build.name) / "platform.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "include"), "-o", str(library),
                        str(ROOT / "lib/rig/platform.c")],
                       check=True, capture_output=True, text=True)
        cls.library = ctypes.CDLL(str(library), use_errno=True)
        for name in ("rig_platform_resource", "rig_dt_resource"):
            function = getattr(cls.library, name)
            function.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(Resource)]
            function.restype = ctypes.c_int
        cls.library.rig_dt_compatible.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        cls.library.rig_dt_compatible.restype = ctypes.c_int
        cls.library.rig_memory_hole.argtypes = [ctypes.c_char_p, ctypes.POINTER(Resource)]
        cls.library.rig_memory_hole.restype = ctypes.c_int

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    @staticmethod
    def cells(path, *values):
        path.write_bytes(struct.pack(f">{len(values)}I", *values))

    def resource(self, name, first, second):
        result = Resource()
        status = getattr(self.library, name)(os.fsencode(first), os.fsencode(second),
                                             ctypes.byref(result))
        return status, result

    def hole(self, text):
        iomem = self.root / "iomem"
        iomem.write_text(text)
        result = Resource()
        status = self.library.rig_memory_hole(os.fsencode(iomem), ctypes.byref(result))
        return status, result.base, result.size

    def test_memory_hole_skips_reserved_ranges_and_bus_windows(self):
        # QEMU with SeaBIOS keeps backed reserved memory above System RAM.
        status, base, size = self.hole(
            "00001000-0009fbff : System RAM\n"
            "00100000-1ffd9fff : System RAM\n"
            "  01000000-01ce22f7 : Kernel code\n"
            "1ffda000-1fffffff : Reserved\n"
            "20000000-febfffff : PCI Bus 0000:00\n"
            "  fd000000-fdffffff : 0000:00:02.0\n"
            "fec00000-fec003ff : IOAPIC 0\n")
        self.assertEqual((status, base, size), (0, 0x20000000, 0xdd000000))
        status, base, size = self.hole(
            "00100000-1fffffff : System RAM\n"
            "c0000000-e7ffffff : PCI Bus 0000:00\n"
            "  c0000000-c007ffff : 0000:00:02.0\n")
        self.assertEqual((status, base, size), (0, 0x20000000, 0xa0000000))
        status, base, size = self.hole(
            "20001000-20001fff : Reserved\n"
            "00100000-1fffffff : System RAM\n"
            "20000000-20000fff : ACPI Tables\n")
        self.assertEqual((status, base, size), (0, 0x20002000, 2**64 - 0x20002000))

    def test_memory_hole_rejects_hidden_malformed_and_absent_ranges(self):
        cases = (
            ("00000000-00000000 : System RAM\n", errno.EACCES),
            ("00100000-1fffffff System RAM\n", errno.EINVAL),
            ("1fffffff-00100000 : System RAM\n", errno.EINVAL),
            ("00100000-1fffffff : Reserved\n", errno.ENODEV),
            ("00100000-1fffffff : System RAM\n"
             "20000000-ffffffffffffffff : Reserved\n", errno.ENODEV),
        )
        for text, error in cases:
            with self.subTest(text=text):
                self.assertEqual(self.hole(text)[0], -1)
                self.assertEqual(ctypes.get_errno(), error)
        missing = self.root / "missing"
        self.assertEqual(self.library.rig_memory_hole(os.fsencode(missing),
                                                      ctypes.byref(Resource())), -1)
        self.assertEqual(ctypes.get_errno(), errno.ENOENT)

    def test_platform_memory_filter_and_exact_iomem_fallback(self):
        device = self.root / "device"
        device.mkdir()
        resource = device / "resource"
        resource.write_text("1000 10ff 100\n2000 2fff 200\n")
        status, found = self.resource("rig_platform_resource", device, self.root / "iomem")
        self.assertEqual((status, found.base, found.size), (0, 0x2000, 0x1000))
        resource.unlink()
        iomem = self.root / "iomem"
        iomem.write_text("1000-1fff : device-other\n3000-3fff : device\n")
        status, found = self.resource("rig_platform_resource", device, iomem)
        self.assertEqual((status, found.base, found.size), (0, 0x3000, 0x1000))
        resource.write_text("malformed\n")
        self.assertEqual(self.resource("rig_platform_resource", device, iomem)[0], -1)
        self.assertEqual(ctypes.get_errno(), errno.EINVAL)

    def test_device_tree_cells_compatibility_and_nested_translation(self):
        self.cells(self.root / "#address-cells", 2)
        self.cells(self.root / "#size-cells", 1)
        node = self.root / "device"
        node.mkdir()
        self.cells(node / "reg", 1, 0x2000, 0x1000)
        (node / "compatible").write_bytes(b"vendor,device\0virtio,mmio\0")
        status, found = self.resource("rig_dt_resource", self.root, node)
        self.assertEqual((status, found.base, found.size), (0, 0x100002000, 0x1000))
        compatible = self.library.rig_dt_compatible
        self.assertEqual(compatible(os.fsencode(node), b"virtio,mmio"), 1)
        self.assertEqual(compatible(os.fsencode(node), b"virtio"), 0)
        bus = self.root / "bus"
        bus.mkdir()
        self.cells(bus / "#address-cells", 1)
        self.cells(bus / "#size-cells", 1)
        self.cells(bus / "ranges", 0x1000, 2, 0, 0x10000)
        child = bus / "child"
        child.mkdir()
        self.cells(child / "reg", 0x3000, 0x1000)
        status, found = self.resource("rig_dt_resource", self.root, child)
        self.assertEqual((status, found.base, found.size), (0, 0x200002000, 0x1000))
        self.cells(child / "reg", 0x10fff, 2)
        self.assertEqual(self.resource("rig_dt_resource", self.root, child)[0], -1)
        self.assertEqual(ctypes.get_errno(), errno.ENODEV)

    def test_bad_widths_truncated_properties_and_overflow_are_errors(self):
        self.cells(self.root / "#address-cells", 2)
        self.cells(self.root / "#size-cells", 2)
        node = self.root / "device"
        node.mkdir()
        self.cells(node / "reg", 0xffffffff, 0xfffffff0, 0, 32)
        self.assertEqual(self.resource("rig_dt_resource", self.root, node)[0], -1)
        self.assertEqual(ctypes.get_errno(), errno.EINVAL)
        (node / "reg").write_bytes(b"\0\0\0")
        self.assertEqual(self.resource("rig_dt_resource", self.root, node)[0], -1)
        self.assertEqual(ctypes.get_errno(), errno.EINVAL)
        self.cells(self.root / "#address-cells", 3)
        self.assertEqual(self.resource("rig_dt_resource", self.root, node)[0], -1)
        self.assertEqual(ctypes.get_errno(), errno.EOPNOTSUPP)
        (node / "compatible").write_bytes(b"unterminated")
        self.assertEqual(self.library.rig_dt_compatible(os.fsencode(node), b"virtio,mmio"), -1)
        self.assertEqual(ctypes.get_errno(), errno.EINVAL)

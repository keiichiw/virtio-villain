# SPDX-License-Identifier: Apache-2.0
"""PV0001 sidecar. Follows the VMM events and presses the power button for each panic event."""

import json
from pathlib import Path
import socket
import time

from rig.lifecycle import ch_command, qmp

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",)}
EVENTS = "events"
TIMEOUT = 12.0


def launch(command, backend, workspace):
    path = Path(workspace) / EVENTS
    if backend == "ch":
        return command + ["--event-monitor", f"path={path}"]
    return command + ["-device", "pvpanic-pci", "-qmp", f"unix:{path},server=on,wait=off"]


class CloudHypervisorEvents:
    def __init__(self, path):
        self.path = path

    def count(self):
        return self.path.read_text().count('"crash_loaded"') if self.path.exists() else 0

    def close(self):
        pass


class QemuEvents:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.socket.connect(str(path))
        self.socket.sendall(b'{"execute":"qmp_capabilities"}\n')
        self.socket.settimeout(0.1)
        self.data = b""
        self.seen = 0

    def count(self):
        try:
            self.data += self.socket.recv(65536)
        except TimeoutError:
            pass
        *lines, self.data = self.data.split(b"\n")
        self.seen += sum(json.loads(line).get("event") == "GUEST_CRASHLOADED"
                         for line in lines if line.strip())
        return self.seen

    def close(self):
        self.socket.close()


def run(ctx):
    path = Path(ctx.tmpdir) / EVENTS
    cloud_hypervisor = ctx.backend.name == "ch"
    events = None
    try:
        for request in ("expect-crash-loaded", "expect-masked"):
            if not ctx.wait_text(f"machine-host {request}", timeout=60.0):
                return
            if events is None:
                events = CloudHypervisorEvents(path) if cloud_hypervisor else QemuEvents(path)
            before = events.count()
            deadline = time.monotonic() + TIMEOUT
            while events.count() == before:
                if time.monotonic() > deadline or ctx.stop.is_set():
                    ctx.log(f"no event after {request}")
                    break
                time.sleep(0.05)
            else:
                ctx.log(f"event seen after {request}")
                if cloud_hypervisor:
                    ch_command(ctx, "power-button")
                else:
                    qmp(ctx, "system_powerdown")
    finally:
        if events is not None:
            events.close()

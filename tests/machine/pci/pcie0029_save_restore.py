# SPDX-License-Identifier: Apache-2.0
"""PCIE0029 sidecar. Saves the VM, restores it and then presses the power button."""

from pathlib import Path
import subprocess
import time

from rig.lifecycle import ch_command, load, qmp, save

SUPPORTED_BACKENDS = ("ch", "qemu")
REQUIRED_TOOLS = {"ch": ("ch-remote",), "qemu": ("qemu-img",)}
STATE = "vmstate.qcow2"


def launch(command, backend, workspace):
    if backend != "qemu":
        return command
    path = Path(workspace) / STATE
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", str(path), "1G"], check=True)
    return command + ["-blockdev", f"driver=qcow2,node-name=vmstate,file.driver=file,"
                                   f"file.filename={path}"]


def wait_job(ctx, job, timeout=60.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        jobs = {entry["id"]: entry for entry in qmp(ctx, "query-jobs")["return"]}
        entry = jobs.get(job)
        if entry and entry["status"] == "concluded":
            qmp(ctx, "job-dismiss", {"id": job})
            if "error" in entry:
                raise RuntimeError(f"QEMU job {job} failed: {entry['error']}")
            return
        time.sleep(0.1)
    raise TimeoutError(f"QEMU job {job} did not conclude")


def snapshot(ctx, command, job):
    qmp(ctx, command, {"job-id": job, "tag": "machine", "vmstate": "vmstate",
                       "devices": ["vmstate"]})
    wait_job(ctx, job)


def run(ctx):
    if not ctx.wait_text("machine-host save-restore", timeout=60.0):
        return
    if ctx.backend.name == "ch":
        load(ctx, save(ctx, "machine", None), lambda: None)
        ch_command(ctx, "power-button")
    else:
        snapshot(ctx, "snapshot-save", "save")
        qmp(ctx, "stop")
        try:
            snapshot(ctx, "snapshot-load", "load")
        finally:
            qmp(ctx, "cont")
        qmp(ctx, "system_powerdown")
    ctx.log("VM saved, restored and signalled")

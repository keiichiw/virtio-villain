# SPDX-License-Identifier: Apache-2.0
"""PV0002 sidecar. Adds pvmemcontrol when the Cloud Hypervisor build has that feature."""

import subprocess

SUPPORTED_BACKENDS = ("ch",)


def launch(command, backend, workspace):
    usage = subprocess.run([command[0], "--help"], capture_output=True, text=True, check=True)
    if "--pvmemcontrol" not in usage.stdout:
        return command
    return command + ["--pvmemcontrol"]

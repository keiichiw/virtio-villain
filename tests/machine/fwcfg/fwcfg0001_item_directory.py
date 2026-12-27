# SPDX-License-Identifier: Apache-2.0
"""FWCFG0001 sidecar. Adds a fw_cfg item, which also creates the device on Cloud Hypervisor."""

from machine import fwcfg

SUPPORTED_BACKENDS = fwcfg.BACKENDS


def launch(command, backend, workspace):
    return fwcfg.launch(command, backend)

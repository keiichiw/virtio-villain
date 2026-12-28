# SPDX-License-Identifier: Apache-2.0
"""LEGACY0001 sidecar. Leaves counter 0 of the 8254 to the test."""

from machine import legacy


def kernel_parameters(backend):
    return legacy.COUNTER0

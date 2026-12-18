# SPDX-License-Identifier: Apache-2.0
"""Build the machine appliance and its kernel."""

import sys

from rig.build import main
from .suite import ROOT, build


if __name__ == "__main__":
    main(build(ROOT), sys.argv[1:] or ["initramfs"])

# SPDX-License-Identifier: Apache-2.0
"""Build the TLFS appliances and optional nested KVM kernel."""

import sys

from rig.build import main
from .suite import ROOT, build


if __name__ == "__main__":
    if sys.argv[1:]:
        main(build(ROOT, "kvm"))
    else:
        for provider in ("kvm", "mshv"):
            main(build(ROOT, provider), ["initramfs"])

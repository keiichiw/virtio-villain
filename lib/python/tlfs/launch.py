# SPDX-License-Identifier: Apache-2.0
"""Keep the OpenVMM console input open in the supervised process group."""

import subprocess
import sys

if __name__ == "__main__":
    sys.path.insert(0, sys.argv[1])
    from rig.process import spawn
    with spawn(sys.argv[2:], stdin=subprocess.PIPE, start_new_session=False) as (proc, _):
        sys.exit(proc.wait())

# SPDX-License-Identifier: Apache-2.0
"""Kernel parameters for tests that program counter 0 of the 8254."""

# An HPET in legacy replacement mode takes interrupt input 0 away from the
# 8254. An idle CPU may use the 8254 as its wakeup timer, and a test that
# reprograms it then loses the wakeup.
COUNTER0 = "hpet=disable idle=poll"

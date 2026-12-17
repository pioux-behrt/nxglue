#!/usr/bin/env python3
"""tools/oracle_trace.trace_ok with the numbers logged by the canary selftest (11-19). SPDX-License-Identifier: MIT"""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from oracle_trace import trace_ok

noise = (2, 1154, 0)
cases = [
    ("A vs A, logged (3 div, 1152 eq, d0)", (3, 1152, 0), noise, True),
    ("identical", (2, 1154, 0), noise, True),
    ("noise 0..1182 equal range", (2, 929, 0), (2, 1182, 0), True),
    ("canary broken arm (0 div, 87 eq, tdelta 6)", (0, 87, 6), noise, False),
    ("many diverging threads (23)", (23, 1000, 0), noise, False),
    ("events collapse", (2, 500, 0), noise, False),
    ("thread count moved", (2, 1150, 3), noise, False),
    ("no control, clean", (0, 1000, 0), None, True),
    ("no control, 1 diverging", (1, 1000, 0), None, False),
]
bad = 0
for name, dB, d2, want in cases:
    ok, why = trace_ok(dB, d2, 200)
    if ok != want:
        bad += 1
        print(f"FAIL {name}: got {ok} ({why}) want {want}")
print("test_oracle_trace:", "FAIL" if bad else "ok")
sys.exit(1 if bad else 0)

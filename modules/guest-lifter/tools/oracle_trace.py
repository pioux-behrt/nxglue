"""Verdict rule for the per-thread deterministic trace compare (tools/oracle module, rt trace). SPDX-License-Identifier: MIT

B (changed generator) is compared with the A~A2 control (same generator run twice, the run-to-run timing noise):
  diverging threads   dB <= nA + max(2, nA)         (thread start order and time/wait SVC interleavings race)
  equal events        eB >= max(min_events, 0.75 * eA)   (a lost call class collapses this)
  thread count delta  tB <= tA + 1
Without a control run B must not diverge at all."""


def trace_ok(dB, d2, min_events):
    """dB, d2 = (diverging threads, equal events, thread count delta[, first]); d2 None = no control run.
    Returns (ok, reason)."""
    if dB[1] < min_events:
        return False, f"fewer than {min_events} equal events"
    if d2 is None:
        return dB[0] == 0, "" if dB[0] == 0 else "diverging threads without a noise run"
    if dB[0] > d2[0] + max(2, d2[0]):
        return False, f"{dB[0]} diverging threads vs noise {d2[0]}"
    if dB[1] < 0.75 * d2[1]:
        return False, f"{dB[1]} equal events vs noise {d2[1]}"
    if dB[2] > d2[2] + 1:
        return False, f"thread count delta {dB[2]} vs noise {d2[2]}"
    return True, ""

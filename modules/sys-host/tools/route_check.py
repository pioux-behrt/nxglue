#!/usr/bin/env python3
# tools/route_check.py: did a game run arrive in gameplay? Reads one run log and a route of the port's test manifest
# (test/nxtest.ini, section [route.<name>]: how, arrive, arrive_by) or the same values given as options. Standard library
# only (python 3.9+). First slice of the test harness's route check; the arrival line comes from syshost_warp.h.
#   route_check.py -m <port tree>/test/nxtest.ini -r play <log>
#   route_check.py --arrive 'log:^\[route\] arrived play ' --by 3000 <log>
# One line out, exit code as the harness status words: ARRIVED [0], NO-ROUTE [0] (how = todo), FAIL-ROUTE [10],
# usage / unsupported signal [2]. Signals here: log:<regex> (the matched line's frame= / "at frame N" is the arrival
# frame). hash: and draws: belong to the harness (they need shots and the [vk] lines) and give rc 2 here.
# SPDX-License-Identifier: MIT
import argparse
import configparser
import re
import sys

FRAME_RES = (re.compile(r"\bframe=(\d+)"), re.compile(r"\bat frame (\d+)"))


def out(status, rc, **kv):
    print(status + "".join(" %s=%s" % (k, v) for k, v in kv.items()))
    return rc


def main(argv):
    ap = argparse.ArgumentParser(description="arrival check of one run log")
    ap.add_argument("-m", "--manifest")
    ap.add_argument("-r", "--route", default="play")
    ap.add_argument("--arrive")
    ap.add_argument("--by", type=int)
    ap.add_argument("log")
    a = ap.parse_args(argv)
    how, arrive, by = None, a.arrive, a.by
    if a.manifest:
        cp = configparser.ConfigParser(interpolation=None, inline_comment_prefixes=(";",))
        if not cp.read(a.manifest):
            return out("USAGE", 2, reason="manifest-not-read:" + a.manifest)
        sec = "route." + a.route
        if not cp.has_section(sec):
            return out("NO-ROUTE", 0, route=a.route, reason="no-[%s]-section" % sec)
        how = cp.get(sec, "how", fallback="").strip()
        if how == "todo":
            return out("NO-ROUTE", 0, route=a.route, reason="how=todo", blocked=repr(cp.get(sec, "blocked", fallback="")))
        arrive = arrive or cp.get(sec, "arrive", fallback=None)
        if by is None and cp.has_option(sec, "arrive_by"):
            by = int(cp.get(sec, "arrive_by"))
    if not arrive:
        return out("USAGE", 2, reason="no-arrive-signal")
    kind, _, spec = arrive.strip().partition(":")
    if kind != "log":
        return out("USAGE", 2, route=a.route, reason="signal-%s-not-checked-here" % kind)
    rx = re.compile(spec)
    failed = None
    try:
        f = open(a.log, "r", errors="replace")
    except OSError as e:
        return out("FAIL-ROUTE", 10, route=a.route, reason="log-not-read:%s" % e.strerror.replace(" ", "-"))
    with f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if failed is None and line.startswith("[route] failed"):
                failed = line
            if not rx.search(line):
                continue
            frame = None
            for fr in FRAME_RES:
                m = fr.search(line)
                if m:
                    frame = int(m.group(1))
                    break
            if by is not None and frame is None:
                return out("FAIL-ROUTE", 10, route=a.route, reason="matched-line-has-no-frame", line=n)
            if by is not None and frame > by:
                return out("FAIL-ROUTE", 10, route=a.route, reason="late", frame=frame, arrive_by=by, line=n)
            return out("ARRIVED", 0, route=a.route, frame=frame if frame is not None else "?", signal="log", line=n,
                       text=repr(line[:160]))
    reason = "no-arrival-line" + ("; " + failed if failed else "")
    return out("FAIL-ROUTE", 10, route=a.route, reason=repr(reason), arrive_by=by if by is not None else "-")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

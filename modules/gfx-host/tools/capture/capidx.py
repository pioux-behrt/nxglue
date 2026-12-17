#!/usr/bin/env python3
"""The capture index (docs/CAPTURE.md "Index"): which captures exist, which a change touches, and the last commit
each replayed green on.

Captures hold game data, so they and this index's records live outside the repository: a capture folder (default
$GFXHOST_CAPTURES, else ./captures) holds <id>.nvcap files, their <id>.manifest.tsv sidecars (written by the capture)
and validated.tsv (written by `record`). The repository has only this tool and tools/capture/subsystems.tsv.

  capidx.py list [--dir D]                 the captures: id, game, frames, mode, subsystems, last green commit
  capidx.py impact <git range | -- files...> [--dir D] [--all]
                                           the captures a change touches (changed paths -> subsystems.tsv ->
                                           manifests' subsystems); exit 0, prints one capture id per line (--all:
                                           also why). E.g. `capidx.py impact origin/b2-impl..HEAD`
  capidx.py record <result file> [--device NAME] [--dir D]
                                           append a replay result (gfxhost_replay --result FILE) to validated.tsv
  capidx.py green [--dir D] [--device NAME]
                                           the last green commit per capture (and device)
SPDX-License-Identifier: MIT
"""
import argparse
import datetime
import fnmatch
import os
import socket
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
VALIDATED_COLS = ["capture", "result", "mode", "commit", "capture_commit", "date", "device", "game"]


def capture_dir(a):
    return os.path.expanduser(a.dir or os.environ.get("GFXHOST_CAPTURES") or "./captures")


def read_kv(path):
    """key<TAB>value lines; repeated keys (proc, digest) collect into lists."""
    kv, multi = {}, {}
    with open(path) as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#") or "\t" not in line:
                continue
            k, v = line.split("\t", 1)
            if k in ("proc", "digest"):
                multi.setdefault(k, []).append(v)
            else:
                kv[k] = v
    kv.update(multi)
    return kv


def manifests(d):
    out = []
    if not os.path.isdir(d):
        return out
    for n in sorted(os.listdir(d)):
        if n.endswith(".manifest.tsv"):
            m = read_kv(os.path.join(d, n))
            m.setdefault("capture", n[: -len(".manifest.tsv")])
            m["subsystem_set"] = set(filter(None, m.get("subsystems", "").split(",")))
            out.append(m)
    return out


def validated(d):
    p = os.path.join(d, "validated.tsv")
    rows = []
    if os.path.exists(p):
        with open(p) as f:
            for line in f:
                if line.startswith("#") or not line.strip():
                    continue
                rows.append(dict(zip(VALIDATED_COLS, line.rstrip("\n").split("\t"))))
    return rows


def last_green(rows, device=None):
    g = {}
    for r in rows:  # (in file order: the last one wins)
        if r.get("result") == "pass" and (device is None or r.get("device") == device):
            g[(r["capture"], r.get("device", ""))] = r
    return g


def subsystem_rules():
    rules = []
    with open(os.path.join(HERE, "subsystems.tsv")) as f:
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            glob, subs = line.split("\t", 1)
            rules.append((glob, subs.strip()))
    return rules


def path_subsystems(path, rules):
    """'*' (every capture), a set of names, or an empty set (no capture)."""
    for glob, subs in rules:
        if fnmatch.fnmatch(path, glob):
            return "*" if subs == "*" else set() if subs == "-" else set(subs.split(","))
    return "*" if path.split("/", 1)[0] in ("src", "include", "compat", "third_party") else set()


def cmd_list(a):
    d = capture_dir(a)
    green = last_green(validated(d))
    ms = manifests(d)
    if not ms:
        print(f"(no captures in {d})")
    for m in ms:
        g = [r for (c, _), r in green.items() if c == m["capture"]]
        gs = ", ".join(f"{r['commit']}@{r.get('device', '?')}" for r in g) or "never"
        print(f"{m['capture']}\t{m.get('game', '?')}\tframes {m.get('frames', '?')}\t{m.get('mode', '?')}\t"
              f"{m.get('subsystems', '')}\tgreen: {gs}")
    return 0


def cmd_impact(a):
    if a.files:
        paths = a.files
    else:
        r = subprocess.run(["git", "-C", REPO, "diff", "--name-only", a.range], capture_output=True, text=True)
        if r.returncode:
            sys.stderr.write(r.stderr)
            return 2
        paths = [p for p in r.stdout.splitlines() if p]
    rules = subsystem_rules()
    every, subs, why = False, set(), {}
    for p in paths:
        s = path_subsystems(p, rules)
        if s == "*":
            every = True
            why.setdefault("*", []).append(p)
        else:
            for x in s:
                subs.add(x)
                why.setdefault(x, []).append(p)
    for m in manifests(capture_dir(a)):
        hit = sorted(m["subsystem_set"] & subs)
        if every or hit:
            if a.all:
                reason = "every capture: " + ", ".join(why["*"]) if every else \
                    "; ".join(f"{h}: {', '.join(why[h])}" for h in hit)
                print(f"{m['capture']}\t{reason}")
            else:
                print(m["capture"])
    return 0


def cmd_record(a):
    d = capture_dir(a)
    r = read_kv(a.result)
    row = {
        "capture": r.get("capture", "?"), "result": r.get("result", "?"), "mode": r.get("mode", "?"),
        "commit": r.get("commit", "?"), "capture_commit": r.get("capture_commit", "?"),
        "date": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
        "device": a.device or f"{socket.gethostname()}:{os.path.basename(os.environ.get('VK_ICD_FILENAMES', 'default'))}",
        "game": r.get("game", "?"),
    }
    p = os.path.join(d, "validated.tsv")
    new = not os.path.exists(p)
    os.makedirs(d, exist_ok=True)
    with open(p, "a") as f:
        if new:
            f.write("# " + "\t".join(VALIDATED_COLS) + "\n")
        f.write("\t".join(row[c] for c in VALIDATED_COLS) + "\n")
    print(f"{row['capture']}: {row['result']} at {row['commit']} on {row['device']}")
    return 0


def cmd_green(a):
    g = last_green(validated(capture_dir(a)), a.device)
    for (c, dev), r in sorted(g.items()):
        print(f"{c}\t{dev}\t{r['commit']}\t{r['date']}\t{r['mode']}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("list"); p.add_argument("--dir"); p.set_defaults(fn=cmd_list)
    p = sp.add_parser("impact"); p.add_argument("range", nargs="?", default="HEAD"); p.add_argument("files", nargs="*")
    p.add_argument("--dir"); p.add_argument("--all", action="store_true"); p.set_defaults(fn=cmd_impact)
    p = sp.add_parser("record"); p.add_argument("result"); p.add_argument("--device"); p.add_argument("--dir")
    p.set_defaults(fn=cmd_record)
    p = sp.add_parser("green"); p.add_argument("--dir"); p.add_argument("--device"); p.set_defaults(fn=cmd_green)
    argv = sys.argv[1:]
    # `impact -- a b c`: explicit files instead of a git range
    if len(argv) >= 2 and argv[0] == "impact" and "--" in argv:
        i = argv.index("--")
        a = ap.parse_args(argv[:i])
        a.files = argv[i + 1:]
    else:
        a = ap.parse_args(argv)
        if a.cmd == "impact":
            a.files = []
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())

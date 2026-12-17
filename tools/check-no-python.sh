#!/bin/sh
# SPDX-License-Identifier: MIT
# tools/check-no-python.sh [--strict|--report] <bundle dir | .tgz/.tar.gz | .zip | .AppImage | .squashfs>...
# Release guard (no Python in the user distribution). Lists every Python artifact in a bundle or a
# package tree; every finding is tagged with its row class:
#   LIFTER   (blocking since gen-cpp P5, 11-25: the Python generator was deleted): .py/.pyc/.pyd/__pycache__/.pth/site-packages, a Python
#            interpreter or library, PyInstaller output (PYZ, base_library.zip, pyi_rth*, a *gen dir with _internal,
#            the CArchive cookie in an ELF/PE), capstone/lz4 wheels, pyembed, the Python/Capstone/lz4 licence files
#   LAUNCHER (new, never allowed): a shell launcher whose text runs python / python3
#   GENERATOR (never allowed since gen-cpp P3, 11-21: every port's generator is the C++ glgen): a LIFTER finding that is
#            a frozen generator (PyInstaller rows: PYZ, pyi_rth*, _internal, the CArchive cookie) or anything Python
#            under a glgen/ folder (the builder's glgen/, the SDK bundle's tools/glgen/)
# Mode: STRICT (default since gen-cpp P5, 11-25): any finding fails. --report (or NXGLUE_NOPY_STRICT=0): prints the list,
# exits 1 on LAUNCHER or GENERATOR findings only (the other rows are listed, not blocking; for surveys of old bundles). Self-test: tools/check_no_python_selftest.sh. Wired into: tools/check.sh (a tree, report), the SDK
# bundle check (S1 mksdk.sh verify step), the release/package exits (see proposals/nxglue/20261121-check-no-python.md).
STRICT_DEFAULT=1
strict=${NXGLUE_NOPY_STRICT:-$STRICT_DEFAULT}
case ${1:-} in --strict) strict=1; shift;; --report) strict=0; shift;; esac
[ $# -ge 1 ] || { echo "usage: $0 [--strict|--report] <dir|tgz|zip|AppImage|squashfs>..." >&2; exit 2; }
rc=0
T=
cleanup() { [ -n "$T" ] && rm -rf "$T"; }
trap cleanup EXIT INT TERM
for target in "$@"; do
  root=$target
  if [ ! -d "$target" ]; then
    [ -f "$target" ] || { echo "check-no-python: $target: not found" >&2; exit 2; }
    T=$(mktemp -d "${NXGLUE_TMP:-${TMPDIR:-/tmp}}/nopy.XXXXXX") || exit 2
    case $target in
      *.tgz|*.tar.gz) tar -xzf "$target" -C "$T" ;;
      *.zip) unzip -q "$target" -d "$T" ;;
      *.AppImage|*.squashfs) unsquashfs -q -f -d "$T/x" "$target" >/dev/null 2>&1 || \
                              { (cd "$T" && "$(readlink -f "$target")" --appimage-extract >/dev/null 2>&1) && mv "$T/squashfs-root" "$T/x"; } ;;
      *) echo "check-no-python: $target: unknown archive type" >&2; exit 2 ;;
    esac
    root=$T
  fi
  out=$(mktemp "${TMPDIR:-/tmp}/nopyout.XXXXXX")
  add() { printf "%s\t%s\t%s\n" "$1" "$2" "$3" >> "$out"; }   # class, rule, path (relative)
  rel() { sed "s|^$root/\{0,1\}||"; }
  # names
  find "$root" \( -name "*.py" -o -name "*.pyc" -o -name "*.pyo" -o -name "*.pyd" -o -name "*.pth" -o -name __pycache__ \
      -o -name site-packages -o -name pip-freeze.txt \) 2>/dev/null | rel | while read -r f; do add LIFTER python-file "$f"; done
  find "$root" \( -iname "python" -o -iname "python3*" -o -iname "python*.exe" -o -iname "python3*.dll" -o -iname "libpython3*" \
      -o -iname "python3*.zip" -o -name lib-dynload -o -name "_ctypes*" \) 2>/dev/null | rel | while read -r f; do add LIFTER interpreter "$f"; done
  find "$root" \( -name PYZ -o -name "PYZ-*" -o -name base_library.zip -o -name "pyiboot*" -o -name "pyi_rth*" \) 2>/dev/null \
      | rel | while read -r f; do add LIFTER pyinstaller "$f"; done
  find "$root" -type d -name _internal 2>/dev/null | rel | while read -r f; do add LIFTER pyinstaller "$f (frozen generator dir)"; done
  find "$root" \( -name capstone -o -name lz4 -o -name "_lz4*" -o -name "pyembed*" -o -name Python-PSF.txt -o -name Capstone-BSD.txt \
      -o -name python-lz4-BSD.txt \) 2>/dev/null | rel | while read -r f; do add LIFTER wheel-or-licence "$f"; done
  # the CArchive cookie (MEI + 014 013 012 013 016) in any ELF or PE: one PCRE over NUL-split records (a plain grep
  # pattern with that 012 is two patterns, and "\013\016" alone matched ordinary binaries: glgen, zig)
  find "$root" -type f 2>/dev/null | while read -r f; do
    case $(head -c 4 "$f" 2>/dev/null | od -An -c | tr -d " ") in
      177ELF|MZ*) LC_ALL=C grep -qazP "MEI\x0c\x0b\x0a\x0b\x0e" "$f" 2>/dev/null && echo "$f" ;;
    esac
  done | rel | while read -r f; do add LIFTER pyinstaller "$f (CArchive cookie)"; done
  # shell text that runs python (launchers, portenv, scripts)
  find "$root" -type f \( -name "*.sh" -o -name "*.bash" -o -name AppRun -o -name "*.desktop" \) 2>/dev/null | while read -r f; do
    grep -nE "(^|[^A-Za-z0-9_./-])(exec[[:space:]]+)?python[0-9.]*([[:space:]]|$)" "$f" 2>/dev/null | grep -vE "^[0-9]+:[[:space:]]*#" | head -3 \
      | while IFS= read -r l; do printf "%s:%s\n" "$f" "$l"; done
  done | rel | while IFS= read -r l; do add LAUNCHER launcher-python "$l"; done
  awk -F"\t" 'BEGIN { OFS = "\t" } $1 == "LIFTER" && ($2 == "pyinstaller" || $3 ~ /(^|\/)glgen\//) { $1 = "GENERATOR" } { print }' \
      "$out" > "$out.g" && mv "$out.g" "$out"
  nl=$(grep -c "^LAUNCHER" "$out"); ng=$(grep -c "^GENERATOR" "$out"); nk=$(grep -c "^LIFTER" "$out")
  echo "check-no-python: $target"
  if [ -s "$out" ]; then sort -u "$out" | awk -F"\t" "{printf \"  %-8s %-18s %s\\n\", \$1, \$2, \$3}" | head -${NXGLUE_NOPY_MAX:-60}
    [ "$(sort -u "$out" | wc -l)" -gt "${NXGLUE_NOPY_MAX:-60}" ] && echo "  ... (NXGLUE_NOPY_MAX to see more)"; fi
  echo "  summary: LAUNCHER $nl (never allowed), GENERATOR $ng (never allowed since gen-cpp P3), LIFTER $nk (blocking since gen-cpp P5)"
  rm -f "$out"
  if [ "$strict" = 1 ]; then
    [ $((nl + ng + nk)) -eq 0 ] && echo "  PASS (strict)" || { echo "  FAIL (strict)"; rc=1; }
  else
    if [ "$nl" -ne 0 ]; then echo "  FAIL (a launcher runs python)"; rc=1
    elif [ "$ng" -ne 0 ]; then echo "  FAIL (a Python game code generator: glgen is the C++ one since gen-cpp P3)"; rc=1
    elif [ "$nk" -ne 0 ]; then echo "  REPORT: $nk lifter finding(s) listed (--report: not blocking)"
    else echo "  PASS"; fi
  fi
  [ -n "$T" ] && { rm -rf "$T"; T=; }
done
exit $rc

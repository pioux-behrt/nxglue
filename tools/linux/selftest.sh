#!/bin/bash
# tools/linux/selftest.sh: package.sh offline (make test-linux-package). A tiny executable + shipped files packed as the
# x86_64 tarball + AppImage (a stand-in appimagetool checks the AppDir: the same tree, AppRun, .desktop, icon) and the
# aarch64 ports-folder tarball; the refusals (player data staged, a bad name). No network, no Python.
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/linux-package-selftest.XXXXXX")
trap 'rm -rf "$W"' EXIT
fail() { echo "FAIL linux-package: $*"; exit 1; }
n=0
ok() { n=$((n + 1)); echo "PASS linux-package: $*"; }

printf '#!/bin/sh\necho game\n' > "$W/mygame" && chmod 755 "$W/mygame"
mkdir -p "$W/files/glgen" "$W/files/licenses"
echo x > "$W/files/glgen/glgen" && echo x > "$W/files/licenses/README.txt" && echo png > "$W/files/icon.png"
printf '#!/bin/bash\necho launcher\n' > "$W/Mygame.sh"
# the stand-in appimagetool: <flags> <AppDir> <out>; checks the AppDir and writes a file
cat > "$W/appimagetool" <<'EOF'
#!/bin/bash
set -e
while [ "${1#--}" != "$1" ]; do [ "$1" = --runtime-file ] && { [ -f "$2" ] || exit 9; shift; }; shift; done
A=$1 O=$2
[ -x "$A/AppRun" ] && [ -x "$A/mygame" ] && [ -f "$A/mygame.desktop" ] && [ -L "$A/.DirIcon" ] && [ -f "$A/glgen/glgen" ] || exit 8
grep -q '"$HERE/mygame"' "$A/AppRun" || exit 7
(cd "$A" && find . | sort) > "$O"
EOF
chmod 755 "$W/appimagetool" && echo rt > "$W/runtime"

O=$W/out
"$HERE/package.sh" --name mygame --exe "$W/mygame" --version 1.2.3 --arch x86_64 --files "$W/files" --out "$O" \
    --appimagetool "$W/appimagetool" --runtime "$W/runtime" > "$W/log" 2>&1 || { cat "$W/log"; fail "x86_64 package rc"; }
T=$O/mygame-1.2.3-linux-x86_64.tar.gz
[ -f "$T" ] || fail "no x86_64 tarball"
tar -tzf "$T" | sort > "$W/tar.txt"
grep -qx 'mygame/mygame' "$W/tar.txt" && grep -qx 'mygame/glgen/glgen' "$W/tar.txt" && grep -qx 'mygame/icon.png' "$W/tar.txt" \
    || fail "tarball tree: $(tr '\n' ' ' < "$W/tar.txt")"
! grep -q 'AppRun\|\.desktop' "$W/tar.txt" || fail "the tarball carries the AppImage's entry files"
ok "x86_64 tarball = the tree (executable + shipped files)"
AI=$O/mygame-1.2.3-linux-x86_64.AppImage
[ -s "$AI" ] || fail "no AppImage"
# the AppImage is the same tree + AppRun, .desktop, the icon
sed 's|^\./||' "$AI" | grep -v '^\.$' | grep -vE '^(AppRun|mygame\.desktop|mygame\.png|\.DirIcon)$' | sed 's|^|mygame/|' | sort > "$W/ai.txt"
sed 's|/$||' "$W/tar.txt" | grep -vx mygame | sort > "$W/tar2.txt"
diff -u "$W/tar2.txt" "$W/ai.txt" > "$W/diff" || { cat "$W/diff"; fail "AppImage tree differs from the tarball's"; }
ok "x86_64 AppImage = the same tree + AppRun, .desktop, icon"
[ ! -e "$O/.stage-mygame-1.2.3-linux-x86_64" ] || fail "stage folder left"

"$HERE/package.sh" --name mygame --exe "$W/mygame" --version 1.2.3 --arch aarch64 --files "$W/files" --launcher "$W/Mygame.sh" \
    --out "$O" > "$W/log" 2>&1 || { cat "$W/log"; fail "aarch64 package rc"; }
T=$O/mygame-1.2.3-linux-aarch64.tar.gz
tar -tzvf "$T" | awk '{print $1, $NF}' > "$W/arm.txt"
grep -q '^-rwxr-xr-x ports/Mygame.sh$' "$W/arm.txt" && grep -q ' ports/mygame/mygame$' "$W/arm.txt" || fail "ports tree: $(tr '\n' ' ' < "$W/arm.txt")"
[ ! -e "$O/mygame-1.2.3-linux-aarch64.AppImage" ] || fail "aarch64 made an AppImage"
ok "aarch64: the ports-folder tarball only (launcher + tree)"

mkdir "$W/files/save"
if "$HERE/package.sh" --name mygame --exe "$W/mygame" --version 1 --files "$W/files" --out "$O" --no-appimage > "$W/log" 2>&1; then
    fail "a staged save/ was packed"
fi
grep -q 'player data' "$W/log" || fail "save/ refusal text: $(cat "$W/log")"
rmdir "$W/files/save"
if "$HERE/package.sh" --name ../x --exe "$W/mygame" --version 1 --out "$O" --no-appimage > "$W/log" 2>&1; then fail "a path as --name"; fi
ok "refusals: player data staged, a path as the name"
echo "linux-package selftest: $n/4 PASS"

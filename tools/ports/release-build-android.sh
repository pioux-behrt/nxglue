#!/bin/bash
# tools/ports/release-build-android.sh <out dir> <version>: the release build of the Android app (windows-android plan 3.10, D17, A9).
# .github/workflows/release.yml runs it on ubuntu-24.04 (zig cross-compiles aarch64-linux-android.30; no emulation, no device); it runs the same
# on a dev box. Output:
#   nxglue-<version>-android-arm64-unsigned.apk   the aligned, UNSIGNED APK (package org.nxglue.app). Signing is the buildbox's job: the release key
#                                                 is generated and kept there and never reaches a repo, CI or an outside service (D17).
#   release-notes-android.md                      the "android-arm64" release-notes fragment (ports on Android, the APK's entries by kind)
# Every entry is deny-scanned before the file is written: no game code or data (*.nso *.nca *.nacp *.npdm *.keys *.nsp icon_*.dat *_game.so,
# generated/ trees), no .a / .o, no key material. CI has no dump: no game library is built (the builder tools ship in the APK as lib*.so and
# build on the player's device). Never runs a smoke, a bench or a device leg (G1-and runs on the buildbox with the signed APK).
# Inputs: DEPS_ANDROID (tools/ci/build-deps.sh --android dir: sysroot-r30, build-tools-37, platform-36, jdk-21, arm64-v8a/java), ANDROID_LIBS (the folder of the
# app's lib*.so for lib/arm64-v8a: libmain.so = the app, libSDL3.so, the builder tools; made by the Android app build).
# Calls tools/android/package.sh (A2) as `package.sh --libs $ANDROID_LIBS --out FILE --unsigned --version-name V --version-code N` (it aligns with zipalign -P 16).
# GAP: winand-a9-app-libs: the Android app build that fills ANDROID_LIBS (A4 / A5: make app APP_OS=android) is not on main; this script takes the folder as input and the series that lands that build wires it here.
# SPDX-License-Identifier: MIT
set -euo pipefail
OUT=${1:?usage: release-build-android.sh <out dir> <version>}; VER=${2:?usage: release-build-android.sh <out dir> <version>}
cd "$(dirname "$0")/../.."
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
: "${DEPS_ANDROID:?release-build-android: DEPS_ANDROID=<dir from tools/ci/build-deps.sh --android>}"
: "${ANDROID_LIBS:?release-build-android: ANDROID_LIBS=<folder of the app lib*.so> (the Android app build)}"
ANDROID_LIBS=$(cd "$ANDROID_LIBS" && pwd)
DEPS_ANDROID=$(cd "$DEPS_ANDROID" && pwd)
say() { echo "release-build-android: $*"; }
die() { echo "release-build-android: $*" >&2; exit 1; }
[ -x tools/android/package.sh ] || die "no tools/android/package.sh (the APK packaging, milestone A2, is not in this tree)"
BT=$DEPS_ANDROID/build-tools-37
for t in zipalign aapt2; do [ -x "$BT/$t" ] || die "no $BT/$t"; done

W=$OUT/work-android; rm -rf "$W"; mkdir -p "$W"
F=$OUT/nxglue-$VER-android-arm64-unsigned.apk
say "package $VER (unsigned, release)"
vn=${VER%%-*}; IFS=. read -r a b c _ <<< "$vn"; vc=$(( ${a:-0} * 10000 + ${b:-0} * 100 + ${c:-0} ))
NXGLUE_ANDROID_DEPS="$DEPS_ANDROID" tools/android/package.sh --libs "$ANDROID_LIBS" --out "$W/app.apk" --unsigned --package org.nxglue.app --version-name "$VER" --version-code "$vc" > "$W/package.log" 2>&1 \
  || { tail -40 "$W/package.log"; die "package.sh failed (log $W/package.log)"; }
[ -s "$W/app.apk" ] || die "package.sh made no APK"
export LD_LIBRARY_PATH="$BT/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# ---- unsigned: no v1 signature files, no signing block (a signed APK here would mean a key reached CI)
zipinfo -1 "$W/app.apk" > "$W/entries.txt"
grep -qiE '^META-INF/.*\.(RSA|DSA|EC|SF)$' "$W/entries.txt" && die "the APK holds a signature file: CI builds unsigned (D17)"
grep -qa 'APK Sig Block 42' "$W/app.apk" && die "the APK holds a signing block: CI builds unsigned (D17)"
# ---- align: 4-byte entries, uncompressed .so on 16 KiB pages (zipalign -P 16), in place
"$BT/zipalign" -f -P 16 4 "$W/app.apk" "$W/aligned.apk" && "$BT/zipalign" -c -P 16 4 "$W/aligned.apk" || die "zipalign failed"
# ---- manifest: the release package id, not the gate flavour; not debuggable
"$BT/aapt2" dump xmltree --file AndroidManifest.xml "$W/aligned.apk" > "$W/manifest.txt" 2> "$W/aapt2.err" || die "aapt2 manifest dump failed: $(head -1 "$W/aapt2.err")"
grep -q 'A: package="org.nxglue.app" ' "$W/manifest.txt" || die "manifest package is not org.nxglue.app"
# (aapt2 prints android:<attr> with the full namespace URI and booleans bare: =true; older dumps =(type 0x12)0xffffffff or ="true")
grep -qE "android:(debuggable|testOnly)(\(0x[0-9a-f]+\))?=(\(type 0x12\)0xffffffff|\"?true\"?)( |\$)" "$W/manifest.txt" && die "manifest is debuggable or testOnly"
# ---- deny scan (every entry name, then the small text entries for key material)
deny='\.(nso|nca|nacp|npdm|keys|nsp|xci|nro|a|o|pdb|map|pk8|jks|keystore|p12|pem|key)$|(^|/)icon_[^/]*\.dat$|_game\.so(\.id)?$|(^|/)generated(/|$)|prod\.keys|title\.keys'
bad=$(grep -iE "$deny" "$W/entries.txt" || true); [ -z "$bad" ] || { echo "$bad" | head -20 >&2; die "deny scan: game-derived, static or key files in the APK"; }
mkdir -p "$W/x"; unzip -qq -o "$W/aligned.apk" -x 'lib/*' 'classes*.dex' '*.png' '*.webp' '*.ttf' '*.otf' '*.ogg' -d "$W/x" 2> /dev/null || true
grep -rIlE 'BEGIN ([A-Z ]+ )?PRIVATE KEY' "$W/x" | grep -q . && die "deny scan: private key text in an APK entry"
say "deny scan: clean ($(wc -l < "$W/entries.txt") entries)"
cp "$W/aligned.apk" "$F"
# ---- release notes fragment: the ports shipped on Android = ship rows whose os column names android (P7); none until then
codes=; hdr=$(grep -v '^#' ports/ship.tsv | head -1)
if printf '%s' "$hdr" | tr '\t' '\n' | grep -qx os; then
  codes=$(awk -F'\t' '!/^#/ { if ($1 == "code") { for (i = 1; i <= NF; i++) if ($i == "os") c = i; next } s = $c; gsub(/ /, "", s); if ($2 == "ship" && c && ("," s ",") ~ /,android,/) printf "%s ", $1 }' ports/ship.tsv)
fi
{ echo "### android-arm64"
  echo; echo "Install: sideload \`nxglue-$VER-android-arm64.apk\` (docs/ANDROID.md). Package \`org.nxglue.app\`, arm64-v8a, Android 11 or newer, Vulkan 1.1."
  echo "The APK is signed on our own machine with the nxglue release key; its certificate SHA-256 is in docs/ANDROID.md."
  echo
  if [ -n "$codes" ]; then bash tools/ports/games-doc.sh --notes $codes
  else echo "Ports on Android in this release: none yet (the app starts, lists games and builds on the device; ports move to Android after their on-device checks)."; fi
  echo; echo "Built from $(git rev-parse HEAD 2>/dev/null || echo unknown)."; } > "$OUT/release-notes-android.md"
say "$F ($(du -m "$F" | cut -f1) MB)"

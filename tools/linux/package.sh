#!/bin/bash
# tools/linux/package.sh: one release tree of a port, shipped as a plain tarball AND (x86_64) an AppImage of the same
# tree (owner 11-18, decisions-20261118 #100; v0.3.0 row 30). Replaces the per-port copies of tools/linux/package.sh +
# AppRun for the packing step; the port still builds its executable and stages what it ships (glgen/, zig/,
# gamelib-src/, fonts, licences) in a folder.
#
#   tools/linux/package.sh --name <dist name> --exe <built executable> --version <v> [--arch x86_64|aarch64]
#       [--files <dir>]       copied next to the executable (sys-host syshost_paths_resource looks there)
#       [--deps <prefix>]     bundle the DT_NEEDED libraries found in <prefix>/lib into lib/ (rpath $ORIGIN/lib);
#                             base system libraries (glibc, libstdc++, libgcc_s, the Vulkan loader) never ship
#       [--desktop <file>] [--icon <png>]   the AppImage's menu entry and icon (default: made from --name)
#       [--launcher <file>]   aarch64: the ports-folder launcher (tools/launcher/gen-launcher.sh), next to the tree
#       [--out <dir>]         default build/dist
#       [--no-appimage]       tarball only (aarch64 is always tarball only: the ports-folder tree)
#       [--appimagetool <f>] [--runtime <f>]   else fetched once, pinned by sha256, into ${XDG_CACHE_HOME:-~/.cache}/nxglue-appimage
#
# The tree <out>/<name>/ is the executable, the shipped files and lib/. A tarball is that tree (aarch64: the ports
# folder, ports/<launcher> + ports/<name>/); the AppImage is that tree plus AppRun, the .desktop file and the icon.
# Data (saves, settings, caches, the game files) go next to the executable in the tarball and next to the AppImage
# file (sys-host paths: the Linux portable default; NXGLUE_DATA_XDG=1 for ~/.local/share).
# Output: <out>/<name>-<version>-linux-<arch>.tar.gz and (x86_64) <out>/<name>-<version>-linux-<arch>.AppImage. No Python.
# SPDX-License-Identifier: MIT
set -euo pipefail

usage() { sed -n '4,15p' "$0" >&2; exit 2; }
NAME= EXE= VERSION= ARCH=$(uname -m) FILES= DEPS= DESKTOP= ICON= LAUNCHER= OUT=build/dist APPIMAGE=1 TOOL= RUNTIME=
while [ $# -gt 0 ]; do
    case $1 in
        --name) NAME=${2:?}; shift 2 ;;
        --exe) EXE=${2:?}; shift 2 ;;
        --version) VERSION=${2:?}; shift 2 ;;
        --arch) ARCH=${2:?}; shift 2 ;;
        --files) FILES=${2:?}; shift 2 ;;
        --deps) DEPS=${2:?}; shift 2 ;;
        --desktop) DESKTOP=${2:?}; shift 2 ;;
        --icon) ICON=${2:?}; shift 2 ;;
        --launcher) LAUNCHER=${2:?}; shift 2 ;;
        --out) OUT=${2:?}; shift 2 ;;
        --no-appimage) APPIMAGE=0; shift ;;
        --appimagetool) TOOL=${2:?}; shift 2 ;;
        --runtime) RUNTIME=${2:?}; shift 2 ;;
        -h|--help) usage ;;
        *) echo "package: unknown argument $1" >&2; usage ;;
    esac
done
[ -n "$NAME" ] && [ -n "$EXE" ] && [ -n "$VERSION" ] || usage
case $NAME in */*|.*|"") echo "package: --name is a plain folder name" >&2; exit 2 ;; esac
case $ARCH in x86_64) ;; aarch64) APPIMAGE=0 ;; *) echo "package: unknown arch $ARCH" >&2; exit 2 ;; esac
[ -f "$EXE" ] && [ -x "$EXE" ] || { echo "package: $EXE is not an executable" >&2; exit 1; }
[ -z "$FILES" ] || [ -d "$FILES" ] || { echo "package: --files $FILES is not a folder" >&2; exit 1; }
[ -z "$LAUNCHER" ] || [ -f "$LAUNCHER" ] || { echo "package: --launcher $LAUNCHER is missing" >&2; exit 1; }
BIN=$(basename "$EXE")
STEM=$NAME-$VERSION-linux-$ARCH
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
STAGE=$OUT/.stage-$STEM
rm -rf "$STAGE" && mkdir -p "$STAGE"
trap 'rm -rf "$STAGE"' EXIT

# ---- the tree
T=$STAGE/tree/$NAME
mkdir -p "$T"
[ -z "$FILES" ] || cp -R "$FILES"/. "$T/"
cp "$EXE" "$T/$BIN" && chmod 755 "$T/$BIN"
for d in save cache mods extracted; do   # (the player's data never ships: a staged folder must not carry any)
    [ ! -e "$T/$d" ] || { echo "package: --files has $d/ (player data; it is made next to the executable at run time)" >&2; exit 1; }
done

# libraries: what the executable needs (DT_NEEDED, recursively) that --deps provides; anything else must be a base
# system library (a bundled Vulkan loader would not find the player's drivers)
needed() { readelf -d "$1" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
SYSTEM_LIBS='^(libc|libm|libdl|libpthread|librt|libresolv|libstdc\+\+|libgcc_s|libvulkan|libatomic)\.so|^ld-linux|^linux-vdso'
if [ -n "$DEPS" ]; then
    command -v patchelf >/dev/null || { echo "package: --deps needs patchelf" >&2; exit 1; }
    mkdir -p "$T/lib"
    todo=("$T/$BIN")
    while [ ${#todo[@]} -gt 0 ]; do
        f=${todo[0]}; todo=("${todo[@]:1}")
        for n in $(needed "$f"); do
            [ -e "$T/lib/$n" ] && continue
            if [ -e "$DEPS/lib/$n" ]; then
                cp -L "$DEPS/lib/$n" "$T/lib/$n"
                patchelf --set-rpath '$ORIGIN' "$T/lib/$n"
                todo+=("$T/lib/$n")
            elif ! [[ $n =~ $SYSTEM_LIBS ]]; then
                echo "package: $(basename "$f") needs $n, neither in --deps nor a base system library" >&2; exit 1
            fi
        done
    done
    # the movie HLE dlopens FFmpeg 9 (sys-host movie_sel.c): it tries lib/ffmpeg-hw/ (the hardware-decode build: VA-API,
    # Vulkan, NVDEC / V4L2 m2m) before the plain one in lib/, so both ship when the executable has it and --deps has them
    if grep -aq "/ffmpeg-hw" "$T/$BIN" && [ -e "$DEPS/lib/libavcodec.so.63" ]; then
        for n in libavutil.so.61 libavcodec.so.63 libavformat.so.63 libswscale.so.10; do
            [ -e "$T/lib/$n" ] || { cp -L "$DEPS/lib/$n" "$T/lib/$n"; patchelf --set-rpath '$ORIGIN' "$T/lib/$n"; }
            if [ -e "$DEPS/lib/ffmpeg-hw/$n" ]; then
                mkdir -p "$T/lib/ffmpeg-hw"; cp -L "$DEPS/lib/ffmpeg-hw/$n" "$T/lib/ffmpeg-hw/$n"
                patchelf --set-rpath '$ORIGIN' "$T/lib/ffmpeg-hw/$n"
            fi
        done
    fi
    patchelf --set-rpath '$ORIGIN/lib' "$T/$BIN"
    if ls "$T/lib" | grep -iE 'x264|x265|xvid|postproc|vulkan'; then   # (no GPL codecs, no Vulkan loader)
        echo "package: a library that must not ship" >&2; exit 1
    fi
    rmdir "$T/lib" 2>/dev/null || true
fi

# ---- the tarball (the same tree; aarch64: the ports folder)
TAR=$OUT/$STEM.tar.gz
rm -f "$TAR"
if [ "$ARCH" = aarch64 ]; then
    P=$STAGE/ports
    mkdir -p "$P"
    mv "$T" "$P/$NAME"
    [ -z "$LAUNCHER" ] || install -m 755 "$LAUNCHER" "$P/$(basename "$LAUNCHER")"
    tar -C "$STAGE" --owner=0 --group=0 --numeric-owner --sort=name -czf "$TAR" ports
else
    [ -z "$LAUNCHER" ] || echo "package: --launcher is for the aarch64 ports folder: not shipped in the $ARCH tarball" >&2
    tar -C "$STAGE/tree" --owner=0 --group=0 --numeric-owner --sort=name -czf "$TAR" "$NAME"
fi
echo "package: $TAR"
[ "$APPIMAGE" = 1 ] || exit 0

# ---- the AppImage: the same tree + AppRun + menu entry + icon (appimagetool runs extracted: no FUSE needed)
A=$STAGE/AppDir
cp -R "$T" "$A"
cat > "$A/AppRun" <<EOF
#!/bin/sh
# AppImage entry: the game, its shipped files next to it; its data next to the AppImage file (sys-host paths)
HERE=\$(dirname "\$(readlink -f "\$0")")
exec "\$HERE/$BIN" "\$@"
EOF
chmod 755 "$A/AppRun"
if [ -n "$DESKTOP" ]; then cp "$DESKTOP" "$A/$NAME.desktop"
else printf '[Desktop Entry]\nType=Application\nName=%s\nExec=%s\nIcon=%s\nCategories=Game;\nTerminal=false\n' "$NAME" "$BIN" "$NAME" > "$A/$NAME.desktop"
fi
ICONNAME=$(sed -n 's/^Icon=//p' "$A/$NAME.desktop" | head -1)
[ -n "$ICONNAME" ] || { echo "package: the .desktop file has no Icon=" >&2; exit 1; }
if [ -n "$ICON" ]; then cp "$ICON" "$A/$ICONNAME.png"
elif [ -f "$T/icon.png" ]; then cp "$T/icon.png" "$A/$ICONNAME.png"
else echo "package: no --icon and no icon.png in --files (the AppImage needs one)" >&2; exit 1
fi
ln -sf "$ICONNAME.png" "$A/.DirIcon"

command -v file >/dev/null || { echo "package: appimagetool needs file(1) (the build container has it); --no-appimage for the tarball alone" >&2; exit 1; }
C=${XDG_CACHE_HOME:-$HOME/.cache}/nxglue-appimage
fetch() {  # url sha256 file -> the cached path
    mkdir -p "$C"
    [ -f "$C/$3" ] || { curl -fsSL -o "$C/$3.part" "$1" && mv "$C/$3.part" "$C/$3"; }
    echo "$2  $C/$3" | sha256sum -c --quiet >&2 || { rm -f "$C/$3"; echo "package: $3: wrong sha256" >&2; exit 1; }
    echo "$C/$3"
}
[ -n "$TOOL" ] || TOOL=$(fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
    ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 appimagetool-x86_64.AppImage)
[ -n "$RUNTIME" ] || RUNTIME=$(fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
    2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d runtime-x86_64)
chmod +x "$TOOL"
AI=$OUT/$STEM.AppImage
rm -f "$AI"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=$ARCH "$TOOL" --no-appstream --runtime-file "$RUNTIME" "$A" "$AI" >&2
[ -s "$AI" ] || { echo "package: appimagetool made no $AI" >&2; exit 1; }
echo "package: $AI"

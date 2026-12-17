# tools/nxglue-pkg.sh (nxglue SDK bundle; source: tools/sdk/nxglue-pkg.sh): what a port package takes from the bundle, as shell
# functions a port's packaging script sources (owner 12-05: a package holds build outputs only - the binary, whose libraries are
# static archives linked in, plus runtime files from the BUILT bundle, never a library checkout; owner 12-06: the copy logic lives
# here, not in each port). SPDX-License-Identifier: MIT
#   . "$NXGLUE_SDK/tools/nxglue-pkg.sh"
#   pkg_fonts <dir>                      the menu fonts (NXGLUE_FONTS_DIR)
#   pkg_licenses <dir>                   the licence texts of the code the archives carry and of the fonts, nxglue's own, the lifter's
#   pkg_lifter <glgen dir> <gamelib-src dir> [a32]   the game code generator and the CPU headers the setup page compiles against
#   pkg_ffmpeg <exe> <lib dir> <licence dir>          the FFmpeg 9 the movie HLE dlopens (sys-host movie_sel.c step 3): the plain
#            build into <lib dir>, the hardware-decode build (VA-API / Vulkan / NVDEC x86_64, V4L2 m2m / Vulkan aarch64) into
#            <lib dir>/ffmpeg-hw, its LGPL text into <licence dir>; nothing when <exe> has no movie HLE dispatcher. <lib dir> is
#            a folder of the executable's search path (its RUNPATH, e.g. usr/lib with $ORIGIN/../lib).
#   pkg_launchers <AppDir> <profile> [exe dir]   the package's launchers from the launcher template and the profile's [launcher]
#            table: AppRun (with --check), <binary>.desktop, the icon, the --check probe next to the binary (default usr/bin).
#            A port keeps no AppRun / .desktop / launcher of its own (owner 12-07; tools/launcher/gen-launcher.sh).
: "${NXGLUE_SDK:?NXGLUE_SDK: the nxglue SDK bundle the package takes its runtime files from (make sdk)}"
PKG_SHARE=$NXGLUE_SDK/share/nxglue
[ -d "$PKG_SHARE/fonts" ] && [ -d "$PKG_SHARE/licenses" ] || { echo "nxglue-pkg: $NXGLUE_SDK has no share/nxglue/{fonts,licenses}" >&2; exit 1; }
pkg_fonts() { cp "$PKG_SHARE"/fonts/* "$1/"; }
pkg_licenses() { cp "$PKG_SHARE"/licenses/* "$1/"; cp "$PKG_SHARE/LICENSE" "$1/nxglue-MIT.txt"; cp "$NXGLUE_SDK/tools/guest-lifter/LICENSE" "$1/guest-lifter-MIT.txt"; }
pkg_lifter() {
    mkdir -p "$1" "$2"; cp "$NXGLUE_SDK/tools/glgen/glgen" "$1/"
    if [ "${3:-}" = a32 ]; then
        cp "$NXGLUE_SDK"/include/guestlifter/a32/{cpu32,cpu32_state,crypto32,guest32}.h "$NXGLUE_SDK/include/guestlifter/rt/a32/hle32_symbols.txt" "$2/"
    else cp "$NXGLUE_SDK"/include/guestlifter/{cpu,cpu_local,simd,simd_fp}.h "$2/"; fi
}
pkg_ffmpeg() {
    local exe=$1 lib=$2 lic=$3 F=$NXGLUE_SDK/lib/ffmpeg
    grep -aq "/ffmpeg-hw" "$exe" || { echo "nxglue-pkg: $(basename "$exe") has no movie HLE dispatcher: no FFmpeg shipped"; return 0; }
    [ -e "$F/ffmpeg-hw/libavcodec.so.63" ] && [ -e "$F/libavcodec.so.63" ] && [ -f "$F/FFmpeg-LGPL-2.1.txt" ] \
        || { echo "nxglue-pkg: $NXGLUE_SDK has no FFmpeg 9 runtime (lib/ffmpeg/ + lib/ffmpeg/ffmpeg-hw/): make sdk with a DEPS that has them" >&2; return 1; }
    mkdir -p "$lib/ffmpeg-hw" "$lic"
    cp "$F"/lib*.so.* "$lib/"; cp "$F"/ffmpeg-hw/lib*.so.* "$lib/ffmpeg-hw/"; cp "$F/FFmpeg-LGPL-2.1.txt" "$lic/"
    echo "nxglue-pkg: FFmpeg 9 plain + hardware-decode build: $(cd "$F" && ls lib*.so.* | tr '\n' ' ')"
}
pkg_launchers() { "$NXGLUE_SDK/tools/launcher/gen-launcher.sh" --profile "$2" --stage "$1" --exe-dir "${3:-usr/bin}"; }

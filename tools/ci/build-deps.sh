#!/bin/bash
# tools/ci/build-deps.sh <out-dir> | --hash | --android <dir> | --windows <dir>: build the third-party deps prefix for THIS machine's arch from pinned upstream
# tarballs (sha256-checked) and pack it as <out-dir>/deps-<hash>-<arch>.tar.zst (--hash: print only <hash>, the cache key).
# Used by .github/workflows/deps-check.yml and release.yml. Builds only third-party libraries; nothing game-related, no ports.
# The hash names the pins, this script and tools/ci/libva-symbols.txt, so a changed pin makes a new archive name.
# Contents = the layout `make sdk DEPS=` and `make app-stage PKG_DEPS=` read (the dev boxes' ~/nxglue-deps/<arch>):
#   lib/       SDL3, FFmpeg 9 plain (decoder set below, LGPL), libshaderc_shared (shaderc 2026.3 + glslang 16.4.0 + SPIRV-Tools
#              v2026.3 with #6962 cherry-picked), libzstd.a, libvulkan.so (the runner's loader, LINK TIME only: never shipped)
#   lib/ffmpeg-hw/  FFmpeg 9 hardware-decode build, same decoders (x86_64 VA-API + Vulkan + NVDEC; aarch64 V4L2 m2m + Vulkan; LGPL)
#   include/   SDL3, FFmpeg 9, shaderc, Vulkan + VMA, zstd headers; ffmpeg8/include, ffmpeg7/include (headers only: the movie
#              HLE's FFmpeg 8 / 7 backends compile against them and load a system FFmpeg at run time)
#   share/licenses/FFmpeg-LGPL-2.1.txt
# C libraries are built with zig cc against glibc 2.35 (the dev boxes' floor); shaderc (C++) with the runner's gcc, as on the
# dev boxes. Needs on the runner: curl, tar, xz, zstd, make, cmake, ninja, pkg-config, gcc/g++, patch, binutils, the SDL3
# build deps and libvulkan1 (see the workflows' apt list).
# tools/ci/build-deps.sh --android <dir> (windows-android plan 3.1 / A1; dev boxes: <dir> = ~/nxglue-deps/android) installs the
# Android pieces instead, from ANDROID_PINS (sha256-checked; needs curl, unzip, sha256sum), and builds nothing:
#   sysroot-r30/      the NDK r30 bionic sysroot slice: usr/include (generic + aarch64-linux-android headers; the NDK libc++ headers
#                     are left out, zig c++ brings its own libc++), usr/lib/aarch64-linux-android/30 (API 30 stubs, crt objects),
#                     NOTICE (the slice's licences: AOSP Apache-2.0 / BSD, MIT, ISC, ...; THIRD_PARTY.md), source.properties,
#                     libc-aarch64.txt (zig's libc paths file, relative to its folder; shared/toolchain.mk NXGLUE_ANDLIBC).
#                     Open-source components of the NDK are under their own licences (SDK licence 3.5), so the slice may travel.
#   build-tools-37/   aapt2, d8, zipalign, apksigner (+ lib/*.jar, lib64/libc++.so for zipalign; x86_64 Linux only), NOTICE.txt:
#                     build-time tools for the APK steps (plan 3.10, A2), used on the build box, never shipped.
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
ARCH=$(uname -m | sed 's/^arm64$/aarch64/')
J=${J:-$(nproc)}
GH=https://github.com
# name url sha256
PINS=(
 "SDL3-3.4.16.tar.gz $GH/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz 7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68"
 "ffmpeg-9.0.2.tar.xz https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz 8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e"
 "ffmpeg-8.0.3.tar.xz https://ffmpeg.org/releases/ffmpeg-8.0.3.tar.xz 6136812ea6d4e68bdba27e33c2a94382711cdf4f8602ffef056ff792bd6f9818"
 "ffmpeg-7.0.3.tar.xz https://ffmpeg.org/releases/ffmpeg-7.0.3.tar.xz bbb18f3cc5c1c34b21cf176c0168c4d9aa97697542a97f60d491a58a814dea65"
 "vulkan-sdk-1.4.350.1.tar.gz $GH/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.350.1.tar.gz 6d1bb65e49520344cc0a48af3dc02e993781efff14c7ebdcb8ae9fa23ddf7e83"
 "v3.3.0.tar.gz $GH/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/archive/refs/tags/v3.3.0.tar.gz c4f6bbe6b5a45c2eb610ca9d231158e313086d5b1a40c9922cb42b597419b14e"
 "zstd-1.5.7.tar.gz $GH/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3"
 "shaderc-2026.3.tar.gz $GH/google/shaderc/archive/refs/tags/v2026.3.tar.gz ee493ccf1b3038b4ef2fe024664c5eb2dc4bcc1f6b05b33e3909de0e19c81024"
 "glslang-168d452a.tar.gz $GH/KhronosGroup/glslang/archive/168d452a4f460d24b588fed08477a81c44ee27a1.tar.gz c167b2474af06cbab93abae8249efaf88fb79a09f30488e2a24d399e4258ce7a"
 "spirv-tools-b707790a.tar.gz $GH/KhronosGroup/SPIRV-Tools/archive/b707790a898e44038547df54580022fc1cf89c3d.tar.gz 05d8af89737bde57571c48dbd36714c9f520a69623e14de72c3be6b600e277d6"
 "spirv-tools-a7a77194.patch $GH/KhronosGroup/SPIRV-Tools/commit/a7a77194b5d5ca811a581cf6420e9130f0bcc179.patch 902550f03760b702a9123b9e1f017e5dc74ae2ac7d3ccdbe63122223e9f5e97a"
 "spirv-headers-29981f65.tar.gz $GH/KhronosGroup/SPIRV-Headers/archive/29981f65241605e08b0ede4cfeb999fe3b723c6a.tar.gz 232899f1ad4104fb5bc377b94596c7621575eee62ad9a9e8f929b63a7dd8a7ad"
 "nasm-2.16.03.tar.xz https://www.nasm.us/pub/nasm/releasebuilds/2.16.03/nasm-2.16.03.tar.xz 1412a1c760bbd05db026b6c0d1657affd6631cd0a63cddb6f73cc6d4aa616148"
 "libva-2.22.0.tar.gz $GH/intel/libva/archive/refs/tags/2.22.0.tar.gz 467c418c2640a178c6baad5be2e00d569842123763b80507721ab87eb7af8735"
 "nv-codec-headers-n13.0.19.0.tar.gz $GH/FFmpeg/nv-codec-headers/archive/refs/tags/n13.0.19.0.tar.gz 86d15d1a7c0ac73a0eafdfc57bebfeba7da8264595bf531cf4d8db1c22940116"
)
# Android (name url sha256; the sha1 of each file matches Google's repository2-3.xml, the sha256 is ours, 12-15)
ANDROID_PINS=(
 "android-ndk-r30-linux.zip https://dl.google.com/android/repository/android-ndk-r30-linux.zip 753611f410d002cfcd3f3dc2ef49aad532089d3180b436c060a90bf0fcb64df2"
 "build-tools_r37_linux.zip https://dl.google.com/android/repository/build-tools_r37_linux.zip 01af179347cbcd9c208b7f8171f7b21f6dd1d2f85bcd15e88caa51d5d7b86060"
)
if [ "${1:-}" = --android ]; then
  D=${2:?usage: build-deps.sh --android <dir>}; mkdir -p "$D"; D=$(cd "$D" && pwd)
  # installed with these pins already (the .pins stamp): nothing to do. The zips (~800 MB) go to a scratch folder that is removed
  # afterwards, so <dir> (~/nxglue-deps, synced to the build slots) holds only the slice and the tools.
  if [ -d "$D/sysroot-r30" ] && [ -d "$D/build-tools-37" ] && [ "$(cat "$D/.pins" 2>/dev/null)" = "$(printf '%s\n' "${ANDROID_PINS[@]}")" ]; then
    echo "build-deps: android $D present"; exit 0; fi
  dl=$(mktemp -d "${TMPDIR:-/tmp}/build-deps-android.XXXXXX"); trap 'rm -rf "$dl"' EXIT
  for p in "${ANDROID_PINS[@]}"; do set -- $p
    curl -fsSL --retry 3 --proto '=https' -o "$dl/$1" "$2"
    echo "$3  $dl/$1" | sha256sum -c --quiet || { echo "build-deps: sha256 mismatch: $1" >&2; exit 1; }
  done
  N=android-ndk-r30/toolchains/llvm/prebuilt/linux-x86_64/sysroot; t=$D/sysroot-r30.tmp; rm -rf "$t"; mkdir -p "$t/x"
  unzip -q "$dl/android-ndk-r30-linux.zip" "$N/NOTICE" "$N/usr/include/*" "$N/usr/lib/aarch64-linux-android/30/*" \
    android-ndk-r30/source.properties -d "$t/x"
  mv "$t/x/$N/usr" "$t/x/$N/NOTICE" "$t/x/android-ndk-r30/source.properties" "$t/"; rm -rf "$t/x"
  (cd "$t/usr/include" && rm -rf arm-linux-androideabi i686-linux-android riscv64-linux-android x86_64-linux-android c++)
  L=usr/lib/aarch64-linux-android/30
  printf 'include_dir=usr/include\nsys_include_dir=usr/include/aarch64-linux-android\ncc_dir=%s\ncrt_dir=%s\nmsvc_lib_dir=\nkernel32_lib_dir=\ndarwin_sdk_dir=\n' \
    "$L" "$L" > "$t/libc-aarch64.txt"
  for f in usr/include/stdio.h usr/include/aarch64-linux-android/asm/unistd.h $L/libc.so $L/libm.so $L/libdl.so $L/liblog.so \
           $L/libandroid.so $L/libvulkan.so $L/crtbegin_so.o $L/crtend_so.o $L/crtbegin_dynamic.o $L/crtend_android.o NOTICE; do
    [ -s "$t/$f" ] || { echo "build-deps: android sysroot slice: missing $f" >&2; exit 1; }; done
  rm -rf "$D/sysroot-r30"; mv "$t" "$D/sysroot-r30"
  B=android-37.0; t=$D/build-tools-37.tmp; rm -rf "$t"; mkdir -p "$t/x"
  unzip -q "$dl/build-tools_r37_linux.zip" $B/aapt2 $B/d8 $B/zipalign $B/apksigner $B/lib/d8.jar $B/lib/apksigner.jar \
    "$B/lib64/libc++.so*" $B/NOTICE.txt $B/source.properties -d "$t/x"
  mv "$t/x/$B"/* "$t/"; rm -rf "$t/x"
  for f in aapt2 d8 zipalign apksigner lib/d8.jar lib/apksigner.jar lib64/libc++.so NOTICE.txt; do
    [ -s "$t/$f" ] || { echo "build-deps: android build-tools: missing $f" >&2; exit 1; }; done
  rm -rf "$D/build-tools-37"; mv "$t" "$D/build-tools-37"
  printf '%s\n' "${ANDROID_PINS[@]}" > "$D/.pins"
  echo "build-deps: OK android $D (sysroot-r30 $(du -sh "$D/sysroot-r30" | cut -f1), build-tools-37 $(du -sh "$D/build-tools-37" | cut -f1))"
  exit 0
fi
# Windows (windows-android plan 2.6 / W4; dev boxes: <dir> = ~/nxglue-deps/windows-x86_64): tools/ci/build-deps.sh --windows <dir>
# cross-builds the app's third-party libraries for x86_64-windows-gnu with the pinned zig on a Linux box (the same pins as Linux)
# and installs the prefix in <dir> (the .pins stamp = the --hash key; present with this key: nothing to do):
#   bin/       SDL3.dll, avcodec-*.dll avformat-*.dll avutil-*.dll swscale-*.dll (FFmpeg 9 plain, the Linux decoder set, LGPL),
#              libshaderc_shared.dll: the DLLs that ship beside nxglue.exe (libc++ is static inside each)
#   lib/       their import libraries as lib<name>.a (zig -l<name> finds that name, not MinGW lib*.dll.a), libzstd.a, libvulkan-1.a (made from the loader's own vulkan-1.def with
#              zig dlltool; the system vulkan-1.dll is loaded at run time, never shipped)
#   include/   the same headers as Linux (SDL3, FFmpeg 9, shaderc, Vulkan + VMA, zstd); share/licenses/FFmpeg-LGPL-2.1.txt
# Needs on the box: curl, tar, xz, make, cmake, ninja, patch, sha256sum. No Wine, no Windows SDK.
WIN_PINS=(
 "vulkan-1.def https://raw.githubusercontent.com/KhronosGroup/Vulkan-Loader/vulkan-sdk-1.4.350.1/loader/vulkan-1.def 9ba339b7f5ee2df28487698a6840ecf095fac58b415c2c89ad9f161e9d316378"
)
if [ "${1:-}" = --windows ]; then
  D=${2:?usage: build-deps.sh --windows <dir>}; mkdir -p "$D"; D=$(cd "$D" && pwd)
  WHASH=$( { printf '%s\n' "${PINS[@]}" "${WIN_PINS[@]}"; cat "$0"; } | sha256sum | cut -c1-12)
  if [ "$(cat "$D/.pins" 2>/dev/null)" = "$WHASH" ] && [ -f "$D/bin/SDL3.dll" ]; then echo "build-deps: windows $D present ($WHASH)"; exit 0; fi
  W=$D.work; P=$D.tmp; S=$W/src; rm -rf "$W" "$P"; mkdir -p "$S" "$P/bin" "$P/lib" "$P/include" "$P/share/licenses"
  trap 'rm -rf "$W"' EXIT
  for p in "${PINS[@]}" "${WIN_PINS[@]}"; do set -- $p
    case $1 in nasm-*|libva-*|nv-codec-*|ffmpeg-8*|ffmpeg-7*) continue;; esac   # (Linux hardware decode / old headers only)
    curl -fsSL --retry 3 --proto '=https' -o "$S/$1" "$2"
    echo "$3  $S/$1" | sha256sum -c --quiet || { echo "build-deps: sha256 mismatch: $1" >&2; exit 1; }
  done
  ex() { mkdir -p "$S/$2"; tar -xf "$S/$1" -C "$S/$2" --strip-components=1; }
  ex vulkan-sdk-1.4.350.1.tar.gz vk; ex v3.3.0.tar.gz vma; ex zstd-1.5.7.tar.gz zstd; ex SDL3-3.4.16.tar.gz sdl; ex ffmpeg-9.0.2.tar.xz ff
  ex shaderc-2026.3.tar.gz shaderc; ex glslang-168d452a.tar.gz glslang; ex spirv-tools-b707790a.tar.gz spirv-tools
  ex spirv-headers-29981f65.tar.gz spirv-headers
  NXGLUE_DEPS=$W/zdeps "$ROOT/tools/sdk/fetch-zig.sh" "$ARCH"
  Z=$W/zdeps/zig/0.17.0/$ARCH-linux/zig; T=x86_64-windows-gnu
  printf '#!/bin/sh\nexec %s cc -target %s "$@"\n' "$Z" "$T" > "$W/zcc"; printf '#!/bin/sh\nexec %s c++ -target %s "$@"\n' "$Z" "$T" > "$W/zcxx"
  printf '#!/bin/sh\nexec %s ar "$@"\n' "$Z" > "$W/zar"; printf '#!/bin/sh\nexec %s ranlib "$@"\n' "$Z" > "$W/zranlib"
  # CMake's resource rule for this toolchain (<defines> <includes> /fo <obj> <src>; windres style -O coff -o <obj> <src> too)
  # -> zig rc, which takes rc.exe options
  cat > "$W/zrc" <<EOF
#!/bin/bash
a=(); o=; i=
while [ \$# -gt 0 ]; do case \$1 in
  /fo|-o|--output) o=\$2; shift;; /fo*) o=\${1#/fo};; -O|--output-format) shift;; -O*|--output-format=*|'') ;;
  -I|-D|/i|/d) a+=("\$1" "\$2"); shift;; -*) a+=("\$1");; /*) if [ -e "\$1" ]; then i=\$1; else a+=("\$1"); fi;; *) i=\$1;; esac
  shift; done
exec $Z rc /:target x86_64 "\${a[@]}" -- "\$i" "\$o"
EOF
  chmod +x "$W/zcc" "$W/zcxx" "$W/zar" "$W/zranlib" "$W/zrc"
  CM=(-G Ninja -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=AMD64 -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$W/zcc"
      -DCMAKE_CXX_COMPILER="$W/zcxx" -DCMAKE_AR="$W/zar" -DCMAKE_RANLIB="$W/zranlib" -DCMAKE_RC_COMPILER="$W/zrc"
      -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY)
  echo "== headers"; cp -r "$S/vk/include/vulkan" "$S/vk/include/vk_video" "$P/include/"; cp "$S/vma/include/vk_mem_alloc.h" "$P/include/"
  echo "== Vulkan import library"; "$Z" dlltool -m i386:x86-64 -d "$S/vulkan-1.def" -l "$P/lib/libvulkan-1.a"
  echo "== zstd"
  make -s -C "$S/zstd/lib" -j"$J" libzstd.a CC="$W/zcc" AR="$W/zar" CFLAGS="-O2" ZSTD_LEGACY_SUPPORT=0 ZSTD_NO_ASM=1
  install -m 644 "$S/zstd/lib/zstd.h" "$S/zstd/lib/zstd_errors.h" "$S/zstd/lib/zdict.h" "$P/include/"; install -m 644 "$S/zstd/lib/libzstd.a" "$P/lib/"
  echo "== SDL3"
  cmake -S "$S/sdl" -B "$S/sdl-build" "${CM[@]}" -DCMAKE_INSTALL_PREFIX="$P" -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
    -DSDL_INSTALL_DOCS=OFF > "$W/sdl.log" 2>&1 || { tail -40 "$W/sdl.log"; exit 1; }
  cmake --build "$S/sdl-build" -j"$J" >> "$W/sdl.log" 2>&1 || { tail -40 "$W/sdl.log"; exit 1; }
  cmake --install "$S/sdl-build" >> "$W/sdl.log" 2>&1
  SC=$(find "$S/sdl-build" -name SDL_build_config.h | head -1)
  for d in SDL_VIDEO_DRIVER_WINDOWS SDL_VIDEO_VULKAN SDL_AUDIO_DRIVER_WASAPI SDL_JOYSTICK_XINPUT SDL_JOYSTICK_HIDAPI; do
    grep -q "^#define $d 1" "$SC" || { echo "build-deps: windows SDL3 built without $d ($SC)" >&2; miss=1; }; done
  [ -z "${miss:-}" ] || exit 1
  echo "== FFmpeg 9 (plain)"
  # the Linux decoder set and protocol list; Windows threads (w32threads, FFmpeg's default there) instead of --enable-pthreads
  FFW=(--enable-shared --disable-static --disable-autodetect --disable-programs --disable-doc --disable-network --disable-avdevice
    --disable-avfilter --disable-swresample --disable-everything --enable-protocol=file --enable-demuxer=matroska,mov
    --enable-parser=vp9,vp8,vorbis,opus,h264,aac --enable-decoder=vp9,vp8,vorbis,opus,h264,aac --enable-w32threads --disable-asm)
  # (FFmpeg makes each <name>.lib with `dlltool` from PATH: zig's)
  mkdir -p "$W/bin"; printf '#!/bin/sh\nexec %s dlltool "$@"\n' "$Z" > "$W/bin/dlltool"; chmod +x "$W/bin/dlltool"
  (export PATH="$W/bin:$PATH"; cd "$S/ff" && ./configure --prefix="$P" --enable-cross-compile --target-os=mingw32 --arch=x86_64 --cc="$W/zcc" --cxx="$W/zcxx" \
     --ar="$W/zar" --ranlib="$W/zranlib" --nm="$Z nm" --strip=true "${FFW[@]}" > configure.log 2>&1 \
     || { tail -30 configure.log; tail -30 ffbuild/config.log; exit 1; }
   make -j"$J" > make.log 2>&1 && make install >> make.log 2>&1) || { tail -30 "$S/ff/make.log"; exit 1; }
  install -m 644 "$S/ff/COPYING.LGPLv2.1" "$P/share/licenses/FFmpeg-LGPL-2.1.txt"
  echo "== shaderc"
  (cd "$S/spirv-tools" && patch -p1 -s < "$S/spirv-tools-a7a77194.patch")
  cmake -S "$S/shaderc" -B "$S/shaderc-build" "${CM[@]}" -DCMAKE_INSTALL_PREFIX="$W/shaderc-prefix" -DSHADERC_SKIP_TESTS=ON \
    -DSHADERC_SKIP_EXAMPLES=ON -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
    -DENABLE_GLSLANG_BINARIES=OFF -DSPIRV_TOOLS_BUILD_STATIC=ON -DBUILD_SHARED_LIBS=OFF -DSHADERC_ENABLE_WERROR_COMPILE=OFF \
    -DSPIRV_WERROR=OFF -DSHADERC_SPIRV_TOOLS_DIR="$S/spirv-tools" -DSHADERC_SPIRV_HEADERS_DIR="$S/spirv-headers" \
    -DSHADERC_GLSLANG_DIR="$S/glslang" > "$W/shaderc.log" 2>&1 || { tail -40 "$W/shaderc.log"; exit 1; }
  ninja -C "$S/shaderc-build" -j"$J" shaderc_shared >> "$W/shaderc.log" 2>&1 || { tail -40 "$W/shaderc.log"; exit 1; }
  mkdir -p "$P/include/shaderc"; cp "$S"/shaderc/libshaderc/include/shaderc/*.h "$P/include/shaderc/"
  # (CMake names the MinGW DLL libshaderc_shared.dll; it ships as built, the import library points at that name)
  cp "$S"/shaderc-build/libshaderc/*shaderc_shared*.dll "$P/bin/"
  cp "$S"/shaderc-build/libshaderc/*shaderc_shared*.dll.a "$P/lib/libshaderc_shared.a"
  ls "$P"/bin/*shaderc_shared*.dll > /dev/null || { ls "$S/shaderc-build/libshaderc" >&2; exit 1; }
  for f in "$P"/lib/lib*.dll.a; do mv "$f" "${f%.dll.a}.a"; done; rm -f "$P"/lib/*.lib "$P"/lib/*.def "$P"/lib/libSDL3_test.a   # (one import library name per DLL)
  echo "== check"
  for f in bin/SDL3.dll lib/libSDL3.a lib/libshaderc_shared.a lib/libvulkan-1.a lib/libzstd.a \
           lib/libavcodec.a lib/libavformat.a lib/libavutil.a lib/libswscale.a include/SDL3/SDL.h \
           include/vulkan/vulkan.h include/vk_mem_alloc.h include/zstd.h include/shaderc/shaderc.h include/libavcodec/avcodec.h \
           share/licenses/FFmpeg-LGPL-2.1.txt; do
    [ -e "$P/$f" ] || { echo "build-deps: windows: missing $f" >&2; exit 1; }; done
  ls "$P"/bin/avcodec-*.dll "$P"/bin/avformat-*.dll "$P"/bin/avutil-*.dll "$P"/bin/swscale-*.dll > /dev/null
  rm -rf "$P/lib/pkgconfig" "$P/lib/cmake" "$P/share/doc"; find "$P/bin" -type f ! -name '*.dll' -delete
  echo "$WHASH" > "$P/.pins"; rm -rf "$D.old"; [ ! -e "$D" ] || mv "$D" "$D.old"; mv "$P" "$D"; rm -rf "$D.old"
  echo "build-deps: OK windows $D ($WHASH, $(du -sh "$D" | cut -f1)): $(cd "$D/bin" && ls | tr '\n' ' ')"
  exit 0
fi
HASH=$( { printf '%s\n' "${PINS[@]}"; cat "$0" "$HERE/libva-symbols.txt" "$HERE/apt-packages.txt"; } | sha256sum | cut -c1-12)
[ "${1:-}" != --hash ] || { echo "$HASH"; exit 0; }
OUT=${1:?usage: build-deps.sh <out-dir> | --hash | --android <dir> | --windows <dir>}
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
W=$OUT/work-$ARCH; P=$W/prefix; S=$W/src
ARCHIVE=$OUT/deps-$HASH-$ARCH.tar.zst
echo "build-deps: arch=$ARCH hash=$HASH runner=$(uname -srm)"
rm -rf "$W"; mkdir -p "$S" "$P/lib/ffmpeg-hw" "$P/include" "$P/share/licenses"
for p in "${PINS[@]}"; do set -- $p
  curl -fsSL --retry 3 --proto '=https' -o "$S/$1" "$2"
  echo "$3  $S/$1" | sha256sum -c --quiet || { echo "build-deps: sha256 mismatch: $1" >&2; exit 1; }
done
ex() { mkdir -p "$S/$2"; tar -xf "$S/$1" -C "$S/$2" --strip-components=1; }
ex vulkan-sdk-1.4.350.1.tar.gz vk; ex v3.3.0.tar.gz vma; ex zstd-1.5.7.tar.gz zstd; ex SDL3-3.4.16.tar.gz sdl; ex ffmpeg-9.0.2.tar.xz ff
ex ffmpeg-8.0.3.tar.xz ff8; ex ffmpeg-7.0.3.tar.xz ff7; ex shaderc-2026.3.tar.gz shaderc; ex glslang-168d452a.tar.gz glslang
ex spirv-tools-b707790a.tar.gz spirv-tools; ex spirv-headers-29981f65.tar.gz spirv-headers
# zig (pinned in tools/sdk/fetch-zig.sh) builds the C pieces against glibc 2.35, like the dev boxes
NXGLUE_DEPS=$W/zdeps "$ROOT/tools/sdk/fetch-zig.sh" "$ARCH"
Z=$W/zdeps/zig/0.17.0/$ARCH-linux/zig
T=$ARCH-linux-gnu.2.35
printf '#!/bin/sh\nexec %s cc -target %s "$@"\n' "$Z" "$T" > "$W/zcc"; chmod +x "$W/zcc"
echo "== headers"; cp -r "$S/vk/include/vulkan" "$S/vk/include/vk_video" "$P/include/"; cp "$S/vma/include/vk_mem_alloc.h" "$P/include/"
echo "== zstd"
make -s -C "$S/zstd/lib" -j"$J" libzstd.a CC="$Z cc -target $T" AR="$Z ar" CFLAGS="-O2 -fPIC" ZSTD_LEGACY_SUPPORT=0 ZSTD_NO_ASM=1
install -m 644 "$S/zstd/lib/zstd.h" "$S/zstd/lib/zstd_errors.h" "$S/zstd/lib/zdict.h" "$P/include/"; install -m 644 "$S/zstd/lib/libzstd.a" "$P/lib/"
echo "== SDL3"
cmake -S "$S/sdl" -B "$S/sdl-build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$W/zcc" -DCMAKE_C_FLAGS="-isystem /usr/include -isystem /usr/include/$ARCH-linux-gnu" \
  -DCMAKE_PREFIX_PATH=/usr -DCMAKE_LIBRARY_PATH="/usr/lib/$ARCH-linux-gnu" \
  -DCMAKE_INSTALL_PREFIX="$P" -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_INSTALL_DOCS=OFF > "$W/sdl.log" 2>&1 || { tail -40 "$W/sdl.log"; exit 1; }
cmake --build "$S/sdl-build" -j"$J" >> "$W/sdl.log" 2>&1 || { tail -40 "$W/sdl.log"; exit 1; }
cmake --install "$S/sdl-build" >> "$W/sdl.log" 2>&1
# the backends a player needs (a runner without wayland-scanner or a -dev package silently drops one: release dry.4 shipped an
# SDL3 with no Wayland, caught on the board): every one must be in the generated config
SC=$(find "$S/sdl-build" -name SDL_build_config.h | head -1)
for d in SDL_VIDEO_DRIVER_WAYLAND SDL_VIDEO_DRIVER_X11 SDL_VIDEO_DRIVER_KMSDRM SDL_VIDEO_VULKAN SDL_AUDIO_DRIVER_PIPEWIRE \
         SDL_AUDIO_DRIVER_PULSEAUDIO SDL_AUDIO_DRIVER_ALSA HAVE_DBUS_DBUS_H HAVE_LIBUDEV_H HAVE_LIBDECOR_H; do
  grep -q "^#define $d 1" "$SC" || { echo "build-deps: SDL3 built without $d ($SC; apt list tools/ci/apt-packages.txt)" >&2; miss=1; }; done
[ -z "${miss:-}" ] || { grep -i -E "wayland|pipewire|dbus|decor|egl|udev|not found|could not" "$W/sdl.log" | head -60 >&2; exit 1; }
FFCOMMON=(--enable-shared --disable-static --enable-pic --disable-autodetect --disable-programs --disable-doc --disable-network
  --disable-avdevice --disable-avfilter --disable-swresample --disable-everything --enable-protocol=file --enable-demuxer=matroska,mov
  --enable-parser=vp9,vp8,vorbis,opus,h264,aac --enable-pthreads)
DECS=vp9,vp8,vorbis,opus,h264,aac
# glibc 2.35 has no sys/sysctl.h (configure's link probe passes against zig's libc stubs): force the sysctl paths off
nosysctl() { sed -i -E 's/^(#define HAVE_(SYSCTL|SYSCTLBYNAME)) 1/\1 0/' config.h; }
echo "== FFmpeg 9 (plain)"
(cd "$S/ff" && ./configure --prefix="$P" --cc="$W/zcc" "${FFCOMMON[@]}" --enable-decoder=$DECS --disable-asm > configure.log 2>&1 \
   || { tail -30 configure.log; tail -30 ffbuild/config.log; exit 1; }
 nosysctl; make -j"$J" > make.log 2>&1 && make install >> make.log 2>&1) || { tail -30 "$S/ff/make.log"; exit 1; }
install -m 644 "$S/ff/COPYING.LGPLv2.1" "$P/share/licenses/FFmpeg-LGPL-2.1.txt"
echo "== FFmpeg 9 (hardware decode)"
ex ffmpeg-9.0.2.tar.xz ffhw
H=$W/ffhw-hdr; HP=$W/ffhw-prefix; HX=(); mkdir -p "$H"
if [ "$ARCH" = x86_64 ]; then
  # nasm (build tool), libva 2.22 headers + link stubs with the runtime sonames (the system libva is loaded at run time),
  # the MIT nv-codec-headers (libcuda/libnvcuvid are dlopen'ed by FFmpeg at run time)
  ex nasm-2.16.03.tar.xz nasm; ex libva-2.22.0.tar.gz libva; ex nv-codec-headers-n13.0.19.0.tar.gz nvch
  (cd "$S/nasm" && ./configure > "$W/nasm.log" 2>&1 && make -j"$J" nasm >> "$W/nasm.log" 2>&1) || { tail -20 "$W/nasm.log"; exit 1; }
  L=$W/ffhw-stub; mkdir -p "$H/va" "$H/ffnvcodec" "$L"
  cp "$S"/libva/va/va*.h "$S/libva/va/drm/va_drm.h" "$H/va/"
  sed -e 's/@VA_API_MAJOR_VERSION@/1/; s/@VA_API_MINOR_VERSION@/22/; s/@VA_API_MICRO_VERSION@/0/; s/@VA_API_VERSION@/1.22.0/' \
    "$S/libva/va/va_version.h.in" > "$H/va/va_version.h"
  cp "$S"/nvch/include/ffnvcodec/*.h "$H/ffnvcodec/"
  printf 'prefix=%s\nincludedir=${prefix}\nName: ffnvcodec\nDescription: FFmpeg NVIDIA headers\nVersion: 13.0.19.0\nCflags: -I${includedir}\n' "$H" > "$H/ffnvcodec.pc"
  for so in libva.so.2 libva-drm.so.2; do
    awk -v s="$so" '$1 == s { print "void " $2 "(void) {}" }' "$HERE/libva-symbols.txt" > "$L/${so%%.so.2}-stub.c"
    "$W/zcc" -shared -fPIC -o "$L/$so" -Wl,-soname,$so "$L/${so%%.so.2}-stub.c"; ln -s "$so" "$L/${so%%.2}"
  done
  printf 'Name: libva\nDescription: VA-API (link stub)\nVersion: 1.22.0\nCflags: -I%s\nLibs: -L%s -lva\n' "$H" "$L" > "$H/libva.pc"
  printf 'Name: libva-drm\nDescription: VA-API DRM (link stub)\nVersion: 1.22.0\nRequires: libva\nCflags: -I%s\nLibs: -L%s -lva-drm\n' "$H" "$L" > "$H/libva-drm.pc"
  HX=(--x86asmexe="$S/nasm/nasm" --enable-vaapi --enable-vulkan --enable-ffnvcodec --enable-nvdec --enable-decoder=$DECS
      --enable-hwaccel=vp9_vaapi,vp8_vaapi,h264_vaapi,vp9_vulkan,h264_vulkan,vp9_nvdec,vp8_nvdec,h264_nvdec --extra-ldflags="-L$L")
else
  HX=(--enable-decoder=$DECS,h264_v4l2m2m,vp8_v4l2m2m,vp9_v4l2m2m --enable-v4l2-m2m --enable-vulkan --enable-hwaccel=vp9_vulkan,h264_vulkan)
fi
(cd "$S/ffhw" && PKG_CONFIG_PATH=$H ./configure --prefix="$HP" --cc="$W/zcc" "${FFCOMMON[@]}" "${HX[@]}" --extra-cflags="-I$H -I$P/include" \
   > configure.log 2>&1 || { tail -30 configure.log; tail -30 ffbuild/config.log; exit 1; }
 nosysctl
 if [ "$ARCH" = x86_64 ]; then grep -q 'define HAVE_VAAPI_DRM 1' config.h || { echo "build-deps: ffmpeg-hw: VA-API without DRM displays" >&2; exit 1; }; fi
 grep -E '^Enabled hwaccels' -A3 configure.log || true
 make -j"$J" > make.log 2>&1 && make install >> make.log 2>&1) || { tail -30 "$S/ffhw/make.log"; exit 1; }
for n in avcodec avformat avutil swscale; do   # (the sonames only: libavcodec.so.63 ...)
  so=$(readelf -d "$HP/lib/lib$n.so" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p'); [ -n "$so" ] && cp -L "$HP/lib/$so" "$P/lib/ffmpeg-hw/$so"; done
echo "== FFmpeg 8 / 7 headers"
for n in 8 7; do
  (cd "$S/ff$n" && ./configure --prefix="$P/ffmpeg$n" --cc="$W/zcc" "${FFCOMMON[@]}" --enable-decoder=$DECS --disable-asm > configure.log 2>&1 \
     || { tail -30 configure.log; exit 1; }
   make install-headers > make.log 2>&1) || { tail -30 "$S/ff$n/make.log"; exit 1; }
  rm -rf "$P/ffmpeg$n/lib" "$P/ffmpeg$n/share"
done
echo "== shaderc"
(cd "$S/spirv-tools" && patch -p1 -s < "$S/spirv-tools-a7a77194.patch")
cmake -S "$S/shaderc" -B "$S/shaderc-build" -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$W/shaderc-prefix" -DCMAKE_INSTALL_LIBDIR=lib -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON \
  -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON -DENABLE_GLSLANG_BINARIES=OFF \
  -DSPIRV_TOOLS_BUILD_STATIC=ON -DBUILD_SHARED_LIBS=OFF -DSHADERC_ENABLE_WERROR_COMPILE=OFF -DSPIRV_WERROR=OFF \
  -DSHADERC_SPIRV_TOOLS_DIR="$S/spirv-tools" -DSHADERC_SPIRV_HEADERS_DIR="$S/spirv-headers" -DSHADERC_GLSLANG_DIR="$S/glslang" \
  > "$W/shaderc.log" 2>&1 || { tail -40 "$W/shaderc.log"; exit 1; }
ninja -C "$S/shaderc-build" -j"$J" shaderc_shared >> "$W/shaderc.log" 2>&1 || { tail -40 "$W/shaderc.log"; exit 1; }
mkdir -p "$P/include/shaderc"; cp "$S"/shaderc/libshaderc/include/shaderc/*.h "$P/include/shaderc/"
cp -P "$S"/shaderc-build/libshaderc/libshaderc_shared.so* "$P/lib/"
echo "== Vulkan loader (link time only)"
VL=/usr/lib/$ARCH-linux-gnu/libvulkan.so.1
[ -e "$VL" ] || { echo "build-deps: no $VL (apt libvulkan1)" >&2; exit 1; }
cp -L "$VL" "$P/lib/libvulkan.so"
echo "== check"
for f in libSDL3.so libavcodec.so libavformat.so libavutil.so libswscale.so libzstd.a libshaderc_shared.so libvulkan.so \
         ffmpeg-hw/libavcodec.so.63 ffmpeg-hw/libavformat.so.63 ffmpeg-hw/libavutil.so.61 ffmpeg-hw/libswscale.so.10; do
  [ -e "$P/lib/$f" ] || { echo "build-deps: missing lib/$f" >&2; exit 1; }; done
for f in vulkan/vulkan.h vk_mem_alloc.h zstd.h shaderc/shaderc.h libavcodec/avcodec.h SDL3/SDL.h; do
  [ -f "$P/include/$f" ] || { echo "build-deps: missing include/$f" >&2; exit 1; }; done
for n in 8 7; do [ -f "$P/ffmpeg$n/include/libavcodec/avcodec.h" ] || { echo "build-deps: missing ffmpeg$n headers" >&2; exit 1; }; done
[ -f "$P/share/licenses/FFmpeg-LGPL-2.1.txt" ]
find "$P/share" -mindepth 1 -maxdepth 1 ! -name licenses -exec rm -rf {} +; rm -rf "$P/bin" "$P/lib/pkgconfig" "$P/lib/cmake"
( cd "$P" && find . -type f -o -type l | sort | tar -cf - -T - --owner=0 --group=0 --numeric-owner | zstd -T0 -19 -q -o "$ARCHIVE" )
ls -l "$ARCHIVE"; sha256sum "$ARCHIVE" | tee "$ARCHIVE.sha256"
echo "build-deps: OK $ARCHIVE"

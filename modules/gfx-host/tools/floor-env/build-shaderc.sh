#!/bin/sh
# tools/floor-env/build-shaderc.sh <src> <x86_64|aarch64> <prefix> [jobs]: libshaderc_shared.so.1 at the release floor.
# Run it inside the floor environment (floor.sh run ...). <src> holds the four source trees side by side: shaderc,
# glslang, spirv-tools, spirv-headers (the versions in README "Build"). The options are those of LAS Recomp's
# tools/linux/build_deps.sh: shaderc_shared only, SPIRV-Tools and glslang linked in statically. Installs
# <prefix>/lib/libshaderc_shared.so* and <prefix>/include/shaderc/. Build directory: <prefix>/build.
set -eu
S=$(cd "${1:?src}" && pwd); ARCH=${2:?arch}; P=${3:?prefix}; J=${4:-4}
mkdir -p "$P"; P=$(cd "$P" && pwd); W=$P/build
case $ARCH in
x86_64) X="-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++" ;;
aarch64)
    mkdir -p "$W"
    cat > "$W/aarch64.cmake" <<'EOF'
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_AR llvm-ar)
set(CMAKE_RANLIB llvm-ranlib)
set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-fuse-ld=lld")
set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu /usr/lib/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
EOF
    X="-DCMAKE_TOOLCHAIN_FILE=$W/aarch64.cmake" ;;
*) echo "build-shaderc.sh: arch x86_64 or aarch64" >&2; exit 2 ;;
esac
# shellcheck disable=SC2086
cmake -S "$S/shaderc" -B "$W" -G Ninja $X -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$P" -DCMAKE_INSTALL_LIBDIR=lib -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON \
  -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON -DENABLE_GLSLANG_BINARIES=OFF \
  -DSPIRV_TOOLS_BUILD_STATIC=ON -DBUILD_SHARED_LIBS=OFF -DSHADERC_ENABLE_WERROR_COMPILE=OFF -DSPIRV_WERROR=OFF \
  -DSHADERC_SPIRV_TOOLS_DIR="$S/spirv-tools" -DSHADERC_SPIRV_HEADERS_DIR="$S/spirv-headers" -DSHADERC_GLSLANG_DIR="$S/glslang"
ninja -C "$W" -j"$J" shaderc_shared
mkdir -p "$P/include/shaderc" "$P/lib"
cp "$S"/shaderc/libshaderc/include/shaderc/*.h "$P/include/shaderc/"
cp -P "$W"/libshaderc/libshaderc_shared.so* "$P/lib/"
echo "build-shaderc.sh: $P/lib/libshaderc_shared.so.1 ($ARCH)"

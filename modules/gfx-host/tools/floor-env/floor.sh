#!/bin/bash
# tools/floor-env/floor.sh: the release floor build environment (Containerfile next to this script).
#   floor.sh build              build the image (FLOOR_IMAGE, default gfxhost-floor235)
#   floor.sh run <cmd...>       run <cmd> in it, in the current directory, as the calling user
# The current directory and every directory in FLOOR_MOUNTS (space-separated, e.g. a DEPS prefix) are mounted at
# the same paths, read-write. Uses podman when it is installed, else docker (FLOOR_ENGINE overrides).
#   tools/floor-env/floor.sh run make DEPS=$PWD/../deps glibc-check
set -eu
here=$(cd "$(dirname "$0")" && pwd)
IMAGE=${FLOOR_IMAGE:-gfxhost-floor235}
ENGINE=${FLOOR_ENGINE:-$(command -v podman >/dev/null 2>&1 && echo podman || echo docker)}
cmd=${1:?usage: floor.sh build | run <cmd...>}; shift
case $cmd in
build)
    exec "$ENGINE" build -t "$IMAGE" -f "$here/Containerfile" "$here" ;;
run)
    [ $# -gt 0 ] || { echo "floor.sh run: no command" >&2; exit 2; }
    opts=(--rm --security-opt label=disable -e HOME=/tmp -e MAKEFLAGS -w "$PWD" -v "$PWD:$PWD")
    for m in ${FLOOR_MOUNTS:-}; do
        m=$(cd "$m" && pwd); opts+=(-v "$m:$m")
    done
    if [ "$(basename "$ENGINE")" = podman ]; then opts+=(--userns=keep-id); else opts+=(--user "$(id -u):$(id -g)"); fi
    exec "$ENGINE" run "${opts[@]}" "$IMAGE" "$@" ;;
*)
    echo "floor.sh: unknown command $cmd (build | run)" >&2; exit 2 ;;
esac

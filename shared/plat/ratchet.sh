#!/bin/sh
# shared/plat/ratchet.sh [--write] [module...]: the platform ratchet (research/winand-p2-design-20261214.md section 4).
# SPDX-License-Identifier: MIT
# Per library two counts, outside the allowed OS back ends (ratchet.tsv `allow` rows), tests, third_party/ and tools/:
#   ifdef   preprocessor lines that name an OS (_WIN32, __ANDROID__, __linux__, __APPLE__)
#   direct  calls of the OS primitives shared/plat provides (mmap, dlopen, clock_gettime, posix_spawn, ...)
# A count above its ratchet.tsv value FAILS (rc 1): use shared/plat (nxplat_*.h) or put the code in a back end. A count
# below it is fine and printed ("lower ratchet.tsv"); --write sets the tsv to the counts now (only ever lower them).
# Modules: sys-host gfx-host audio-host input-host guest-lifter core (default: every one present, so a module built
# alone checks itself). Run from anywhere; paths are relative to the tree top (this file's ../..).
set -u
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
tsv="$here/ratchet.tsv"
write=0
[ "${1:-}" = --write ] && { write=1; shift; }
dirs_of() {
    case "$1" in
    sys-host|gfx-host|audio-host|input-host|guest-lifter) echo "modules/$1" ;;
    core) echo "core/src core/include core/binders core/rt core/port" ;;
    *) return 1 ;;
    esac
}
mods="$*"
if [ -z "$mods" ]; then
    for m in sys-host gfx-host audio-host input-host guest-lifter core; do
        d=$(dirs_of "$m" | cut -d' ' -f1)
        [ -d "$top/$d" ] && mods="$mods $m"
    done
fi
IFDEF_RE='^[[:space:]]*#[[:space:]]*(if|ifdef|ifndef|elif)\b.*(_WIN32|__ANDROID__|__linux__|__APPLE__)'
DIRECT_RE='(^|[^A-Za-z0-9_.>])(mmap|munmap|mprotect|mremap|madvise|memfd_create|getpagesize|clock_gettime|clock_nanosleep|nanosleep|usleep|pthread_setname_np|pthread_setaffinity_np|pthread_getaffinity_np|sched_setaffinity|sched_getaffinity|gettid|dlopen|dlsym|dlclose|dlerror|dladdr|dlinfo|posix_spawnp?|waitpid|killpg|flock|setpriority|VirtualAlloc|VirtualFree|VirtualProtect|LoadLibraryA|LoadLibraryW|LoadLibraryExA|LoadLibraryExW|GetProcAddress|FreeLibrary|CreateProcessW|CreateProcessA|QueryPerformanceCounter)\('
allow_re=$(awk -F'\t' '$1=="allow"{printf "%s%s", (n++?"|":""), $2}' "$tsv")
files() {  # the counted files of one module
    for d in $(dirs_of "$1"); do
        [ -d "$top/$d" ] || continue
        (cd "$top" && find "$d" -type f \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.hpp' -o -name '*.cc' \) \
            -not -path '*/tests/*' -not -path '*/port-tests/*' -not -path '*/third_party/*' -not -path '*/tools/*' \
            -not -path '*/examples/*' -not -path '*/build/*' -not -name 't_*' -not -name 'test_*' -not -name '*_test.*')
    done | { if [ -n "$allow_re" ]; then grep -Ev "^($allow_re)\$"; else cat; fi; } | sort
}
count() {  # module kind -> number of matching lines (comment lines skipped)
    re=$IFDEF_RE
    [ "$2" = direct ] && re=$DIRECT_RE
    n=0
    for f in $(files "$1"); do
        c=$(grep -Ev '^[[:space:]]*(//|\*|/\*)' "$top/$f" | grep -Ec "$re")
        n=$((n + c))
    done
    echo $n
}
fail=0
new=$(mktemp)
grep -v -E '^(sys-host|gfx-host|audio-host|input-host|guest-lifter|core)	' "$tsv" > "$new"
for m in $mods; do
    for k in ifdef direct; do
        n=$(count "$m" "$k")
        want=$(awk -F'\t' -v m="$m" -v k="$k" '$1==m && $2==k {print $3}' "$tsv")
        if [ -z "$want" ]; then echo "plat-ratchet: $m $k = $n, no row in shared/plat/ratchet.tsv"; fail=1
        elif [ "$n" -gt "$want" ]; then
            echo "plat-ratchet: FAIL $m $k = $n > $want (use shared/plat nxplat_*.h, or keep the OS code in a back end); new lines:"
            for f in $(files "$m"); do
                re=$IFDEF_RE; [ "$k" = direct ] && re=$DIRECT_RE
                grep -nE "$re" "$top/$f" | grep -Ev ':[[:space:]]*(//|\*|/\*)' | sed "s|^|  $f:|" | head -5
            done | head -40
            fail=1
        elif [ "$n" -lt "$want" ]; then echo "plat-ratchet: $m $k = $n < $want: lower ratchet.tsv (shared/plat/ratchet.sh --write $m)"
        else echo "plat-ratchet: $m $k = $n (ok)"; fi
        printf '%s\t%s\t%s\n' "$m" "$k" "$n" >> "$new"
    done
done
if [ $write = 1 ]; then
    for m in sys-host gfx-host audio-host input-host guest-lifter core; do
        case " $mods " in *" $m "*) ;; *) awk -F'\t' -v m="$m" '$1==m' "$tsv" >> "$new" ;; esac
    done
    { grep -E '^(#|allow)' "$new"; grep -Ev '^(#|allow)' "$new" | sort; } > "$tsv.tmp" && mv "$tsv.tmp" "$tsv"
    echo "plat-ratchet: wrote $tsv"
fi
rm -f "$new"
exit $fail

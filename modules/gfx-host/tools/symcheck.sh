#!/bin/sh
# Check the defined global symbols of an gfx-host archive (gfxhost_* is the public API, gfxhost__*
# the internals).
# Usage: tools/symcheck.sh <archive|.so> [--dynamic] [--strict] [--api <header>... [--complete]] [--decl <header>...]
#                          [--like <archive>]
#   Prints the defined globals without the gfxhost_ / gfxhost__ prefix (for libgfxhost.a: the M1 work list).
#   --strict    exit 1 if there is any.
#   --api       the public names (gfxhost_ followed by anything but a second underscore) must be functions that one
#               of the headers declares with GFXHOST_API: a public-looking name no header declares (an internal one
#               such as gfxhost_vk__x, or an undocumented call) fails.
#   --complete  with --api: every function the headers declare must be defined in the archive too, so the
#               archive's public symbols are exactly the documented API.
#   --dynamic   a shared object: its exported symbols (nm -D) instead of the archive's globals. Any gfxhost__* export
#               fails, and with --strict any unprefixed one; so does a public one outside the version node GFXHOST_0.
#   --decl      headers whose functions are API without GFXHOST_API (the frozen stage-A headers): a public symbol
#               they declare is documented, and every function they declare must be defined.
#   --like      the public symbols must be exactly those of this archive (a .so built from its objects).
a=${1:?archive}; shift
strict=0; complete=0; dynamic=0; hdrs= decls= like= into=api
while [ $# -gt 0 ]; do
    case $1 in
    --strict) strict=1 ;;
    --complete) complete=1 ;;
    --dynamic) dynamic=1 ;;
    --api) into=api ;;
    --decl) into=decl ;;
    --like) like=$2; shift ;;
    *) if [ $into = decl ]; then decls="$decls $1"; else hdrs="$hdrs $1"; fi ;;
    esac
    shift
done
NM=${NM:-nm}
nmflags="-g --defined-only"
[ "$dynamic" = 1 ] && nmflags="-D --defined-only"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/symcheck.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
# shellcheck disable=SC2086
if ! "$NM" $nmflags "$a" > "$tmp/nm" 2>/dev/null; then
    echo "symcheck: $NM can't read $a" >&2; exit 2
fi
# (type A: a version node of the .so's version script, GFXHOST_0, not a symbol)
awk 'NF==3 && $2!="A"{print $3}' "$tmp/nm" | sed 's/@.*//' | sort -u > "$tmp/defined"
grep -v -E '^(gfxhost_|gfxhost__)' "$tmp/defined" > "$tmp/unprefixed"
n=$(wc -l < "$tmp/unprefixed")
cat "$tmp/unprefixed"
echo "symcheck: $a: $n unprefixed global symbol(s)" >&2
status=0
[ "$strict" = 1 ] && [ "$n" -gt 0 ] && status=1
grep -E '^gfxhost_[^_]' "$tmp/defined" > "$tmp/public"
if [ "$dynamic" = 1 ]; then
    internal=$(grep -E '^gfxhost__' "$tmp/defined")
    if [ -n "$internal" ]; then
        echo "symcheck: $a exports internal symbols (they should be hidden):" >&2
        printf '    %s\n' $internal >&2
        status=1
    fi
    # every public export in the version node of tools/libgfxhost.map (nm -D shows name@@NODE)
    unver=$(awk 'NF==3{print $3}' "$tmp/nm" | grep -E '^gfxhost_[^_]' | grep -v '@@GFXHOST_0$')
    if [ -n "$unver" ]; then
        echo "symcheck: $a exports public symbols outside the version node GFXHOST_0:" >&2
        printf '    %s\n' $unver >&2
        status=1
    fi
fi
: > "$tmp/decl"
if [ -n "$decls" ]; then
    # the stage-A headers: every function declaration named gfxhost_ (comments stripped)
    cat $decls | sed 's://.*::' | tr '\n' ' ' | sed 's:/\*[^*]*\*/::g; s/;/;\n/g' |
        grep -oE 'gfxhost_[A-Za-z0-9_]+[[:space:]]*\(' | sed 's/[[:space:]]*($//' | sort -u > "$tmp/decl"
    missing=$(comm -13 "$tmp/public" "$tmp/decl")
    if [ -n "$missing" ]; then
        echo "symcheck: $a: declared in$decls but not defined:" >&2
        printf '    %s\n' $missing >&2
        status=1
    fi
fi
if [ -n "$like" ]; then
    "$NM" -g --defined-only "$like" 2>/dev/null | awk 'NF==3{print $3}' | grep -E '^gfxhost_[^_]' | sort -u > "$tmp/like"
    diff=$(comm -3 "$tmp/public" "$tmp/like" | tr -d '\t')
    if [ -n "$diff" ]; then
        echo "symcheck: $a: public symbols differ from $like's:" >&2
        printf '    %s\n' $diff >&2
        status=1
    fi
fi
if [ -n "$hdrs$decls" ]; then
    # the documented API: the name of each GFXHOST_API declaration (the first gfxhost_ identifier followed by "(")
    cat $hdrs /dev/null | tr '\n' ' ' | sed 's/;/;\n/g' | grep -E '(^|[^A-Za-z0-9_])(GFXHOST_API|GFXHOST_FONT_API)[[:space:]]' |
        grep -oE 'gfxhost_[A-Za-z0-9_]+[[:space:]]*\(' | sed 's/[[:space:]]*($//' | sort -u > "$tmp/api0"
    sort -u "$tmp/api0" "$tmp/decl" > "$tmp/api"
    extra=$(comm -23 "$tmp/public" "$tmp/api")
    if [ -n "$extra" ]; then
        echo "symcheck: $a: public-looking symbols that no header declares (internal names are gfxhost__*):" >&2
        printf '    %s\n' $extra >&2
        status=1
    fi
    if [ "$complete" = 1 ]; then
        missing=$(comm -13 "$tmp/public" "$tmp/api0")
        if [ -n "$missing" ]; then
            echo "symcheck: $a: declared in$hdrs but not defined:" >&2
            printf '    %s\n' $missing >&2
            status=1
        fi
    fi
    echo "symcheck: $a: $(wc -l < "$tmp/public") public symbol(s), $(wc -l < "$tmp/api") declared" >&2
fi
exit $status

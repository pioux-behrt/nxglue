#!/bin/sh
# SPDX-License-Identifier: MIT
# Self-test of tools/variant_list_check.sh (make precheck): good lists pass, every kind of bad line fails.
set -u
here=$(cd "$(dirname "$0")" && pwd)
chk="$here/variant_list_check.sh"
t=$(mktemp -d "${TMPDIR:-/tmp}/vlcheck.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
G='G vs=bb42be32775fba9f fs=1f6c44531c44fab8 f=2 a=16,1022 s=8/0 c=25,3f:25 d=34 n=1 m=ff b=1 B=0005060000000000 k=0 t=2 p=1'
G2='G vs=bb42be32775fba9f fs=1f6c44531c44fab8 f=0 a= s= c= d=0 n=1 m=0 b=0 B= k=0 t=2 p=1'
C='C cs=0123456789abcdef l=64,1,1'
fail=0
want() {  # want <0|1> <name> <content>
    printf '%s' "$3" > "$t/$2.txt"
    sh "$chk" "$t/$2.txt" > "$t/$2.out" 2>&1
    rc=$?
    if [ "$1" = 0 ] && [ $rc -ne 0 ]; then echo "selftest FAIL: $2 should pass: $(cat "$t/$2.out")"; fail=1; fi
    if [ "$1" = 1 ] && [ $rc -eq 0 ]; then echo "selftest FAIL: $2 should fail"; fail=1; fi
}
cr=$(printf "\r")
nl='
'
want 0 good "# gfxhost-variants 1${nl}# title 0100abcd12345000${nl}# lib 0.2.3-dev.709+gcdbcdd768322${nl}${nl}$G${nl}$G2${nl}$C${nl}"
want 0 crlf "# gfxhost-variants 1${cr}${nl}$G${cr}${nl}"
want 1 nohead "$G${nl}"
want 1 version2 "# gfxhost-variants 2${nl}$G${nl}"
want 1 comment "# gfxhost-variants 1${nl}# made from the castle level${nl}$G${nl}"
want 1 name "# gfxhost-variants 1${nl}$G name=alRenderDepthOnly${nl}"
want 1 upper "# gfxhost-variants 1${nl}# title MarioStage${nl}"
want 1 code "# gfxhost-variants 1${nl}void main() { gl_Position = vec4(0); }${nl}"
want 1 zero "# gfxhost-variants 1${nl}C cs=0000000000000000 l=1,1,1${nl}"
want 1 shorthash "# gfxhost-variants 1${nl}C cs=123 l=1,1,1${nl}"
want 1 bin "# gfxhost-variants 1${nl}$(printf '\001\002')${nl}"
want 1 utf8 "# gfxhost-variants 1${nl}# title caf$(printf '\303\251')${nl}"
[ $fail -eq 0 ] && echo "variant_list_check selftest: ok"
exit $fail

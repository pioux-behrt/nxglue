#!/bin/bash
# The SDK make rule for NxgluePort.values (core/port CONTRACTS 6.6): runtime/values.tsv comes back byte-identical from
# nxglue_values_tsv, and a file over 64 KiB fails the build. Needs make, cc, od. SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")" && pwd); mk=$here/nxglue-sdk.mk
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; cd "$d" || exit 1
mkdir runtime
printf '# test\n#section game\nfov\tgameplay\trange\tField of view\t50..150\t100\tyes\thook\tA "q" \\ x %% y\n' > runtime/values.tsv
sed -n '/^NXGLUE_VALUES_TSV/,/^\t\$(CC)/p' "$mk" > rules.mk
grep -q NXGLUE_VALUES_OBJ rules.mk || { echo "FAIL values-embed: no rule in $mk"; exit 1; }
printf 'B := build\ninclude rules.mk\nall: $(NXGLUE_VALUES_OBJ)\n' > Makefile
make -s CC="${CC:-cc}" all || { echo "FAIL values-embed: make"; exit 1; }
printf '#include <stdio.h>\nextern const char nxglue_values_tsv[];\nint main(void){fputs(nxglue_values_tsv,stdout);return 0;}\n' > m.c
"${CC:-cc}" m.c build/gen/nxglue_values_tsv.o -o m && ./m | cmp -s - runtime/values.tsv || { echo "FAIL values-embed: text differs"; exit 1; }
head -c 70000 /dev/zero | tr '\0' '#' > runtime/values.tsv
if make -s CC="${CC:-cc}" all 2>/dev/null; then echo "FAIL values-embed: a 70000-byte table was accepted"; exit 1; fi
echo "PASS values-embed (byte-identical; over 64 KiB refused)"

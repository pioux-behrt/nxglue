# tests/fndiff/fd_extract.awk: cut the closure of the functions under test out of one lifted module (glgen output),
# so the lifted arm compiles a few functions instead of the whole module (research diffharness-20261201).
# SPDX-License-Identifier: MIT
#   pass 1 (mode=graph): awk -v mode=graph -f fd_extract.awk gen/*.c            -> "<fn> <file> <callee> ..." lines
#   pass 2 (mode=emit):  awk -v mode=emit -v keep=<file of fn names> -f fd_extract.awk <chunk.c>
#                        prints the chunk with the bodies of every function NOT in keep removed (declarations,
#                        includes and other top-level lines stay; callees outside keep become stubs, fndiff.sh).
# A lifted function is a top-level "void f_<name>(Cpu *c) {" ... "}" block (glgen's chunk layout).
function isdef(s) { return s ~ /^void f_[A-Za-z0-9_]+\(Cpu \*c\) \{$/ }
function fname(s,   t) { t = s; sub(/^void /, "", t); sub(/\(Cpu \*c\) \{$/, "", t); return t }
BEGIN {
    if (mode == "emit") { while ((getline l < keep) > 0) K[l] = 1 }
}
mode == "graph" {
    if (!inb && isdef($0)) { inb = 1; cur = fname($0); line = cur " " FILENAME; delete seen; next }
    if (inb) {
        if ($0 == "}") { print line; inb = 0; next }
        s = $0
        while (match(s, /f_[A-Za-z0-9_]+\(c\)/)) {
            n = substr(s, RSTART, RLENGTH - 3)
            if (n != cur && !(n in seen)) { seen[n] = 1; line = line " " n }
            s = substr(s, RSTART + RLENGTH)
        }
        s = $0
        while (match(s, /&?f_[A-Za-z0-9_]+[,} ;)]/)) {   # function pointers (jump tables, callbacks)
            n = substr(s, RSTART, RLENGTH - 1); sub(/^&/, "", n)
            if (n != cur && !(n in seen)) { seen[n] = 1; line = line " " n }
            s = substr(s, RSTART + RLENGTH)
        }
    }
    next
}
mode == "emit" {
    if (!inb && isdef($0)) { inb = 1; drop = !(fname($0) in K); if (!drop) print; next }
    if (inb) { if (!drop) print; if ($0 == "}") inb = 0; next }
    print
}

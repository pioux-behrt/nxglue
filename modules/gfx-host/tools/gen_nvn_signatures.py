#!/usr/bin/env python3
# Generate tests/data/nvn_signatures.tsv from the library's own NVN entry points (src/nvn/**/*.c, `NVN(name) {...}`):
# what each entry point reads and returns, as the scripted-guest helper (tests/util/nvnscript, CONTRACTS §8) needs to
# call it by name through gfxhost_proc. Derived from our MIT code only: no Nintendo header is read or needed.
#   python3 tools/gen_nvn_signatures.py > tests/data/nvn_signatures.tsv
# Columns:
#   name      the NVN entry point
#   x         integer / pointer argument registers read (max A(i) / AP(i) index + 1); args to x0..x(n-1)
#   v         float argument registers read (max AF(i) index + 1)
#   ptr       the x indexes used as pointers (AP(i), or the base of G() / HOST() / SET_HOST()), comma-separated
#   obj       bytes of the object at x0 the entry point touches through G(T, A(0), off) or HOST: max(off + sizeof T)
#   ret       x (RET), v (RETF), or - (none)
#   indirect  1 if the body passes the whole GfxhostArgs (c) to a helper, so x / v / obj are lower bounds
#   where     file:line
#   a32       AAPCS32 class of each integer argument, for an ILP32 (A32) guest's thunk (tools/gen_a32_thunks.py):
#             p pointer, w 32-bit word, s signed word (ptrdiff_t), D 64-bit integer (a register pair or stack dword).
#             Float arguments are the v column (s0..); results come back in r0 (r1 = the high half) or s0.
#             Derived from AP() / AD() / AS() reads and casts to 32-bit types. A body the derivation cannot see
#             through (a raw A(i) read, or a helper that takes the whole args view) carries a reviewed
#             `// a32: <class>` comment on its NVN line; "?" marks one that needs it (abi-check fails).
import os, re, sys

NARROW = r'\((?:u?int(?:8|16|32)_t|int|unsigned|bool|float|NVN\w+)\)\s*$'
POINTER = r'(?:G\([\w *]+,\s*|HOST\([\w *]+,\s*|SET_HOST\(|\w+_of\()$'


def raw_read(body, k):
    """True if the body reads A(k) other than through a 32-bit cast or as an object pointer."""
    for m in re.finditer(rf'\bA\({k}\)', body):
        pre = body[max(0, m.start() - 40):m.start()]
        if not (re.search(NARROW, pre) or re.search(POINTER, pre)):
            return True
    return False


def a32_class(name, body, line, n, ptr, indirect):
    derived = "".join("D" if re.search(rf'\bAD\({k}\)', body) else "s" if re.search(rf'\bAS\({k}\)', body)
                      else "p" if k in ptr else "w" for k in range(n))
    marked = re.search(r'//.*\ba32:\s*([pwsD]*)', line)
    if marked:
        cls = marked.group(1)
        for k, ch in enumerate(derived):
            if ch in "Ds" and (k >= len(cls) or cls[k] != ch):
                sys.exit(f"gen_nvn_signatures: {name}: a32 comment {cls} disagrees with the body ({derived})")
        return cls
    if indirect or any(derived[k] == "w" and raw_read(body, k) for k in range(n)):
        return "?"
    return derived

SIZES = {"uint8_t": 1, "int8_t": 1, "uint16_t": 2, "int16_t": 2, "uint32_t": 4, "int32_t": 4, "float": 4,
         "uint64_t": 8, "int64_t": 8, "double": 8, "uintptr_t": 8}
root = sys.argv[1] if len(sys.argv) > 1 else "src"
rows = []
for dp, _, fs in os.walk(root):
    for f in sorted(fs):
        if not f.endswith(".c"):
            continue
        path = os.path.join(dp, f)
        text = open(path, encoding="utf-8", errors="replace").read()
        # file-local accessor macros such as `#define TB(T, off) G(T, A(0), off)`: expand them to G()
        for mac, t, o, k in re.findall(r'^#define (\w+)\((\w+),\s*(\w+)\)\s+G\(\2,\s*A\((\d+)\),\s*\3\)', text, re.M):
            text = re.sub(r'\b' + mac + r'\(\s*([\w ]+?)\s*,', lambda m: f"G({m.group(1)}, A({k}),", text)
        # file-local object-like macros that read arguments, such as `#define SD ((T *)(AP(0) + 8))` or
        # `#define TEX HOST(NvnTexture, A(0))`: expand them in place, or the entry point's reads are not seen
        # (they were not: x was 0 for every SamplerBuilder / Texture / Window entry point that used one)
        for mac, defn in re.findall(r'^#define (\w+)[ \t]+([^\n]*\bA[PDSF]?\(\d+\)[^\n]*)$', text, re.M):
            text = re.sub(r'(?<!#define )\b' + mac + r'\b(?!\()', lambda m, d=defn.strip(): "(" + d + ")", text)
        for m in re.finditer(r'^NVN\((\w+)\)\s*\{', text, re.M):
            i, depth = m.end(), 1
            while depth and i < len(text):
                depth += {"{": 1, "}": -1}.get(text[i], 0)
                i += 1
            body = text[m.end():i - 1]
            nvn_line = text[m.start():text.find("\n", m.start())]
            body_nc = re.sub(r'//[^\n]*|/\*.*?\*/', '', body, flags=re.S)
            xs = [int(k) for k in re.findall(r'\bA[PDS]?\((\d+)\)', body_nc)]
            vs = [int(k) for k in re.findall(r'\bAF\((\d+)\)', body_nc)]
            ptr = set(int(k) for k in re.findall(r'\bAP\((\d+)\)', body_nc))
            obj = 0
            for T, base, off in re.findall(r'\bG\(\s*([\w ]+?)\s*,\s*A\((\d+)\)\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*\)', body_nc):
                ptr.add(int(base))
                if base == "0":
                    obj = max(obj, int(off, 0) + SIZES.get(T.strip(), 8))
            for base in re.findall(r'\b(?:SET_)?HOST\(\s*[\w *]*,?\s*A\((\d+)\)', body_nc):
                ptr.add(int(base))
                if base == "0":
                    obj = max(obj, 8)
            ret = "x" if re.search(r'\bRET\(', body_nc) else "v" if re.search(r'\bRETF\(', body_nc) else "-"
            indirect = 1 if re.search(r'\w\s*\(\s*c\s*[,)]', body_nc) else 0
            line = text.count("\n", 0, m.start()) + 1
            nx = max(xs) + 1 if xs else 0
            rows.append((m.group(1), nx, max(vs) + 1 if vs else 0,
                         ",".join(map(str, sorted(ptr))) or "-", obj, ret, indirect,
                         f"{os.path.relpath(path, os.path.dirname(root) or '.')}:{line}",
                         a32_class(m.group(1), body_nc, nvn_line, nx, ptr, indirect) or "-"))
        # PLAIN(name, op) in cmdbuf.c: an entry point that records its whole args view (a helper, so indirect)
        for m in re.finditer(r'^PLAIN\((\w+),[^\n]*', text, re.M):
            line = text.count("\n", 0, m.start()) + 1
            rows.append((m.group(1), 0, 0, "-", 0, "-", 1,
                         f"{os.path.relpath(path, os.path.dirname(root) or '.')}:{line}",
                         a32_class(m.group(1), "", m.group(0), 0, set(), 1) or "-"))
rows.sort()
print("# NVN entry points of this library, derived from src/nvn by tools/gen_nvn_signatures.py; do not edit.")
print("# Our code's view of each call (what it reads and returns), not Nintendo's declarations. CONTRACTS §8.")
print("name\tx\tv\tptr\tobj\tret\tindirect\twhere\ta32")
for r in rows:
    print("\t".join(map(str, r)))
print(f"{len(rows)} entry points", file=sys.stderr)

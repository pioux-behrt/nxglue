# xxHash 0.8.3 (vendored)

`xxhash.h` and `LICENSE` from xxHash 0.8.3 (Yann Collet, BSD 2-Clause), unmodified. Used header-only
(`XXH_INLINE_ALL`) for `GFXHOST_TEXKEY_V1` (XXH3-64), the fallback game id (XXH3-128) and the cache's 128-bit
content keys (DESIGN §19, CONTRACTS §5.2). Today only `tools/hashvec.c` uses it; the library will in M1b.

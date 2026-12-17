// f20_crypto: AES, SHA-1, SHA-256 and 64-bit polynomial multiply (coverage of 12-16).
// Our own code; no game bytes. SPDX-License-Identifier: MIT
.arch armv8-a+crypto
.include "nso.inc"
NSO_HEAD
cr_aes:
    aese v0.16b, v1.16b
    aesmc v2.16b, v0.16b
    aesd v3.16b, v4.16b
    aesimc v5.16b, v3.16b
    ret
cr_sha1:
    sha1c q0, s1, v2.4s
    sha1p q3, s4, v5.4s
    sha1m q6, s7, v8.4s
    sha1su0 v9.4s, v10.4s, v11.4s
    sha1h s12, s13
    sha1su1 v14.4s, v15.4s
    ret
cr_sha256:
    sha256h q0, q1, v2.4s
    sha256h2 q3, q4, v5.4s
    sha256su1 v6.4s, v7.4s, v8.4s
    sha256su0 v9.4s, v10.4s
    ret
cr_pmull:
    pmull v0.1q, v1.1d, v2.1d
    pmull2 v3.1q, v4.2d, v5.2d
    ret
NSO_RO
NSO_EH_BEGIN
EH cr_aes
EH cr_sha1
EH cr_sha256
EH cr_pmull
NSO_END

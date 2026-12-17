// fn-difftest fixture (our own code): loops and libc-shaped bodies (byte copy, byte fill, string length, byte
// compare, word sums with a carry chain, a bit loop, nested loops, a q-register copy, CRC32 over bytes). Counts are masked small.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
.arch_extension crc
copy_bytes:                 // memcpy(x0, x1, x2 & 255), returns x0
    and x2, x2, #255
    mov x3, x0
    cbz x2, 2f
1:  ldrb w4, [x1], #1
    strb w4, [x3], #1
    subs x2, x2, #1
    b.ne 1b
2:  ret
fill_bytes:                 // memset(x0, w1, x2 & 127)
    and x2, x2, #127
    add x3, x0, x2
1:  cmp x0, x3
    b.hs 2f
    strb w1, [x0], #1
    b 1b
2:  ret
str_len:                    // strlen(x0), at most 4096
    mov x2, x0
    add x3, x0, #4096
1:  cmp x2, x3
    b.eq 2f
    ldrb w1, [x2], #1
    cbnz w1, 1b
    sub x2, x2, #1
2:  sub x0, x2, x0
    ret
mem_cmp:                    // memcmp(x0, x1, x2 & 63) sign
    and x2, x2, #63
    mov x5, #0
1:  cbz x2, 2f
    ldrb w3, [x0], #1
    ldrb w4, [x1], #1
    sub x2, x2, #1
    subs w5, w3, w4
    b.eq 1b
2:  sxtw x0, w5
    ret
sum_pairs:                  // 128-bit sum of (x1 & 31) word pairs at x0
    and x1, x1, #31
    mov x2, #0
    mov x3, #0
1:  cbz x1, 2f
    ldp x4, x5, [x0], #16
    adds x2, x2, x4
    adc x3, x3, xzr
    adds x2, x2, x5
    adc x3, x3, xzr
    sub x1, x1, #1
    b 1b
2:  mov x0, x2
    mov x1, x3
    ret
bit_loop:                   // CRC-like shift/xor over 64 bits of x0
    mov x2, #64
    mov x3, #0
1:  tbz x0, #0, 3f
    eor x3, x3, x1
3:  ror x3, x3, #1
    lsr x0, x0, #1
    subs x2, x2, #1
    b.ne 1b
    mov x0, x3
    ret
nested:                     // sum over i < (x0 & 7), j < (x1 & 7) of i * j + x2
    and x0, x0, #7
    and x1, x1, #7
    mov x4, #0
    mov x5, #0
1:  cmp x5, x0
    b.ge 4f
    mov x6, #0
2:  cmp x6, x1
    b.ge 3f
    madd x4, x5, x6, x4
    add x4, x4, x2
    add x6, x6, #1
    b 2b
3:  add x5, x5, #1
    b 1b
4:  mov x0, x4
    ret
copy_q:                     // (x2 & 7) 32-byte blocks from x1 to x0 through q registers
    and x2, x2, #7
1:  cbz x2, 2f
    ldp q0, q1, [x1], #32
    stp q0, q1, [x0], #32
    sub x2, x2, #1
    b 1b
2:  ret
crc_bytes:                  // CRC32 / CRC32C of (x1 & 63) bytes at x0 from seed w2: Rd == Rn (the usual compiler form),
    and x1, x1, #63         // then Rd == Rm and three distinct registers; returns w0, w1, w2
    mov w9, w2
    mov w11, w2
    cbz x1, 2f
1:  ldrb w8, [x0], #1
    crc32b w9, w9, w8
    crc32cb w11, w11, w8
    subs x1, x1, #1
    b.ne 1b
2:  mov x4, x9
    crc32x w4, w11, x4      // Rd == Rm
    crc32cw w5, w9, w11     // distinct
    crc32h w9, w9, w9       // Rd == Rn == Rm
    mov w0, w9
    mov w1, w4
    mov w2, w5
    ret
NSO_RO
NSO_EH_BEGIN
EH copy_bytes
EH fill_bytes
EH str_len
EH mem_cmp
EH sum_pairs
EH bit_loop
EH nested
EH copy_q
EH crc_bytes
NSO_END

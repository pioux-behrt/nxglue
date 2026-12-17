// SPDX-License-Identifier: MIT
// gfx-host PICA200: the GX memory engines on the CPU (memory fill, display transfer, texture copy).
// Design after zakuro-gpu lib.rs memory_fill / display_transfer / texture_copy (MIT, (c) 2026 fearkov); the texture
// copy keeps separate input and output line cursors.
#include "pica.h"

static void pattern_fill(uint8_t *dst, uint32_t len, const uint8_t *pat, uint32_t plen)
{
    uint32_t first = plen < len ? plen : len;
    memcpy(dst, pat, first);
    uint32_t done = first;
    while (done < len) {  // doubling copies
        uint32_t more = done < len - done ? done : len - done;
        memcpy(dst + done, dst, more);
        done += more;
    }
}

GFXHOST_PICA_API void gfxhost_pica_memory_fill(gfxhost_pica *p, uint32_t start, uint32_t end, uint32_t value,
                                               uint32_t width)
{
    if (!p || end <= start)
        return;
    pica_flush_immediate(p);
    uint32_t len = end - start, plen = (width == 2 || width == 3) ? width : 4;
    p->stats.fills++;
    if (p->sink.fill && p->sink.fill(p->sink.user, start, end, value, plen))
        return;
    if (p->sink.sync)
        p->sink.sync(p->sink.user, start, len, 1);
    uint8_t pat[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    uint8_t *s = p->mem.span ? p->mem.span(p->mem.user, start, len) : NULL;
    if (s) {
        pattern_fill(s, len, pat, plen);
    } else {
        uint8_t *buf = pica_scratch(p, len);
        if (!buf)
            return;
        pattern_fill(buf, len, pat, plen);
        p->mem.write(p->mem.user, start, buf, len);
    }
    if (p->sink.wrote)
        p->sink.wrote(p->sink.user, start, len);
}

GFXHOST_PICA_API void gfxhost_pica_display_transfer(gfxhost_pica *p, uint32_t in_paddr, uint32_t out_paddr,
                                                    uint32_t in_dims, uint32_t out_dims, uint32_t flags)
{
    if (!p)
        return;
    pica_flush_immediate(p);
    p->stats.transfers++;
    if (p->sink.transfer && p->sink.transfer(p->sink.user, in_paddr, out_paddr, in_dims, out_dims, flags))
        return;
    uint32_t in_w = in_dims & 0xFFFF, in_h = in_dims >> 16;
    int flip = flags & 1, in_linear = (flags >> 1) & 1, crop = (flags >> 2) & 1;
    int out_tiled = in_linear != ((flags >> 5) & 1);
    uint32_t in_cf = pica_cf_from_raw((flags >> 8) & 7), out_cf = pica_cf_from_raw((flags >> 12) & 7);
    uint32_t down = (flags >> 24) & 3, sx = down ? 2 : 1, sy = down == 2 ? 2 : 1;
    uint32_t in_bpp = pica_cf_bpp(in_cf), out_bpp = pica_cf_bpp(out_cf);
    // the output's size counts input pixels; a downscale shrinks it
    uint32_t out_w = (out_dims & 0xFFFF) / sx, out_h = (out_dims >> 16) / sy;
    uint32_t cw = out_w < in_w / sx ? out_w : in_w / sx, ch = out_h < in_h / sy ? out_h : in_h / sy;
    // flipped and cropped, the output starts as many bytes later as the cropped-off line parts take, all but the
    // last line's (titles hand over their framebuffers that much earlier)
    if (flip && crop) {
        uint32_t ow = out_dims & 0xFFFF;
        uint32_t cut = in_w > ow ? in_w - ow : 0;
        out_paddr += cut * (out_h ? out_h - 1 : 0) * out_bpp;
    }
    if (!cw || !ch)
        return;
    uint32_t in_len = in_w * in_h * in_bpp, out_len = out_w * out_h * out_bpp;
    if (p->sink.sync) {
        p->sink.sync(p->sink.user, in_paddr, in_len, 0);
        p->sink.sync(p->sink.user, out_paddr, out_len, 1);
    }
    uint8_t *buf = pica_scratch(p, in_len + out_len);
    if (!buf)
        return;
    uint8_t *in = buf, *out = buf + in_len;
    pica_mem_read(&p->mem, in_paddr, in, in_len);
    pica_mem_read(&p->mem, out_paddr, out, out_len);  // keeps what lies outside the copied rectangle
    for (uint32_t y = 0; y < ch; y++) {
        uint32_t oy = flip ? out_h - 1 - y : y;
        for (uint32_t x = 0; x < cw; x++) {
            uint32_t dst = out_tiled ? pica_tiled_offset(x, oy, out_w, out_bpp) : (oy * out_w + x) * out_bpp;
            if (dst + out_bpp > out_len)
                continue;
            uint32_t sum[4] = {0, 0, 0, 0}, cnt = 0;
            for (uint32_t dy = 0; dy < sy; dy++)
                for (uint32_t dx = 0; dx < sx; dx++) {
                    uint32_t ix = x * sx + dx, iy = y * sy + dy;
                    uint32_t src = in_linear ? (iy * in_w + ix) * in_bpp : pica_tiled_offset(ix, iy, in_w, in_bpp);
                    if (src + in_bpp > in_len)
                        continue;
                    uint8_t px[4];
                    pica_cf_decode(in_cf, in + src, px);
                    for (int c = 0; c < 4; c++)
                        sum[c] += px[c];
                    cnt++;
                }
            if (!cnt)
                continue;
            uint8_t px[4];
            for (int c = 0; c < 4; c++)
                px[c] = (uint8_t)((sum[c] + cnt / 2) / cnt);
            pica_cf_encode(out_cf, px, out + dst);
        }
    }
    pica_mem_write(&p->mem, out_paddr, out, out_len);
    if (p->sink.wrote)
        p->sink.wrote(p->sink.user, out_paddr, out_len);
}

GFXHOST_PICA_API void gfxhost_pica_texture_copy(gfxhost_pica *p, uint32_t in_paddr, uint32_t out_paddr, uint32_t size,
                                                uint32_t in_gap, uint32_t out_gap)
{
    if (!p || !size)
        return;
    pica_flush_immediate(p);
    p->stats.copies++;
    uint32_t iw = (in_gap & 0xFFFF) * 16, ig = (in_gap >> 16) * 16;
    uint32_t ow = (out_gap & 0xFFFF) * 16, og = (out_gap >> 16) * 16;
    if (!iw) { iw = size; ig = 0; }  // width 0: one contiguous run
    if (!ow) { ow = size; og = 0; }
    // the spans read and written, lines and the gaps between them
    uint32_t in_span = size + (size - 1) / iw * ig, out_span = size + (size - 1) / ow * og;
    if (p->sink.sync) {
        p->sink.sync(p->sink.user, in_paddr, in_span, 0);
        p->sink.sync(p->sink.user, out_paddr, out_span, 1);
    }
    uint8_t *buf = pica_scratch(p, size);
    if (!buf)
        return;
    // gather the input lines, then scatter into the output lines
    for (uint32_t done = 0, at = in_paddr; done < size;) {
        uint32_t n = size - done < iw ? size - done : iw;
        pica_mem_read(&p->mem, at, buf + done, n);
        done += n;
        at += iw + ig;
    }
    for (uint32_t done = 0, at = out_paddr; done < size;) {
        uint32_t n = size - done < ow ? size - done : ow;
        pica_mem_write(&p->mem, at, buf + done, n);
        done += n;
        at += ow + og;
    }
    if (p->sink.wrote)
        p->sink.wrote(p->sink.user, out_paddr, out_span);
}

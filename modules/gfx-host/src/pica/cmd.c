// SPDX-License-Identifier: MIT
// gfx-host PICA200: command list processor, register file, shader unit uploads, lookup tables, fixed and
// immediate-mode attributes, external (LCD) registers. Design after zakuro-gpu lib.rs (MIT, (c) 2026 fearkov).
#include <stdlib.h>

#include "pica.h"

// ---- memory -----------------------------------------------------------------------------------------------------
void pica_mem_read(const gfxhost_pica_mem *m, uint32_t paddr, void *dst, uint32_t len)
{
    if (!len)
        return;
    uint8_t *s = m->span ? m->span(m->user, paddr, len) : NULL;
    if (s)
        memcpy(dst, s, len);
    else
        m->read(m->user, paddr, dst, len);
}

void pica_mem_write(const gfxhost_pica_mem *m, uint32_t paddr, const void *src, uint32_t len)
{
    if (!len)
        return;
    uint8_t *s = m->span ? m->span(m->user, paddr, len) : NULL;
    if (s)
        memmove(s, src, len);
    else
        m->write(m->user, paddr, src, len);
}

uint8_t *pica_scratch(gfxhost_pica *p, uint32_t len)
{
    if (len > p->scratch_cap) {
        uint8_t *n = realloc(p->scratch, len);
        if (!n)
            return NULL;
        p->scratch = n;
        p->scratch_cap = len;
    }
    return p->scratch;
}

// ---- create -----------------------------------------------------------------------------------------------------
GFXHOST_PICA_API gfxhost_pica *gfxhost_pica_create(const gfxhost_pica_desc *desc)
{
    if (!desc || desc->size < sizeof(gfxhost_pica_desc) || desc->mem.size < sizeof(gfxhost_pica_mem) ||
        !desc->mem.read || !desc->mem.write)
        return NULL;
    gfxhost_pica *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->mem = desc->mem;
    return p;
}

GFXHOST_PICA_API void gfxhost_pica_destroy(gfxhost_pica *p)
{
    if (!p)
        return;
    if (p->sink.release) {   // (G4) the library renderer attached by gfxhost_pica_renderer
        pica_sink s = p->sink;
        memset(&p->sink, 0, sizeof p->sink);
        s.release(s.user);
    }
    free(p->words);
    free(p->imm);
    free(p->scratch);
    free(p);
}

void pica_set_sink(gfxhost_pica *p, const pica_sink *sink)
{
    if (sink)
        p->sink = *sink;
    else
        memset(&p->sink, 0, sizeof p->sink);
}

GFXHOST_PICA_API void gfxhost_pica_sync(gfxhost_pica *p, uint32_t paddr, uint32_t len, int write)
{
    if (p && p->sink.sync && len)
        p->sink.sync(p->sink.user, paddr, len, write != 0);
}

GFXHOST_PICA_API void gfxhost_pica_get_stats(const gfxhost_pica *p, gfxhost_pica_stats *out)
{
    if (!p || !out || out->size < sizeof(uint32_t))
        return;
    uint32_t n = out->size < sizeof *out ? out->size : (uint32_t)sizeof *out;
    gfxhost_pica_stats s = p->stats;
    s.size = out->size;
    memcpy(out, &s, n);
}

// ---- external registers -----------------------------------------------------------------------------------------
static void lcd_write(gfxhost_pica *p, uint32_t byte, uint32_t value)
{
    for (int screen = 0; screen < 2; screen++) {
        uint32_t base = screen ? PICA_EXT_LCD_BOTTOM : PICA_EXT_LCD_TOP;
        if (byte < base || byte >= base + 0x100)
            continue;
        pica_lcd *l = &p->lcd[screen];
        switch (byte - base) {
        case PICA_LCD_FB_A_LEFT: l->a_left = value; break;
        case PICA_LCD_FB_A_RIGHT: l->a_right = value; break;
        case PICA_LCD_FB_B_LEFT: l->b_left = value; break;
        case PICA_LCD_FB_B_RIGHT: l->b_right = value; break;
        case PICA_LCD_FB_FORMAT: l->format = value; break;
        case PICA_LCD_FB_STRIDE: l->stride = value; break;
        case PICA_LCD_FB_SELECT: l->active = value & 1; break;
        default: break;
        }
    }
}

static int ext_index(uint32_t gsp_offset, uint32_t *index)
{
    if (gsp_offset < 0x400000)
        return 0;
    uint32_t i = (gsp_offset - 0x400000) / 4;
    if (i >= PICA_EXT_WORDS)
        return 0;
    *index = i;
    return 1;
}

GFXHOST_PICA_API void gfxhost_pica_write_ext(gfxhost_pica *p, uint32_t gsp_offset, uint32_t value)
{
    uint32_t i;
    if (!p || !ext_index(gsp_offset, &i))
        return;
    p->ext[i] = value;
    lcd_write(p, i * 4, value);
}

GFXHOST_PICA_API uint32_t gfxhost_pica_read_ext(const gfxhost_pica *p, uint32_t gsp_offset)
{
    uint32_t i;
    return p && ext_index(gsp_offset, &i) ? p->ext[i] : 0;
}

GFXHOST_PICA_API void gfxhost_pica_set_framebuffer(gfxhost_pica *p, uint32_t screen, uint32_t active, uint32_t left,
                                                   uint32_t right, uint32_t stride, uint32_t format)
{
    if (!p || screen > 1)
        return;
    uint32_t base = screen ? PICA_EXT_LCD_BOTTOM : PICA_EXT_LCD_TOP;
    uint32_t lo = active ? PICA_LCD_FB_B_LEFT : PICA_LCD_FB_A_LEFT, ro = active ? PICA_LCD_FB_B_RIGHT : PICA_LCD_FB_A_RIGHT;
    const uint32_t off[5] = {lo, ro, PICA_LCD_FB_STRIDE, PICA_LCD_FB_FORMAT, PICA_LCD_FB_SELECT};
    const uint32_t val[5] = {left, right, stride, format, active};
    for (int k = 0; k < 5; k++) {
        p->ext[(base + off[k]) / 4] = val[k];
        lcd_write(p, base + off[k], val[k]);
    }
}

GFXHOST_PICA_API int gfxhost_pica_framebuffer(const gfxhost_pica *p, uint32_t screen, gfxhost_pica_fb *out)
{
    if (!p || !out || screen > 1)
        return -1;
    const pica_lcd *l = &p->lcd[screen];
    out->active = l->active;
    out->left = l->active ? l->b_left : l->a_left;
    out->right = l->active ? l->b_right : l->a_right;
    out->stride = l->stride;
    out->format = l->format;
    return 0;
}

// ---- shader units -----------------------------------------------------------------------------------------------
static void unit_float_index(pica_unit *u, uint32_t raw)
{
    u->f_index = raw & 0x7F;
    u->f_comp = 0;
    u->f_wide = (raw >> 31) & 1;
}

static void unit_float_word(pica_unit *u, uint32_t word)
{
    uint32_t need = u->f_wide ? 4 : 3;
    if (u->f_comp < 4)
        u->f_stage[u->f_comp] = word;
    if (++u->f_comp < need)
        return;
    u->f_comp = 0;
    float v[4];
    if (u->f_wide) {  // four singles, w first
        for (int k = 0; k < 4; k++)
            memcpy(&v[k], &u->f_stage[3 - k], 4);
    } else {
        pica_unpack_f24x4(u->f_stage, v);
    }
    if (u->f_index < PICA_FLOAT_UNIFORMS) {
        if (memcmp(u->f[u->f_index], v, sizeof v)) {
            memcpy(u->f[u->f_index], v, sizeof v);
            u->uniform_gen++;
        }
    }
    u->f_index++;
}

static void unit_code_word(pica_unit *u, uint32_t word)
{
    if (u->code_at < PICA_PROGRAM_WORDS) {
        if (u->code[u->code_at] != word) {
            u->code[u->code_at] = word;
            u->code_gen++;
        }
        u->code_at++;
    }
}

static void unit_desc_word(pica_unit *u, uint32_t word)
{
    if (u->desc_at < PICA_DESC_WORDS) {
        if (u->desc[u->desc_at] != word) {
            u->desc[u->desc_at] = word;
            u->code_gen++;
        }
        u->desc_at++;
    }
}

// a write to a unit's block at offset (value already merged with the byte mask)
static void unit_write(pica_unit *u, uint32_t off, uint32_t value)
{
    if (off == PICA_SH_BOOL) {
        if (u->b != (uint16_t)value)
            u->uniform_gen++;
        u->b = (uint16_t)value;
    } else if (off >= PICA_SH_INT && off <= PICA_SH_INT + 3) {
        uint8_t *iv = u->i[off - PICA_SH_INT];
        uint8_t n[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
        if (memcmp(iv, n, 4))
            u->uniform_gen++;
        memcpy(iv, n, 4);
    } else if (off == PICA_SH_ENTRY) {
        u->entry = value & (PICA_PROGRAM_WORDS - 1);
    } else if (off == PICA_SH_UNIFORM_INDEX) {
        unit_float_index(u, value);
    } else if (off >= PICA_SH_UNIFORM_DATA && off <= PICA_SH_UNIFORM_DATA + 7) {
        unit_float_word(u, value);
    } else if (off == PICA_SH_PROGRAM_INDEX) {
        u->code_at = value & (PICA_PROGRAM_WORDS - 1);
    } else if (off >= PICA_SH_PROGRAM_DATA && off <= PICA_SH_PROGRAM_DATA + 7) {
        unit_code_word(u, value);
    } else if (off == PICA_SH_DESC_INDEX) {
        u->desc_at = value & (PICA_DESC_WORDS - 1);
    } else if (off >= PICA_SH_DESC_DATA && off <= PICA_SH_DESC_DATA + 7) {
        unit_desc_word(u, value);
    }
}

// whether a vertex-unit write at offset also goes to the geometry unit (the program and its descriptors, while the
// geometry unit is not configured on its own: GPUREG_VSH_COM_MODE bit 0 clear)
static int mirrors_to_gs(uint32_t off)
{
    return (off >= PICA_SH_PROGRAM_INDEX && off <= PICA_SH_PROGRAM_DATA + 7) ||
           (off >= PICA_SH_DESC_INDEX && off <= PICA_SH_DESC_DATA + 7);
}

// ---- immediate mode and draws -----------------------------------------------------------------------------------
static uint32_t topology(const uint32_t *regs) { return (regs[PICA_REG_PRIMITIVE_CONFIG] >> 8) & 3; }

static void draw_out(gfxhost_pica *p, uint32_t kind, uint32_t count)
{
    p->stats.draws++;
    p->stats.vertices += count;
    if (!p->sink.draw)
        return;
    pica_draw d = {
        .regs = p->regs, .vs = &p->vs, .gs = &p->gs, .fixed = (const pica_vec4 *)p->fixed, .kind = kind,
        .count = count, .topology = topology(p->regs),
        .imm = kind == PICA_DRAW_IMMEDIATE ? (const pica_vec4 (*)[PICA_INPUTS])p->imm : NULL,
    };
    p->sink.draw(p->sink.user, p, &d);
}

void pica_flush_immediate(gfxhost_pica *p)
{
    if (!p->imm_count)
        return;
    draw_out(p, PICA_DRAW_IMMEDIATE, p->imm_count);
    p->imm_count = 0;
}

static void imm_push(gfxhost_pica *p)
{
    if (p->imm_count == p->imm_cap) {
        uint32_t cap = p->imm_cap ? p->imm_cap * 2 : 64;
        if (cap > PICA_MAX_DRAW_VERTICES) {  // a runaway stream: draw what is there and start again
            pica_flush_immediate(p);
            cap = p->imm_cap;
        }
        if (cap != p->imm_cap) {
            void *n = realloc(p->imm, (size_t)cap * sizeof *p->imm);
            if (!n)
                return;
            p->imm = n;
            p->imm_cap = cap;
        }
    }
    memcpy(p->imm[p->imm_count++], p->imm_attr, sizeof p->imm_attr);
}

static void fixed_word(gfxhost_pica *p, uint32_t value)
{
    p->fixed_stage[p->fixed_words++] = value;
    if (p->fixed_words < 3)
        return;
    p->fixed_words = 0;
    float v[4];
    pica_unpack_f24x4(p->fixed_stage, v);
    uint32_t index = p->regs[PICA_REG_FIXED_ATTR_INDEX] & 0xF;
    if (index < 15) {
        memcpy(p->fixed[index], v, sizeof v);
        // the index moves on, so consecutive attributes go in one burst
        p->regs[PICA_REG_FIXED_ATTR_INDEX] = (p->regs[PICA_REG_FIXED_ATTR_INDEX] & ~0xFu) | (index + 1);
        return;
    }
    // index 15: immediate mode, attributes in order, the last one finishes a vertex
    uint32_t last = p->regs[PICA_REG_VS_NUM_ATTR] & 0xF;
    memcpy(p->imm_attr[p->imm_next], v, sizeof v);
    if (p->imm_next < last) {
        p->imm_next++;
    } else {
        p->imm_next = 0;
        imm_push(p);
    }
}

// ---- register writes ----------------------------------------------------------------------------------------------
static inline uint32_t byte_mask(uint32_t mask)
{
    return (mask & 1 ? 0xFFu : 0) | (mask & 2 ? 0xFF00u : 0) | (mask & 4 ? 0xFF0000u : 0) | (mask & 8 ? 0xFF000000u : 0);
}

void pica_write_reg(gfxhost_pica *p, uint32_t reg, uint32_t value, uint32_t mask)
{
    if (reg >= PICA_REGS)
        return;
    // immediate-mode vertices draw with the state they were sent under
    if (reg < PICA_REG_FIXED_ATTR_DATA || reg > PICA_REG_FIXED_ATTR_DATA + 2)
        pica_flush_immediate(p);
    uint32_t bits = byte_mask(mask);
    uint32_t v = (p->regs[reg] & ~bits) | (value & bits);
    p->regs[reg] = v;

    switch (reg) {
    case PICA_REG_DRAW_ARRAYS:
    case PICA_REG_DRAW_ELEMENTS: {
        uint32_t count = p->regs[PICA_REG_VERTEX_COUNT];
        if (count && count <= PICA_MAX_DRAW_VERTICES)
            draw_out(p, reg == PICA_REG_DRAW_ELEMENTS ? PICA_DRAW_ELEMENTS : PICA_DRAW_ARRAYS, count);
        else
            p->stats.draws++;
        return;
    }
    case PICA_REG_CMDBUF_JUMP0:
    case PICA_REG_CMDBUF_JUMP1: {
        uint32_t ch = reg - PICA_REG_CMDBUF_JUMP0;
        p->jump_size = (p->regs[PICA_REG_CMDBUF_SIZE0 + ch] & 0x1FFFFF) * 8;
        p->jump_addr = (p->regs[PICA_REG_CMDBUF_ADDR0 + ch] & 0x1FFFFFFF) * 8;
        p->jump_pending = 1;
        return;
    }
    case PICA_REG_FIXED_ATTR_INDEX:
        p->fixed_words = 0;
        p->imm_next = 0;
        return;
    case PICA_REG_FIXED_ATTR_DATA:
    case PICA_REG_FIXED_ATTR_DATA + 1:
    case PICA_REG_FIXED_ATTR_DATA + 2:
        fixed_word(p, v);
        return;
    default:
        break;
    }
    if (reg >= PICA_REG_LIGHT_DATA && reg <= PICA_REG_LIGHT_DATA + 7) {
        uint32_t idx = p->regs[PICA_REG_LIGHT_INDEX], e = idx & 0xFF, t = (idx >> 8) & 0x1F;
        if (t < PICA_LIGHT_TABLES && p->light[t][e] != v) {
            p->light[t][e] = v;
            p->light_gen++;
        }
        p->regs[PICA_REG_LIGHT_INDEX] = (idx & ~0xFFu) | ((e + 1) & 0xFF);
    } else if (reg >= PICA_REG_PROCTEX_DATA && reg <= PICA_REG_PROCTEX_DATA + 7) {
        uint32_t idx = p->regs[PICA_REG_PROCTEX_INDEX], e = idx & 0xFF, t = (idx >> 8) & 0xF;
        if (t < PICA_PROCTEX_TABLES && p->proctex[t][e] != v) {
            p->proctex[t][e] = v;
            p->proctex_gen++;
        }
        p->regs[PICA_REG_PROCTEX_INDEX] = (idx & ~0xFFu) | ((e + 1) & 0xFF);
    } else if (reg >= PICA_REG_FOG_DATA && reg <= PICA_REG_FOG_DATA + 7) {
        uint32_t idx = p->regs[PICA_REG_FOG_INDEX], e = idx % PICA_FOG_ENTRIES;
        if (p->fog[e] != v) {
            p->fog[e] = v;
            p->fog_gen++;
        }
        p->regs[PICA_REG_FOG_INDEX] = idx + 1;
    } else if (reg >= PICA_REG_GS_BLOCK && reg < PICA_REG_GS_BLOCK + PICA_SH_BLOCK_SIZE) {
        unit_write(&p->gs, reg - PICA_REG_GS_BLOCK, v);
    } else if (reg >= PICA_REG_VS_BLOCK && reg < PICA_REG_VS_BLOCK + PICA_SH_BLOCK_SIZE) {
        uint32_t off = reg - PICA_REG_VS_BLOCK;
        unit_write(&p->vs, off, v);
        if (mirrors_to_gs(off) && !(p->regs[PICA_REG_VS_COM_MODE] & 1))
            unit_write(&p->gs, off, v);
    }
}

// ---- command lists ------------------------------------------------------------------------------------------------
static uint32_t load_list(gfxhost_pica *p, uint32_t paddr, uint32_t size)
{
    uint32_t n = size / 4;
    if (n > p->words_cap) {
        uint32_t *w = realloc(p->words, (size_t)n * 4);
        if (!w)
            return 0;
        p->words = w;
        p->words_cap = n;
    }
    pica_mem_read(&p->mem, paddr, p->words, n * 4);  // little-endian host (x86-64, aarch64)
    return n;
}

GFXHOST_PICA_API void gfxhost_pica_run_list(gfxhost_pica *p, uint32_t paddr, uint32_t size)
{
    if (!p)
        return;
    if (size > (64u << 20))  // far beyond any real list; refuses a garbage size
        size = 64u << 20;
    uint32_t n = load_list(p, paddr, size), i = 0, jumps = 0;
    p->jump_pending = 0;
    while (i + 1 < n) {
        uint32_t data = p->words[i], header = p->words[i + 1];
        i += 2;
        uint32_t reg = header & 0xFFFF, mask = (header >> 16) & 0xF, extra = (header >> 20) & 0xFF;
        int consecutive = (header >> 31) & 1;
        if (reg >= PICA_REGS)
            break;  // no register lives there: the list is out of step, stop
        pica_write_reg(p, reg, data, mask);
        uint32_t avail = n - i < extra ? n - i : extra;
        for (uint32_t k = 0; k < avail; k++) {
            uint32_t r = consecutive ? reg + 1 + k : reg;
            pica_write_reg(p, r, p->words[i + k], mask);
        }
        i += avail;
        if (extra & 1)  // a command (header pair + extra words) is padded to a multiple of two words
            i++;
        if (i > n)
            i = n;
        if (p->jump_pending) {
            p->jump_pending = 0;
            if (++jumps > 0x10000)
                break;  // a buffer that jumps to itself would never end
            n = load_list(p, p->jump_addr, p->jump_size);
            i = 0;
        }
    }
    pica_flush_immediate(p);
    p->stats.lists++;
}

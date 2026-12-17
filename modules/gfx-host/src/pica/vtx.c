// SPDX-License-Identifier: MIT
// gfx-host PICA200: vertex input (attribute loaders, fixed attributes, index buffers, immediate mode), primitive
// assembly, the shader output map and clipping. Design after zakuro-gpu raster.rs (MIT, (c) 2026 fearkov).
#include "pica.h"

// ---- attribute loaders --------------------------------------------------------------------------------------------
static uint32_t comp_size(uint32_t type) { return type < 2 ? 1 : type == 2 ? 2 : 4; }

void pica_vtx_plan_build(pica_vtx_plan *plan, const uint32_t *regs, const pica_vec4 *fixed)
{
    memset(plan, 0, sizeof *plan);
    plan->base = (regs[PICA_REG_ATTR_BASE] & 0x0FFFFFFF) << 3;
    uint64_t fmt = regs[PICA_REG_ATTR_FORMAT_LO] | (uint64_t)regs[PICA_REG_ATTR_FORMAT_HI] << 32;
    uint32_t fixed_mask = (regs[PICA_REG_ATTR_FORMAT_HI] >> 16) & 0xFFF;

    // each attribute's array field (the last loader that names it wins)
    struct { int8_t loader; uint8_t type, count, offset; } src[12];
    memset(src, 0xFF, sizeof src);
    pica_vtx_loader lay[PICA_ATTR_LOADERS];
    for (uint32_t l = 0; l < PICA_ATTR_LOADERS; l++) {
        const uint32_t *w = regs + PICA_REG_ATTR_LOADER + l * 3;
        uint64_t comps = w[1] | (uint64_t)(w[2] & 0xFFFF) << 32;
        uint32_t n = (w[2] >> 28) & 0xF, off = 0;
        lay[l].offset = w[0] & 0x0FFFFFFF;
        lay[l].stride = (w[2] >> 16) & 0xFF;
        lay[l].nfields = 0;
        for (uint32_t s = 0; s < n && s < 12; s++) {
            uint32_t id = (uint32_t)(comps >> (s * 4)) & 0xF;
            if (id >= 12) {  // padding: word-aligned, then 4, 8, 12 or 16 bytes
                off = ((off + 3) & ~3u) + (id - 11) * 4;
                continue;
            }
            uint32_t nib = (uint32_t)(fmt >> (id * 4)) & 0xF, type = nib & 3, count = (nib >> 2) + 1, cs = comp_size(type);
            off = (off + cs - 1) / cs * cs;  // each attribute is aligned to its component size
            src[id].loader = (int8_t)l;
            src[id].type = (uint8_t)type;
            src[id].count = (uint8_t)count;
            src[id].offset = (uint8_t)off;
            off += cs * count;
        }
        lay[l].size = n ? off : 0;
    }

    // the vertex unit's input map: attribute id -> input register (a later id over an earlier one)
    uint32_t nattr = (regs[PICA_REG_VS_BLOCK + PICA_SH_INPUT_CONFIG] & 0xF) + 1;
    if (nattr > 12)
        nattr = 12;
    uint64_t map = regs[PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_LO] | (uint64_t)regs[PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_HI] << 32;
    int owner[PICA_INPUTS];
    for (int r = 0; r < PICA_INPUTS; r++)
        owner[r] = -1;
    for (uint32_t id = 0; id < nattr; id++)
        owner[(map >> (id * 4)) & 0xF] = (int)id;

    int slot_of[PICA_ATTR_LOADERS];
    for (uint32_t l = 0; l < PICA_ATTR_LOADERS; l++)
        slot_of[l] = -1;
    for (int r = 0; r < PICA_INPUTS; r++) {
        int id = owner[r];
        plan->tmpl[r][0] = plan->tmpl[r][1] = plan->tmpl[r][2] = plan->tmpl[r][3] = 0.0f;
        if (id < 0)
            continue;
        if (src[id].loader >= 0) {
            int l = src[id].loader;
            if (slot_of[l] < 0) {
                slot_of[l] = (int)plan->nloaders++;
                pica_vtx_loader *pl = &plan->loaders[slot_of[l]];
                pl->offset = lay[l].offset;
                pl->stride = lay[l].stride;
                pl->size = lay[l].size;
                pl->nfields = 0;
            }
            pica_vtx_loader *pl = &plan->loaders[slot_of[l]];
            pl->fields[pl->nfields++] = (pica_vtx_field){src[id].type, src[id].count, (uint8_t)r, src[id].offset};
            plan->tmpl[r][3] = 1.0f;  // components the array leaves out read (0, 0, 0, 1)
        } else if (fixed_mask & (1u << id)) {
            memcpy(plan->tmpl[r], fixed[id], sizeof(pica_vec4));
        } else {
            plan->tmpl[r][3] = 1.0f;
        }
    }
}

static void place(const pica_vtx_loader *l, const uint8_t *b, pica_vec4 *out)
{
    for (uint32_t f = 0; f < l->nfields; f++) {
        const pica_vtx_field *fd = &l->fields[f];
        float v[4] = {0, 0, 0, 1};
        const uint8_t *s = b + fd->offset;
        for (uint32_t c = 0; c < fd->count; c++) {
            switch (fd->type) {
            case 0: v[c] = (float)(int8_t)s[c]; break;
            case 1: v[c] = (float)s[c]; break;
            case 2: v[c] = (float)(int16_t)(s[c * 2] | s[c * 2 + 1] << 8); break;
            default: memcpy(&v[c], s + c * 4, 4); break;
            }
        }
        memcpy(out[fd->reg], v, sizeof v);
    }
}

void pica_vtx_fetch(const pica_vtx_plan *plan, const gfxhost_pica_mem *mem, uint32_t index, pica_vec4 out[PICA_INPUTS])
{
    memcpy(out, plan->tmpl, sizeof plan->tmpl);
    for (uint32_t l = 0; l < plan->nloaders; l++) {
        const pica_vtx_loader *ld = &plan->loaders[l];
        // the base is physical; an offset can carry it from VRAM into FCRAM
        uint32_t at = plan->base + ld->offset + index * ld->stride;
        uint8_t bytes[256];
        uint32_t size = ld->size > sizeof bytes ? (uint32_t)sizeof bytes : ld->size;
        const uint8_t *s = mem->span ? mem->span(mem->user, at, size) : NULL;
        if (!s) {
            mem->read(mem->user, at, bytes, size);
            s = bytes;
        }
        place(ld, s, out);
    }
}

uint32_t pica_vtx_indices(const uint32_t *regs, const gfxhost_pica_mem *mem, int indexed, uint32_t *out)
{
    uint32_t count = regs[PICA_REG_VERTEX_COUNT];
    if (!count || count > PICA_MAX_DRAW_VERTICES)
        return 0;
    if (!indexed) {
        uint32_t first = regs[PICA_REG_VERTEX_OFFSET];
        for (uint32_t i = 0; i < count; i++)
            out[i] = first + i;
        return count;
    }
    uint32_t cfg = regs[PICA_REG_INDEX_ARRAY], shorts = cfg >> 31;
    uint32_t at = ((regs[PICA_REG_ATTR_BASE] & 0x0FFFFFFF) << 3) + (cfg & 0x0FFFFFFF);
    uint32_t len = count << shorts;
    const uint8_t *s = mem->span ? mem->span(mem->user, at, len) : NULL;
    if (s) {
        for (uint32_t i = 0; i < count; i++)
            out[i] = shorts ? (uint32_t)(s[i * 2] | s[i * 2 + 1] << 8) : s[i];
        return count;
    }
    // no span: read in pieces through the out array's tail (an index is at most two bytes)
    uint8_t buf[512];
    for (uint32_t done = 0; done < count;) {
        uint32_t n = (count - done) << shorts > sizeof buf ? (uint32_t)(sizeof buf >> shorts) : count - done;
        mem->read(mem->user, at + (done << shorts), buf, n << shorts);
        for (uint32_t i = 0; i < n; i++)
            out[done + i] = shorts ? (uint32_t)(buf[i * 2] | buf[i * 2 + 1] << 8) : buf[i];
        done += n;
    }
    return count;
}

void pica_vtx_map_inputs(const uint32_t *regs, const pica_vec4 *attrs, pica_vec4 out[PICA_INPUTS])
{
    // immediate mode sizes its vertices by GPUREG_VSH_NUM_ATTR
    uint32_t count = (regs[PICA_REG_VS_NUM_ATTR] & 0xF) + 1;
    uint64_t map = regs[PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_LO] | (uint64_t)regs[PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_HI] << 32;
    memset(out, 0, sizeof(pica_vec4) * PICA_INPUTS);
    for (uint32_t id = 0; id < count; id++)
        memcpy(out[(map >> (id * 4)) & 0xF], attrs[id], sizeof(pica_vec4));
}

// ---- primitive assembly -------------------------------------------------------------------------------------------
uint32_t pica_assemble(uint32_t topology, uint32_t count, uint32_t *out)
{
    uint32_t n = 0;
    if (topology == 1) {  // strip: every other triangle swaps its first two vertices to keep the winding
        for (uint32_t i = 2; i < count; i++) {
            out[n++] = i & 1 ? i - 1 : i - 2;
            out[n++] = i & 1 ? i - 2 : i - 1;
            out[n++] = i;
        }
    } else if (topology == 2) {  // fan
        for (uint32_t i = 2; i < count; i++) {
            out[n++] = 0;
            out[n++] = i - 1;
            out[n++] = i;
        }
    } else {
        for (uint32_t i = 0; i < count / 3 * 3; i++)
            out[n++] = i;
    }
    return n;
}

// ---- shader outputs -----------------------------------------------------------------------------------------------
void pica_outmap_read(const uint32_t *regs, pica_outmap *o)
{
    memset(o->slot, 0xFF, sizeof o->slot);
    uint32_t total = regs[PICA_REG_SH_OUTPUT_TOTAL] & 7;
    o->total = total;
    for (uint32_t r = 0; r < total; r++) {
        uint32_t w = regs[PICA_REG_SH_OUTPUT_MAP + r];
        for (uint32_t c = 0; c < 4; c++) {
            uint32_t s = (w >> (c * 8)) & 0x1F;
            if (s < 24)
                o->slot[s] = (uint8_t)(r << 2 | c);
        }
    }
}

// ---- clipping -----------------------------------------------------------------------------------------------------
enum { CLIP_MAX_FLOATS = 64, CLIP_MAX_VERTS = 9 };

static float plane(const float *v, int k)
{
    switch (k) {
    case 0: return v[3] - 1e-5f;  // w >= 1e-5
    case 1: return -v[2];         // z <= 0
    default: return v[2] + v[3];  // z >= -w
    }
}

uint32_t pica_clip_triangle(const float *a, const float *b, const float *c, uint32_t n, float *out)
{
    if (n < 4 || n > CLIP_MAX_FLOATS)
        return 0;
    float buf[2][CLIP_MAX_VERTS][CLIP_MAX_FLOATS];
    const float *in[3] = {a, b, c};
    uint32_t len = 3;
    int inside = 1;
    for (int i = 0; i < 3; i++) {
        memcpy(buf[0][i], in[i], n * sizeof(float));
        float *v = buf[0][i], zw = v[2] / v[3];
        // a z that misses an end of the range only by rounding is held on it: the PICA works in 24-bit floats,
        // which land on 0 and -w exactly
        if (zw > 0.0f && zw < 1e-8f)
            v[2] = 0.0f;
        else if (zw < -1.0f && zw > -1.00001f)
            v[2] = -v[3];
        inside &= v[3] >= 1e-5f && v[2] <= 0.0f && v[2] + v[3] >= 0.0f;
    }
    int cur = 0;
    if (!inside) {
        for (int k = 0; k < 3; k++) {
            uint32_t m = 0;
            for (uint32_t i = 0; i < len; i++) {
                const float *p0 = buf[cur][i], *p1 = buf[cur][(i + 1) % len];
                float d0 = plane(p0, k), d1 = plane(p1, k);
                if (d0 >= 0.0f && m < CLIP_MAX_VERTS)
                    memcpy(buf[!cur][m++], p0, n * sizeof(float));
                if ((d0 >= 0.0f) != (d1 >= 0.0f) && m < CLIP_MAX_VERTS) {
                    float t = d0 / (d0 - d1);
                    for (uint32_t f = 0; f < n; f++)
                        buf[!cur][m][f] = p0[f] + (p1[f] - p0[f]) * t;
                    m++;
                }
            }
            cur = !cur;
            len = m;
            if (len < 3)
                return 0;
        }
    }
    for (uint32_t i = 0; i < len; i++)
        memcpy(out + i * n, buf[cur][i], n * sizeof(float));
    return len;
}

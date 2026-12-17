// SPDX-License-Identifier: MIT
// gfx-host PICA200 shaders: a PICA program translated to Vulkan GLSL, operation for operation what the reference
// interpreter (sh_ref.c) does, so the GPU runs the title's instructions. Design after zakuro-gpu shader/glsl.rs
// (MIT, (c) 2026 fearkov), re-implemented in C. A program without flow becomes straight code. One with flow becomes
// runs of instructions between the addresses execution can come in at, picked by a switch on pc, with the
// interpreter's block stack between them, so calls, ifs, loops, jumps and breaks behave exactly as interpreted.
// The runs are those execution can reach, followed with the blocks they have open (a block's end is only an end with
// the block open, so a subroutine's end does not fall into the words after it). The GLSL goes through the library's
// shaderc path (src/api/xlat.c gfxhost__xlat_glsl) into the SPIR-V store. (A structured form for programs whose flow
// nests, which compilers keep in registers, is a later step; the dispatcher is exact for every program.)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "sh.h"

// ---- a growing string -------------------------------------------------------------------------------------------
typedef struct sb {
    char *p;
    size_t n, cap;
    int oom;
} sb;

static void sb_add(sb *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_add(sb *b, const char *fmt, ...)
{
    if (b->oom)
        return;
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int k = vsnprintf(b->p ? b->p + b->n : NULL, b->p ? b->cap - b->n : 0, fmt, ap);
        va_end(ap);
        if (k < 0) {
            b->oom = 1;
            return;
        }
        if (b->p && b->n + (size_t)k < b->cap) {
            b->n += (size_t)k;
            return;
        }
        size_t cap = b->cap ? b->cap * 2 : 16384;
        while (cap < b->n + (size_t)k + 1)
            cap *= 2;
        char *q = realloc(b->p, cap);
        if (!q) {
            b->oom = 1;
            return;
        }
        b->p = q, b->cap = cap;
    }
}

// ---- runs and reachability --------------------------------------------------------------------------------------
enum { EXIT_FALL = 0, EXIT_END = 1, EXIT_FLOW = 2, START_BITS = 8192 };

typedef struct run {
    uint8_t valid, exit;
    uint16_t len;      // body instructions (contiguous from the run's start)
    uint32_t next;     // FALL: where it falls to; FLOW: the flow instruction's address
} run;

// an open block: end, back (where it goes when done), start (where a loop goes round from), loop flag
typedef uint64_t open_blk;
#define OB(end, back, start, loop) ((uint64_t)(end) | (uint64_t)(back) << 16 | (uint64_t)(start) << 32 | (uint64_t)(loop) << 48)
#define OB_END(o) ((uint32_t)((o) & 0xFFFF))
#define OB_BACK(o) ((uint32_t)(((o) >> 16) & 0xFFFF))
#define OB_START(o) ((uint32_t)(((o) >> 32) & 0xFFFF))
#define OB_LOOP(o) ((uint32_t)(((o) >> 48) & 1))

typedef struct st {
    uint32_t pc, depth;
    open_blk open[PICA_SH_BLOCKS];
} st;

typedef struct walk {
    const pica_sh_prog *p;
    const uint8_t *starts;
    run *runs;
    st *states;            // seen states
    uint32_t nstates, capstates;
    uint32_t *table;       // open-addressed: index + 1 into states, 0 empty
    uint32_t tcap;
    st *pending;
    uint32_t npending, cappending;
    int fail;              // 1 too many states, 2 no memory
} walk;

static uint64_t st_hash(const st *s)
{
    uint64_t h = s->pc * 0x9E3779B97F4A7C15ull ^ s->depth;
    for (uint32_t i = 0; i < s->depth; i++)
        h = (h ^ s->open[i]) * 0x100000001B3ull, h ^= h >> 29;
    return h;
}

static int st_eq(const st *a, const st *b)
{
    return a->pc == b->pc && a->depth == b->depth && !memcmp(a->open, b->open, a->depth * sizeof a->open[0]);
}

// 1 when s is new (and now seen), 0 when seen before or on failure
static int seen_insert(walk *w, const st *s)
{
    if (w->fail)
        return 0;
    if (!w->table) {
        w->tcap = 1u << 12;
        if (!(w->table = calloc(w->tcap, sizeof *w->table))) return w->fail = 2, 0;
    }
    uint32_t m = w->tcap - 1, i = (uint32_t)st_hash(s) & m;
    for (; w->table[i]; i = (i + 1) & m)
        if (st_eq(&w->states[w->table[i] - 1], s))
            return 0;
    if (w->nstates >= PICA_SH_GLSL_STATES)
        return w->fail = 1, 0;
    if (w->nstates == w->capstates) {
        uint32_t cap = w->capstates ? w->capstates * 2 : 256;
        st *q = realloc(w->states, cap * sizeof *q);
        if (!q) return w->fail = 2, 0;
        w->states = q, w->capstates = cap;
    }
    w->states[w->nstates++] = *s;
    w->table[i] = w->nstates;
    if (w->nstates * 2 > w->tcap) {   // grow and rehash
        uint32_t cap = w->tcap * 2, *t = calloc(cap, sizeof *t);
        if (!t) return w->fail = 2, 0;
        for (uint32_t k = 0; k < w->nstates; k++) {
            uint32_t j = (uint32_t)st_hash(&w->states[k]) & (cap - 1);
            while (t[j]) j = (j + 1) & (cap - 1);
            t[j] = k + 1;
        }
        free(w->table);
        w->table = t, w->tcap = cap;
    }
    return 1;
}

static void pend(walk *w, const st *s)
{
    if (w->fail)
        return;
    if (w->npending == w->cappending) {
        uint32_t cap = w->cappending ? w->cappending * 2 : 256;
        st *q = realloc(w->pending, cap * sizeof *q);
        if (!q) { w->fail = 2; return; }
        w->pending = q, w->cappending = cap;
    }
    w->pending[w->npending++] = *s;
}

static void scan(walk *w, uint32_t at)
{
    run *r = &w->runs[at];
    uint32_t pc = at;
    r->valid = 1;
    for (;;) {
        if (pc >= PICA_PROGRAM_WORDS || (pc != at && w->starts[pc])) {
            r->exit = EXIT_FALL, r->next = pc;
            break;
        }
        uint32_t op = w->p->ops[pc].op;
        if (op == PICA_SH_END) {
            r->exit = EXIT_END, r->next = pc;
            break;
        }
        if (pica_sh_is_flow(op)) {
            r->exit = EXIT_FLOW, r->next = pc;
            break;
        }
        pc++;
    }
    r->len = (uint16_t)(pc - at);
}

static st with_push(const st *s, uint32_t pc, open_blk b)
{
    st t = *s;
    t.pc = pc;
    if (t.depth < PICA_SH_BLOCKS)
        t.open[t.depth++] = b;
    return t;
}

// where execution goes once the blocks ending at s->pc are done (a loop going round again or not), then visited
static void settle(walk *w, st s, int level)
{
    if (level > 2 * PICA_SH_BLOCKS + 2)
        return;
    if (s.depth && OB_END(s.open[s.depth - 1]) == s.pc) {
        open_blk top = s.open[s.depth - 1];
        if (OB_LOOP(top) && OB_START(top) != s.pc) {
            st again = s;
            again.pc = OB_START(top);
            settle(w, again, level + 1);
        }
        s.depth--;
        s.pc = OB_BACK(top);
        settle(w, s, level + 1);
        return;
    }
    if (s.pc >= PICA_PROGRAM_WORDS || !seen_insert(w, &s))
        return;
    if (!w->runs[s.pc].valid)
        scan(w, s.pc);
    const run *r = &w->runs[s.pc];
    if (r->exit == EXIT_END)
        return;
    if (r->exit == EXIT_FALL) {
        st t = s;
        t.pc = r->next;
        pend(w, &t);
        return;
    }
    // a flow instruction: every way its condition could send execution, with the blocks it leaves open
    uint32_t at = r->next, wd = w->p->ops[at].word, op = w->p->ops[at].op;
    uint32_t dst = pica_sh_flow_dst(wd), num = pica_sh_flow_num(wd), next = at + 1;
    st t;
    switch (op) {
    case PICA_SH_CALL: case PICA_SH_CALLC: case PICA_SH_CALLU:
        t = with_push(&s, dst, OB(dst + num, next, dst, 0));
        pend(w, &t);
        if (op != PICA_SH_CALL) {
            t = s, t.pc = next;
            pend(w, &t);
        }
        break;
    case PICA_SH_IFU: case PICA_SH_IFC: {
        uint32_t after = dst + num, body_end = next + (dst - (next < dst ? next : dst));
        t = with_push(&s, next, OB(body_end, after, next, 0));
        pend(w, &t);
        t = with_push(&s, dst, OB(after, after, dst, 0));
        pend(w, &t);
        break;
    }
    case PICA_SH_JMPC: case PICA_SH_JMPU:
        t = s, t.pc = dst;
        pend(w, &t);
        t = s, t.pc = next;
        pend(w, &t);
        break;
    case PICA_SH_LOOP:
        t = with_push(&s, next, OB(dst + 1, dst + 1, next, 1));
        pend(w, &t);
        break;
    case PICA_SH_BREAK: case PICA_SH_BREAKC:
        t = s, t.pc = next;
        if (op == PICA_SH_BREAKC)
            pend(w, &t);
        while (t.depth) {   // out of the innermost loop and whatever is open inside it
            open_blk b = t.open[--t.depth];
            if (OB_LOOP(b)) {
                t.pc = OB_BACK(b);
                break;
            }
        }
        pend(w, &t);
        break;
    }
}

static void add_starts(const pica_sh_prog *p, uint32_t at, uint8_t *starts)
{
    uint32_t wd = p->ops[at].word, dst = pica_sh_flow_dst(wd), num = pica_sh_flow_num(wd), next = at + 1;
#define S(x) do { if ((x) < START_BITS) starts[x] = 1; } while (0)
    switch (p->ops[at].op) {
    case PICA_SH_CALL: case PICA_SH_CALLC: case PICA_SH_CALLU:
        S(dst); S(dst + num); S(next);
        break;
    case PICA_SH_IFU: case PICA_SH_IFC:
        S(next); S(dst); S(dst + num);
        break;
    case PICA_SH_JMPC: case PICA_SH_JMPU:
        S(dst); S(next);
        break;
    case PICA_SH_LOOP:
        S(next); S(dst + 1);
        break;
    case PICA_SH_BREAK: case PICA_SH_BREAKC: case PICA_SH_END:
        S(next);
        break;
    }
#undef S
}

// the stack-free walk, for a program whose flow has too many (pc, open blocks) states: from each reached run, every
// address its fall or flow word can send execution to, and every loop's return for a break. More runs than are
// reachable, so the program may be too long, but every address execution can land at is a case: still exact.
static void reach_flat(walk *w, uint32_t entry)
{
    memset(w->runs, 0, PICA_PROGRAM_WORDS * sizeof *w->runs);
    uint8_t seen[PICA_PROGRAM_WORDS] = {0}, to[START_BITS];
    uint16_t q[PICA_PROGRAM_WORDS];
    uint32_t nq = 0;
#define PUSH(x) do { uint32_t x_ = (x); if (x_ < PICA_PROGRAM_WORDS && !seen[x_]) seen[x_] = 1, q[nq++] = (uint16_t)x_; } while (0)
    PUSH(entry);
    while (nq) {
        uint32_t at = q[--nq];
        scan(w, at);
        const run *r = &w->runs[at];
        if (r->exit == EXIT_FALL) {
            PUSH(r->next);
        } else if (r->exit == EXIT_FLOW) {
            uint32_t f = r->next, op = w->p->ops[f].op;
            memset(to, 0, sizeof to);
            add_starts(w->p, f, to);
            for (uint32_t x = 0; x < PICA_PROGRAM_WORDS; x++)
                if (to[x]) PUSH(x);
            if (op == PICA_SH_BREAK || op == PICA_SH_BREAKC)
                for (uint32_t k = 0; k < PICA_PROGRAM_WORDS; k++)
                    if (w->p->ops[k].op == PICA_SH_LOOP) PUSH(pica_sh_flow_dst(w->p->ops[k].word) + 1);
        }
    }
#undef PUSH
}

// the runs reachable from entry, split at starts; 0, or w->fail
static int reach(walk *w, uint32_t entry)
{
    memset(w->runs, 0, PICA_PROGRAM_WORDS * sizeof *w->runs);
    w->nstates = 0, w->npending = 0;
    if (w->table) memset(w->table, 0, w->tcap * sizeof *w->table);
    st s = {.pc = entry, .depth = 0};
    pend(w, &s);
    while (w->npending && !w->fail) {
        st t = w->pending[--w->npending];
        settle(w, t, 0);
    }
    return w->fail;
}

// ---- emission ---------------------------------------------------------------------------------------------------
typedef struct gen {
    const pica_sh_prog *p;
    const run *runs;
    sb *b;
    uint16_t read;   // input registers the code reads
} gen;

static const char k_comp[4] = {'x', 'y', 'z', 'w'};

static void operand(gen *g, sb *b, const pica_sh_src *s)
{
    if (s->neg)
        sb_add(b, "-");
    uint32_t r = s->reg;
    if (r < 0x10) {
        g->read |= (uint16_t)(1u << r);
        sb_add(b, "v%u", r);
    } else if (r < 0x20) {
        sb_add(b, "temps[%u]", r - 0x10);
    } else if (!s->idx) {
        sb_add(b, "floats[%u]", r - 0x20);
    } else {
        sb_add(b, "uniform_at(%u + address.%c)", r - 0x20, k_comp[(s->idx - 1) % 3]);
    }
    if (!(s->swz[0] == 0 && s->swz[1] == 1 && s->swz[2] == 2 && s->swz[3] == 3))
        sb_add(b, ".%c%c%c%c", k_comp[s->swz[0]], k_comp[s->swz[1]], k_comp[s->swz[2]], k_comp[s->swz[3]]);
}

static const char *compare_expr(uint32_t mode, char *buf, size_t n, char c)
{
    static const char *const f[6] = {"a.%c == b.%c", "!(a.%c == b.%c)", "a.%c < b.%c", "a.%c <= b.%c",
                                     "a.%c > b.%c", "a.%c >= b.%c"};
    if (mode >= 6)
        return "true";
    snprintf(buf, n, f[mode], c, c);
    return buf;
}

// an arithmetic instruction, all its sources read before anything is written
static void instruction(gen *g, uint32_t at, const char *ind)
{
    const pica_sh_op *o = &g->p->ops[at];
    sb *b = g->b;
    if (!o->nsrc)
        return;   // nop, emits (vertex shaders), the encodings that do nothing
    char mask[5];
    uint32_t nm = 0;
    for (int c = 0; c < 4; c++)
        if (o->mask & (8u >> c)) mask[nm++] = k_comp[c];
    mask[nm] = 0;
    int effect = o->op == PICA_SH_MOVA ? (o->mask & 0xC) != 0 : (o->op == PICA_SH_CMP || o->op == PICA_SH_LITP) ? 1
                                                                                                                  : nm != 0;
    if (!effect)
        return;
    sb_add(b, "%s{\n", ind);
    static const char *const names[3] = {"a", "b", "c"};
    for (uint32_t s = 0; s < o->nsrc; s++) {
        sb_add(b, "%s    vec4 %s = ", ind, names[s]);
        operand(g, b, &o->src[s]);
        sb_add(b, ";\n");
    }
    const char *res = NULL;
    switch (o->op) {
    case PICA_SH_ADD: res = "a + b"; break;
    case PICA_SH_DP3: res = "vec4(dot3(a, b))"; break;
    case PICA_SH_DP4: res = "vec4(dot3(a, b) + multiply(a.w, b.w))"; break;
    case PICA_SH_DPH: case PICA_SH_DPHI: res = "vec4(dot3(a, b) + b.w)"; break;
    case PICA_SH_DST: case PICA_SH_DSTI: res = "vec4(1.0, multiply(a.y, b.y), a.z, b.w)"; break;
    case PICA_SH_EX2: res = "vec4(exp2(a.x))"; break;
    case PICA_SH_LG2: res = "vec4(log2(a.x))"; break;
    case PICA_SH_LITP:
        sb_add(b, "%s    condition = bvec2(a.x >= 0.0, a.w >= 0.0);\n", ind);
        res = "vec4(a.x > 0.0 ? a.x : 0.0, clamp(a.y, -127.9961, 127.9961), 0.0, a.w > 0.0 ? a.w : 0.0)";
        break;
    case PICA_SH_MUL: res = "multiply4(a, b)"; break;
    case PICA_SH_SGE: case PICA_SH_SGEI: res = "vec4(greaterThanEqual(a, b))"; break;
    case PICA_SH_SLT: case PICA_SH_SLTI: res = "vec4(lessThan(a, b))"; break;
    case PICA_SH_FLR: res = "floor(a)"; break;
    case PICA_SH_MAX:
        res = "vec4(a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z, a.w > b.w ? a.w : b.w)";
        break;
    case PICA_SH_MIN:
        res = "vec4(a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z, a.w < b.w ? a.w : b.w)";
        break;
    case PICA_SH_RCP: res = "vec4(1.0 / a.x)"; break;
    case PICA_SH_RSQ: res = "vec4(1.0 / sqrt(a.x))"; break;
    case PICA_SH_MOV: res = "a"; break;
    case PICA_SH_MAD: case PICA_SH_MADI: res = "multiply4(a, b) + c"; break;
    case PICA_SH_MOVA:
        if (o->mask & 8) sb_add(b, "%s    address.x = to_int(a.x);\n", ind);
        if (o->mask & 4) sb_add(b, "%s    address.y = to_int(a.y);\n", ind);
        sb_add(b, "%s}\n", ind);
        return;
    case PICA_SH_CMP: {
        char x[40], y[40];
        sb_add(b, "%s    condition = bvec2(%s, %s);\n", ind, compare_expr((o->word >> 24) & 7, x, sizeof x, 'x'),
               compare_expr((o->word >> 21) & 7, y, sizeof y, 'y'));
        sb_add(b, "%s}\n", ind);
        return;
    }
    default:
        sb_add(b, "%s}\n", ind);
        return;
    }
    char dst[16];
    if (o->dst < 0x10)
        snprintf(dst, sizeof dst, "outputs[%u]", o->dst);
    else
        snprintf(dst, sizeof dst, "temps[%u]", o->dst - 0x10);
    if (nm == 4) {
        sb_add(b, "%s    %s = %s;\n", ind, dst, res);
    } else if (nm) {
        sb_add(b, "%s    vec4 r = %s;\n", ind, res);
        for (uint32_t c = 0; c < nm; c++)
            sb_add(b, "%s    %s.%c = r.%c;\n", ind, dst, mask[c], mask[c]);
    }
    sb_add(b, "%s}\n", ind);
}

static void taken_expr(const pica_sh_op *o, char *buf, size_t n)
{
    uint32_t w = o->word;
    switch (o->op) {
    case PICA_SH_CALL: case PICA_SH_BREAK:
        snprintf(buf, n, "true");
        return;
    case PICA_SH_CALLU: case PICA_SH_IFU:
        snprintf(buf, n, "((flags.x & %uu) != 0u)", 1u << ((w >> 22) & 0xF));
        return;
    case PICA_SH_JMPU:
        snprintf(buf, n, "%s((flags.x & %uu) != 0u)", (w & 1) ? "!" : "", 1u << ((w >> 22) & 0xF));
        return;
    default: {
        const char *x = (w >> 25) & 1 ? "condition.x" : "!condition.x";
        const char *y = (w >> 24) & 1 ? "condition.y" : "!condition.y";
        switch ((w >> 22) & 3) {
        case 0: snprintf(buf, n, "(%s || %s)", x, y); return;
        case 1: snprintf(buf, n, "(%s && %s)", x, y); return;
        case 2: snprintf(buf, n, "%s", x); return;
        default: snprintf(buf, n, "%s", y); return;
        }
    }
    }
}

static void flow(gen *g, uint32_t at)
{
    const pica_sh_op *o = &g->p->ops[at];
    sb *b = g->b;
    uint32_t dst = pica_sh_flow_dst(o->word), num = pica_sh_flow_num(o->word), next = at + 1;
    char t[96];
    taken_expr(o, t, sizeof t);
    const char *I = "            ";
    switch (o->op) {
    case PICA_SH_CALL: case PICA_SH_CALLC: case PICA_SH_CALLU:
        sb_add(b, "%sif (%s) {\n%s    pc = enter(%uu, %uu, %uu);\n%s} else {\n%s    pc = %uu;\n%s}\n", I, t, I, dst, num,
               next, I, I, next, I);
        break;
    case PICA_SH_JMPC: case PICA_SH_JMPU:
        sb_add(b, "%spc = %s ? %uu : %uu;\n", I, t, dst, next);
        break;
    case PICA_SH_IFU: case PICA_SH_IFC: {
        uint32_t body = dst - (next < dst ? next : dst), after = dst + num;
        sb_add(b, "%sif (%s) {\n%s    pc = enter(%uu, %uu, %uu);\n%s} else {\n%s    pc = enter(%uu, %uu, %uu);\n%s}\n", I,
               t, I, next, body, after, I, I, dst, num, after, I);
        break;
    }
    case PICA_SH_LOOP:
        sb_add(b,
               "%s{\n%s    ivec4 integer = integers[%u];\n%s    address.z = integer.y;\n%s    if (blocks < %d) {\n"
               "%s        block_end[blocks] = %uu;\n%s        block_return[blocks] = %uu;\n"
               "%s        block_repeat[blocks] = uint(integer.x);\n%s        block_increment[blocks] = integer.z;\n"
               "%s        block_start[blocks] = %uu;\n%s        block_loop[blocks] = true;\n%s        blocks++;\n"
               "%s    }\n%s    pc = %uu;\n%s}\n",
               I, I, (o->word >> 22) & 3, I, I, PICA_SH_BLOCKS, I, dst + 1, I, dst + 1, I, I, I, next, I, I, I, I,
               next, I);
        break;
    case PICA_SH_BREAK: case PICA_SH_BREAKC:
        sb_add(b,
               "%s{\n%s    uint next = %uu;\n%s    if (%s) {\n%s        while (blocks > 0) {\n%s            blocks--;\n"
               "%s            if (block_loop[blocks]) {\n%s                next = block_return[blocks];\n"
               "%s                break;\n%s            }\n%s        }\n%s    }\n%s    pc = next;\n%s}\n",
               I, I, next, I, t, I, I, I, I, I, I, I, I, I, I);
        break;
    }
}

static const char k_helpers[] =
    "vec4 temps[16];\n"
    "vec4 outputs[16];\n"
    "ivec3 address;\n"
    "bvec2 condition;\n"
    "\n"
    "// the shader's multiply: 0 * inf is 0 on the PICA, NaN on the host\n"
    "float multiply(float a, float b) {\n"
    "    float product = a * b;\n"
    "    return isnan(product) && !isnan(a) && !isnan(b) ? 0.0 : product;\n"
    "}\n"
    "vec4 multiply4(vec4 a, vec4 b) {\n"
    "    return vec4(multiply(a.x, b.x), multiply(a.y, b.y), multiply(a.z, b.z), multiply(a.w, b.w));\n"
    "}\n"
    "float dot3(vec4 a, vec4 b) {\n"
    "    return multiply(a.x, b.x) + multiply(a.y, b.y) + multiply(a.z, b.z);\n"
    "}\n"
    "int to_int(float v) {\n"
    "    return isnan(v) ? 0 : int(clamp(v, -2147483648.0, 2147483520.0));\n"
    "}\n"
    "vec4 uniform_at(int i) {\n"
    "    return i >= 0 && i < 96 ? floats[i] : vec4(0.0);\n"
    "}\n"
    "\n";

static const char k_blocks[] =
    "uint block_end[16];\n"
    "uint block_return[16];\n"
    "uint block_repeat[16];\n"
    "int block_increment[16];\n"
    "uint block_start[16];\n"
    "bool block_loop[16];\n"
    "int blocks;\n"
    "\n"
    "uint enter(uint start, uint count, uint return_address) {\n"
    "    if (blocks < 16) {\n"
    "        block_end[blocks] = start + count;\n"
    "        block_return[blocks] = return_address;\n"
    "        block_repeat[blocks] = 0u;\n"
    "        block_increment[blocks] = 0;\n"
    "        block_start[blocks] = start;\n"
    "        block_loop[blocks] = false;\n"
    "        blocks++;\n"
    "    }\n"
    "    return start;\n"
    "}\n"
    "\n";

static const char k_block_ends[] =
    "        while (blocks > 0) {\n"
    "            int top = blocks - 1;\n"
    "            if (pc != block_end[top]) {\n"
    "                break;\n"
    "            }\n"
    "            address.z += block_increment[top];\n"
    "            if (block_repeat[top] == 0u) {\n"
    "                pc = block_return[top];\n"
    "                blocks--;\n"
    "            } else {\n"
    "                block_repeat[top]--;\n"
    "                pc = block_start[top];\n"
    "            }\n"
    "        }\n";

static const char k_reset[] =
    "    for (int i = 0; i < 16; i++) {\n"
    "        temps[i] = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "        outputs[i] = vec4(0.0);\n"
    "    }\n"
    "    address = ivec3(0);\n"
    "    condition = bvec2(false);\n";

// the run code: straight, or the dispatcher
static void code(gen *g, uint32_t entry, int flows)
{
    sb *b = g->b;
    if (!flows) {
        uint32_t at = entry;
        while (at < PICA_PROGRAM_WORDS && g->runs[at].valid) {
            const run *r = &g->runs[at];
            for (uint32_t i = 0; i < r->len; i++)
                instruction(g, at + i, "    ");
            if (r->exit != EXIT_FALL)
                break;
            at = r->next;
        }
        return;
    }
    sb_add(b, "    uint pc = %uu;\n    uint budget = 0u;\n    while (true) {\n%s", entry, k_block_ends);
    sb_add(b, "        if (pc >= %uu || budget >= %uu) {\n            return;\n        }\n        switch (pc) {\n",
           (unsigned)PICA_PROGRAM_WORDS, (unsigned)PICA_SH_BUDGET);
    for (uint32_t at = 0; at < PICA_PROGRAM_WORDS; at++) {
        const run *r = &g->runs[at];
        if (!r->valid)
            continue;
        uint32_t length = r->len + (r->exit != EXIT_FALL);
        sb_add(b, "        case %uu:\n            budget += %uu;\n", at, length);
        for (uint32_t i = 0; i < r->len; i++) {
            // the interpreter runs instruction i of the run only while the budget before the run plus i is under
            // the limit: an output written past it would differ, so stop first
            const pica_sh_op *o = &g->p->ops[at + i];
            if (i > 0 && pica_sh_writes(o->op) && o->dst < 0x10 && o->mask)
                sb_add(b, "            if (budget >= %uu) {\n                return;\n            }\n",
                       (unsigned)PICA_SH_BUDGET + length - i);
            instruction(g, at + i, "            ");
        }
        if (r->exit == EXIT_FALL)
            sb_add(b, "            pc = %uu;\n", r->next);
        else if (r->exit == EXIT_END)
            sb_add(b, "            pc = %uu;\n", 0xFFFFFFFFu);
        else
            flow(g, r->next);
        sb_add(b, "            break;\n");
    }
    sb_add(b, "        default:\n            pc = %uu;\n            break;\n        }\n    }\n", 0xFFFFFFFFu);
}

// a semantic's default when no output carries it: colour reads 1, the rest 0
// a semantic no output carries: no colour is white (an untextured draw comes out lit), texcoord0.w is 1
static float sem_default(uint32_t s) { return (s >= 8 && s < 12) || s == 16 ? 1.0f : 0.0f; }

// the vertex form's end (design after zakuro-gpu shade.vert, MIT): the PICA places vertices on a sixteenth of a
// window pixel, halves to even; z that misses an end of the clip range only by rounding is put on it; the PICA clips
// z to -w..0, Vulkan to 0..w; the mapped depth (z/w * scale + offset) goes on, linear on the screen, for a w-buffer
// and fog; (widescreen) pica_dm.z > 0: clip y times it, after the grid (the renderer widened the viewport to match)
static const char k_epilogue[] =
    "    vec4 pica_pos = pica_sem[0];\n"
    "    if (pica_pos.w > 1e-5 && pica_vp.z > 0.0 && pica_vp.w > 0.0) {\n"
    "        vec2 win = pica_vp.xy + (pica_pos.xy / pica_pos.w * 0.5 + 0.5) * pica_vp.zw;\n"
    "        win = roundEven(win * 16.0) / 16.0;\n"
    "        pica_pos.xy = ((win - pica_vp.xy) / pica_vp.zw * 2.0 - 1.0) * pica_pos.w;\n"
    "    }\n"
    "    float pica_zw = pica_pos.z / pica_pos.w;\n"
    "    if (pica_zw > 0.0 && pica_zw < 1e-8) {\n"
    "        pica_pos.z = 0.0;\n"
    "    } else if (pica_zw < -1.0 && pica_zw > -1.00001) {\n"
    "        pica_pos.z = -pica_pos.w;\n"
    "    }\n"
    "    if (pica_dm.z > 0.0) {\n"
    "        pica_pos.y *= pica_dm.z;\n"
    "    }\n"
    "    gl_Position = vec4(pica_pos.xy, -pica_pos.z, pica_pos.w);\n"
    "    pica_depth = pica_pos.z / pica_pos.w * pica_dm.x + pica_dm.y;\n";

int pica_sh_glsl(const pica_sh_prog *p, uint32_t entry, const pica_sh_glsl_cfg *cfg, char **out, uint32_t *insts,
                 char *err, size_t errn)
{
    *out = NULL;
    if (insts) *insts = 0;
    uint8_t *starts = calloc(START_BITS, 1);
    run *runs = calloc(PICA_PROGRAM_WORDS, sizeof *runs);
    walk w = {.p = p, .starts = starts, .runs = runs};
    int rc = -1;
    sb body = {0}, all = {0};
    if (!starts || !runs) {
        snprintf(err, errn, "no memory");
        goto done;
    }
    // split where any word could send execution and find what is reachable, then split again only where the
    // reachable flow sends it (words of earlier programs left in memory no longer cut the runs up)
    starts[entry < START_BITS ? entry : 0] = 1;
    for (uint32_t at = 0; at < PICA_PROGRAM_WORDS; at++)
        add_starts(p, at, starts);
    int flat = 0;
    if (entry < PICA_PROGRAM_WORDS && reach(&w, entry)) {
        if (w.fail != 1)
            goto fail;
        w.fail = 0, flat = 1;   // too many states: the stack-free walk over every start
        reach_flat(&w, entry);
    }
    if (!flat) {
        uint8_t *again = calloc(START_BITS, 1);
        if (!again) { w.fail = 2; goto fail; }
        if (entry < START_BITS) again[entry] = 1;
        for (uint32_t at = 0; at < PICA_PROGRAM_WORDS; at++)
            if (runs[at].valid && runs[at].exit == EXIT_FLOW)
                add_starts(p, runs[at].next, again);
        memcpy(starts, again, START_BITS);
        free(again);
        if (entry < PICA_PROGRAM_WORDS && reach(&w, entry)) {
            if (w.fail != 1)
                goto fail;
            w.fail = 0;
            reach_flat(&w, entry);
        }
    }
    uint32_t length = 0;
    int flows = 0;
    for (uint32_t at = 0; at < PICA_PROGRAM_WORDS; at++)
        if (runs[at].valid) {
            length += runs[at].len + (runs[at].exit != EXIT_FALL);
            flows |= runs[at].exit == EXIT_FLOW;
        }
    if (insts) *insts = length;
    if (length > PICA_SH_GLSL_LONGEST) {
        snprintf(err, errn, "%u reachable instructions, more than %u", length, (unsigned)PICA_SH_GLSL_LONGEST);
        goto done;
    }
    gen g = {.p = p, .runs = runs, .b = &body};
    code(&g, entry, flows);

    // the shader around the code
    sb_add(&all, "#version 450\n\n");
    if (cfg->mode == PICA_SH_GLSL_CS)
        sb_add(&all, "layout(local_size_x = 64) in;\n\n");
    sb_add(&all,
           "layout(std140, set = %u, binding = %u) uniform PicaShUniforms {\n    vec4 floats[96];\n"
           "    ivec4 integers[4];\n    uvec4 flags;   // x: the bools; y: the vertex count (compute form)\n"
           "    vec4 pica_vp;  // the PICA viewport: left, bottom, width, height (window pixels, 1x)\n"
           "    vec4 pica_dm;  // the depth map: scale, offset; z: clip y scale (widescreen, 0 off)\n};\n\n",
           cfg->set, cfg->binding);
    if (cfg->mode == PICA_SH_GLSL_CS) {
        sb_add(&all, "layout(std430, set = %u, binding = %u) readonly buffer PicaShIn {\n    vec4 sh_in[];\n};\n",
               cfg->set, cfg->binding + 1);
        sb_add(&all, "layout(std430, set = %u, binding = %u) writeonly buffer PicaShOut {\n    vec4 sh_out[];\n};\n"
                     "uint pica_base;\n\n", cfg->set, cfg->binding + 2);
    } else {
        for (uint32_t r = 0; r < 16; r++)
            if (g.read & (1u << r))
                sb_add(&all, "layout(location = %u) in vec4 pica_attr%u;\n", r, r);
        sb_add(&all, "layout(location = 0) out vec4 pica_sem[6];\n"
                     "layout(location = 6) noperspective out float pica_depth;\n\n");
    }
    sb_add(&all, "%s", k_helpers);
    if (flows)
        sb_add(&all, "%s", k_blocks);
    sb_add(&all, "void pica_run() {\n");
    for (uint32_t r = 0; r < 16; r++)
        if (g.read & (1u << r)) {
            if (cfg->mode == PICA_SH_GLSL_CS)
                sb_add(&all, "    vec4 v%u = sh_in[pica_base + %uu];\n", r, r);
            else
                sb_add(&all, "    vec4 v%u = pica_attr%u;\n", r, r);
        }
    if (body.p)
        sb_add(&all, "%s", body.p);
    sb_add(&all, "}\n\nvoid main() {\n");
    if (cfg->mode == PICA_SH_GLSL_CS)
        sb_add(&all, "    uint id = gl_GlobalInvocationID.x;\n    if (id >= flags.y) {\n        return;\n    }\n"
                     "    pica_base = id * 16u;\n");
    sb_add(&all, "%s", k_reset);
    if (flows)
        sb_add(&all, "    blocks = 0;\n");
    sb_add(&all, "    pica_run();\n");
    if (cfg->mode == PICA_SH_GLSL_CS) {
        sb_add(&all, "    for (uint i = 0u; i < 16u; i++) {\n        sh_out[pica_base + i] = outputs[i];\n    }\n");
    } else {
        for (uint32_t v = 0; v < 6; v++) {
            sb_add(&all, "    pica_sem[%u] = vec4(", v);
            for (uint32_t c = 0; c < 4; c++) {
                uint32_t s = v * 4 + c, slot = cfg->outmap ? cfg->outmap->slot[s] : 0xFF;
                if (slot != 0xFF && (slot >> 2) < 16)
                    sb_add(&all, "%soutputs[%u].%c", c ? ", " : "", slot >> 2, k_comp[slot & 3]);
                else
                    sb_add(&all, "%s%.1f", c ? ", " : "", sem_default(s));
            }
            sb_add(&all, ");\n");
        }
        sb_add(&all, "%s", k_epilogue);
    }
    sb_add(&all, "}\n");
    if (body.oom || all.oom) {
        snprintf(err, errn, "no memory for the GLSL");
        goto done;
    }
    *out = all.p;
    all.p = NULL;
    rc = 0;
    goto done;
fail:
    snprintf(err, errn, w.fail == 1 ? "its flow goes more than %u ways" : "no memory", (unsigned)PICA_SH_GLSL_STATES);
done:
    free(body.p);
    free(all.p);
    free(w.states);
    free(w.table);
    free(w.pending);
    free(starts);
    free(runs);
    return rc;
}

void pica_sh_ubo(const pica_unit *u, uint32_t extra, uint8_t out[PICA_SH_UBO_SIZE])
{
    memset(out, 0, PICA_SH_UBO_SIZE);
    memcpy(out, u->f, 96 * 16);
    for (int i = 0; i < 4; i++) {
        int32_t v[4] = {u->i[i][0], u->i[i][1], (int8_t)u->i[i][2], u->i[i][3]};
        memcpy(out + 96 * 16 + i * 16, v, 16);
    }
    uint32_t flags[4] = {u->b, extra, 0, 0};
    memcpy(out + 96 * 16 + 64, flags, 16);
}

// White-box tests of the plugin text checks in src/api/glsl_abi.c: the GFXHOST_GLSL_ABI 1 lexical check
// (gfxhost__glsl_abi_violation), the variant record line check (gfxhost__variants_bad_line, GFXHOST_VARIANTS_FMT_V1)
// and the replacement stage interface scan (gfxhost__glsl_interface). Pure text functions: no device, no instance.
// The texts come from the caller with a length and need not end in a NUL (CONTRACTS §1.5), so the cases also hand
// over texts cut short inside a larger buffer: nothing past len may count.
// CONTRACTS §1.5, §5.4. Built only against the library (make test-b2-lib).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static const char *viol(const char *t) { return gfxhost__glsl_abi_violation(t, (uint32_t)strlen(t)); }
#define EXPECT_OK(t) do { const char *v_ = viol(t); CHECKF(v_ == NULL, "\"%s\": flagged %s", t, v_); } while (0)
#define EXPECT_VIOL(t, w) do { const char *v_ = viol(t); \
    CHECKF(v_ && strcmp(v_, w) == 0, "\"%s\": got %s, want %s", t, v_ ? v_ : "(none)", w); } while (0)

static void t_glsl_abi_allowed(void) {   // §5.4: the fixed language itself passes
    EXPECT(gfxhost__glsl_abi_violation(NULL, 5) == NULL);
    EXPECT_OK("");
    EXPECT_OK("vec4 f(vec4 c) { return c * 2.0; }\n");
    EXPECT_OK("#define K 1\n#if K\nfloat k = 1.0e5;\n#endif\n");           // other directives are allowed
    EXPECT_OK("layout(location = 0) in vec2 uv;\nuniform sampler2D tex;\n");
    EXPECT_OK("uniform vec4 c;\nvoid main() { gl_Position = c; }\n");      // a plain uniform, then a body
    EXPECT_OK("struct S { float a; };\n");
    EXPECT_OK("float doubled; int dvec; float image; int uimage;\n");    // names that only start like banned ones
    EXPECT_OK("layout(location = 0) in vec2 a; int set = 1; int binding = 2;\n");   // set / binding outside layout()
    EXPECT_OK("layout(location = (1)) in vec2 a; int set;\n");           // nested parentheses close the layout
    EXPECT_OK("x = 1; #version 450\n");                                   // '#' not first on its line: no directive
}

static void t_glsl_abi_comments(void) {   // comments are skipped, wherever they end
    EXPECT_OK("// #version 450\n/* double d; uniform B { }; */ float f;\n");
    EXPECT_OK("float f; /* double d; never closed");
    EXPECT_OK("float f; /");
    EXPECT_VIOL("// note\n#version 450\n", "#version");                // a line comment still ends its line
    EXPECT_VIOL("/* c */ double d;", "double");
}

static void t_glsl_abi_directives(void) {   // #version / #extension at a line start, spaces allowed
    EXPECT_VIOL("#version 450\n", "#version");
    EXPECT_VIOL("  \t# version 450\n", "#version");
    EXPECT_VIOL("float a;\n#extension GL_EXT_foo : enable\n", "#extension");
}

static void t_glsl_abi_types(void) {   // §5.4: doubles, 64-bit integers, subgroups, images
    EXPECT_VIOL("double d;", "double");
    EXPECT_VIOL("dvec3 v;", "double");
    EXPECT_VIOL("dmat4 m;", "double");
    EXPECT_VIOL("uint64_t x;", "int64_t");
    EXPECT_VIOL("int64_t x;", "int64_t");
    EXPECT_VIOL("i64vec2 x;", "int64_t");
    EXPECT_VIOL("u64vec4 x;", "int64_t");
    EXPECT_VIOL("x = subgroupAdd(x);", "subgroup operation");
    EXPECT_VIOL("uint n = gl_SubgroupSize;", "subgroup operation");
    EXPECT_VIOL("uint n = gl_NumSubgroups;", "subgroup operation");
    static const char *const dims[] = { "image2D", "uimage2DArray", "iimageCube", "image2DMSArray", "imageBuffer",
                                        "image1D", "image3D", "image2DRect", "imageCubeArray", "uimage2DMS" };
    for (size_t i = 0; i < sizeof dims / sizeof dims[0]; i++) {
        char t[64];
        snprintf(t, sizeof t, "uniform %s img;", dims[i]);
        EXPECT_VIOL(t, "image type");
    }
    EXPECT_OK("float image2Dx;");                                        // not one of the dimensions
    EXPECT_VIOL("v = imageLoad(i, p);", "image access");
    EXPECT_VIOL("imageStore(i, p, v);", "image access");
    EXPECT_VIOL("imageAtomicAdd(i, p, 1u);", "image access");
    EXPECT_VIOL("ivec2 s = imageSize(i);", "image access");
    EXPECT_VIOL("int n = imageSamples(i);", "image access");
}

static void t_glsl_abi_layouts_blocks(void) {   // §5.4: no set / binding / push constants, no blocks
    EXPECT_VIOL("layout(set = 0, binding = 1) uniform sampler2D t;", "layout(set, binding)");
    EXPECT_VIOL("layout(binding=2) uniform sampler2D t;", "layout(set, binding)");
    EXPECT_VIOL("layout(push_constant) uniform P { vec4 a; } p;", "push_constant");
    EXPECT_VIOL("uniform Block { vec4 a; };", "uniform block");
    EXPECT_VIOL("uniform Block\n{\n vec4 a;\n};", "uniform block");
    EXPECT_VIOL("layout(std430) buffer B { float x[]; };", "buffer block");
    EXPECT_VIOL("readonly buffer B { float x[]; };", "buffer block");
}

static void t_glsl_abi_len(void) {   // only the first len bytes count
    static const char t[] = "float f;\n#version 450\n";
    EXPECT(gfxhost__glsl_abi_violation(t, 9) == NULL);
    EXPECT(gfxhost__glsl_abi_violation(t, (uint32_t)strlen(t)) != NULL);
}

static uint64_t bad(const char *t) { return gfxhost__variants_bad_line(t, strlen(t)); }

static void t_variants_lines_ok(void) {   // §1.5 GFXHOST_VARIANTS_FMT_V1: G vs= fs=, C cs= l=, comments, blanks
    EXPECT_EQ(gfxhost__variants_bad_line(NULL, 0), 0);
    EXPECT_EQ(bad(""), 0);
    EXPECT_EQ(bad("# c\n\nG vs=1a2b fs=3c4d\nC cs=5e l=64\n"), 0);
    EXPECT_EQ(bad("  G vs=1 fs=2\r\n\tC cs=3 l=8\r\n"), 0);             // indent, CRLF
    EXPECT_EQ(bad("G vs=1 fs=2"), 0);                                    // no final newline
    EXPECT_EQ(bad("G\tfs=2 a=16 vs=ABCDEF flags=3\n"), 0);               // any order, other fields, tab, upper hex
    EXPECT_EQ(bad("   \n\t\n  # indented comment\n"), 0);
}

static void t_variants_lines_bad(void) {   // the first malformed line's number (1-based)
    static const struct { const char *t; uint64_t line; } c[] = {
        { "X vs=1 fs=2", 1 },   { "G", 1 },            { "Gvs=1 fs=2", 1 },    { "G vs=0 fs=2", 1 },
        { "G vs=000 fs=2", 1 }, { "G vs= fs=2", 1 },   { "G vs=1", 1 },        { "G vs=0x1 fs=2", 1 },
        { "G vs=1g fs=2", 1 },  { "G avs=1 fs=2", 1 }, { "C cs=1 l=x", 1 },    { "C cs=1", 1 },
        { "C l=8 cs=0", 1 },    { "C cs=1 l=\n", 1 },  { "g vs=1 fs=2", 1 },
        { "G vs=1 fs=2\n# x\n\nbad\n", 4 },           { "C cs=1 l=8\nC cs=2 l=\n", 2 },
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++)
        CHECKF(bad(c[i].t) == c[i].line, "\"%s\": line %llu, want %llu", c[i].t, (unsigned long long)bad(c[i].t),
               (unsigned long long)c[i].line);
}

static void t_variants_len_bounds(void) {   // a text cut at len: the byte after it is not part of the record
    static const char t[] = "C cs=1 l=7";    // l= is the last byte inside len 9; the '7' lies past it
    EXPECT_EQ(gfxhost__variants_bad_line(t, 10), 0);
    static const char g[] = "G vs=1 fs=23";  // fs= ends inside len: "2" counts, "3" does not change it
    EXPECT_EQ(gfxhost__variants_bad_line(g, 11), 0);
    EXPECT_EQ(gfxhost__variants_bad_line(g, 10), 1);                       // "G vs=1 fs=": empty hash
}

static void iface(const char *t, uint32_t in, uint32_t out) {
    uint32_t i = 0xdead, o = 0xbeef;
    gfxhost__glsl_interface(t, (uint32_t)strlen(t), &i, &o);
    CHECKF(i == in && o == out, "\"%s\": in %#x out %#x, want %#x %#x", t, i, o, in, out);
}

static void t_glsl_interface(void) {   // §5.4 v1 stage interface: layout(location = k) ... in|out sets bit k
    uint32_t i = 1, o = 1;
    gfxhost__glsl_interface(NULL, 4, &i, &o);
    EXPECT(i == 0 && o == 0);
    iface("", 0, 0);
    iface("layout(location = 0) in vec2 uv;\nlayout(location = 3) out vec4 c;", 0x1, 0x8);
    iface("layout(location = 0x1f) in float a;", 0x80000000u, 0);
    iface("layout(location = 32) in float a; layout(location = 99) out float b;", 0, 0);   // past bit 31: ignored
    iface("layout(location=2, component=1) flat in float f;", 0x4, 0);
    iface("layout(component = 1, location = 5) out float f;", 0, 0x20);
    iface("layout(location = 1)\nsmooth\nin vec2 a;", 0x2, 0);
    iface("// layout(location = 1) in vec2 a;\n/* layout(location = 2) out vec4 b; */", 0, 0);
    iface("layout(std140) uniform B { vec4 a; };", 0, 0);
    iface("layout(location = 1) uniform sampler2D s;", 0, 0);              // no in/out before the ';'
    iface("layout(location = N) in vec2 a;", 0, 0);                        // not a literal
    iface("layout(location = 4) in vec2 a; layout(location = 4) in vec2 b; layout(location = 6) out vec4 c;",
          0x10, 0x40);
    // only len bytes count, also for a literal that runs up to len
    static const char t[] = "layout(location = 1) in vec2 a; layout(location = 2";
    uint32_t a = 0, b = 0;
    gfxhost__glsl_interface(t, (uint32_t)strlen(t), &a, &b);
    EXPECT(a == 0x2 && b == 0);
}

static const th_case cases[] = {
    TH_CASE(t_glsl_abi_allowed, "CONTRACTS §5.4"),
    TH_CASE(t_glsl_abi_comments, "CONTRACTS §5.4"),
    TH_CASE(t_glsl_abi_directives, "CONTRACTS §5.4"),
    TH_CASE(t_glsl_abi_types, "CONTRACTS §5.4"),
    TH_CASE(t_glsl_abi_layouts_blocks, "CONTRACTS §5.4"),
    TH_CASE(t_glsl_abi_len, "CONTRACTS §1.5"),
    TH_CASE(t_variants_lines_ok, "CONTRACTS §1.5"),
    TH_CASE(t_variants_lines_bad, "CONTRACTS §1.5"),
    TH_CASE(t_variants_len_bounds, "CONTRACTS §1.5"),
    TH_CASE(t_glsl_interface, "CONTRACTS §5.4"),
};
TH_MAIN(cases)

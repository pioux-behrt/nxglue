// gfx-host: ray tracing, the Vulkan side (NXGLUE_RT; gfxhost_rt.h, CONTRACTS section 1.41; design
// research/rt-hooks-design-20261201.md sections 1, 5; the method follows Revivedx/SavageWindRecomp runtime/nvn/vulkan/
// raytrace.c (MIT, main 8b473e85), re-written for gfx-host; nothing copied).
//
// Off (the default): g_rt_on is 0, the draw path tests it once, nothing here runs, nothing is allocated, and the device
// is the one of before (vk_setup.c asks for the ray-query extensions only when NXGLUE_RT is on for the run).
//
// On:
//  - Capture. A depth-tested, unblended triangle-list draw into the scene's depth target (the depth target with the
//    most such draws last frame) uses the vertex shader's capture variant (ShaderKey.rt_cap, translate.c): after the
//    game's own code it stores the final clip position as (x, y, w, z) at its slot in one capture buffer. (x, y, w) is
//    a linear image of the camera's view space with the camera at the origin, so one capture space serves every draw
//    of the scene camera with no camera data at all: a ray through a pixel is (ndc x, ndc y, 1) and its parameter t is
//    the view depth. z rides along for the depth check. Slots: each draw gets the span of its lowest to highest index
//    (times its instances); the per-draw block (RTD_BINDING) says where. A draw is captured only once its variant is
//    built (until then the plain program draws it, as before).
//  - Indices: copied (rebased to the draw's lowest index, instances laid out one after the other) into this frame's
//    third of a host-visible ring; never the game's own buffer.
//  - Meshes: a key from the draw (index address, base vertex, count, instances, vertex program, n-th such draw this
//    frame) and a sample hash of the indices. A known mesh with the same triangles is refitted from this frame's
//    positions; a new or changed one is built (at most 600 000 triangles a frame from nothing; the rest wait a frame).
//    One bottom-level structure per mesh, in one arena (first fit, holes merged), kept 240 frames after last use.
//  - One top-level structure, rebuilt each frame from the frame's meshes (identity transforms: positions are already in
//    capture space).
//  - The speed gate (design section 5, owner 12-01 q6): the first run with the setting on and no cached figure traces a
//    synthetic grid (1 M rays) and times it; the figure is cached per vendor / device / driver in cache/rt-probe.txt.
//    Below GFXHOST_RT_PROBE_OK_MRAYS the level is SLOW: nothing is captured (unless NXGLUE_RT=force) and the menu row
//    is hidden from then on.
//  - Debug view and check (NXGLUE_DEBUG_TEST=rt_view, NXGLUE_DEBUG_LOG=rt_log): one ray a pixel from the camera against the game's
//    scene depth: the traced depth (z / w at the hit, interpolated from the captured vertices) against the depth
//    buffer's value. Classes: exact, close, off, a miss where the game drew geometry, sky.
// Memory: all buffers made once at the first frame from NXGLUE_DEBUG_TEST=rt_mem (default 256 MB); tables are static arrays: no
// allocation per frame or per draw. Threads: everything here runs on the translating thread; the commands go to the
// recorder as one rec_call packet a frame (rt_record), which reads only the packet's copy.
// SPDX-License-Identifier: MIT
#include "exec_int.h"
#include "record.h"
#include "../rt.h"
#include "../../device/device.h"
#include <math.h>
#include <shaderc/shaderc.h>
#include <stdio.h>
#include <sys/stat.h>

int g_rt_on;              // 0 off; 1 the device has ray queries for this run (rt_device_made)
int32_t g_rt_rd[4];       // RTD_BINDING's block for the draw being made: slot offset, instance stride, first instance, last slot

#define RT_SLOTS 3        // frames whose host data may be in flight
#define MAX_GEO 8192      // captured draws a frame
#define MESH_CAP 16384    // mesh table (open addressing; at most half used)
#define MAX_HOLES 4096
#define KEEP_FRAMES 240
#define BUILD_BUDGET 600000u
#define PROBE_N 64        // probe grid: 64 x 64 cells, 8192 triangles
#define PROBE_FROM 120    // the probe waits this many frames (the GPU's clocks up from idle), then
#define PROBE_RUNS 3      // runs on this many frames (the best counts),
#define PROBE_REPS 4      // each PROBE_REPS dispatches of 1 M rays between the timestamps
#define TS_BASE (2 * RT_SLOTS)   // timing queries: 4 a slot after the probe's 2 a slot
enum { LO_TARGET, LO_TOPO, LO_DEPTH, LO_BLEND, LO_SIZE, LO_FULL, LO_RESTART, LO_NOWRITE, LO_FLUSHED, LO_N };

typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceAddress addr; uint8_t *ptr; VkDeviceSize size; } RtBuf;
typedef struct {
    uint64_t key, ihash, seen;
    VkAccelerationStructureKHR as;
    VkDeviceAddress addr;
    VkDeviceSize off, size, scr_build, scr_update;
    uint32_t ntri, nvert;
    uint8_t built;
} Mesh;
typedef struct { uint64_t key, ihash; uint32_t vfirst, nvert, ifirst, ntri; } Geo;
typedef struct { VkAccelerationStructureKHR as; VkDeviceSize off, size; uint64_t seq; } Dead;

static struct {
    bool init_done, init_failed, live;   // live: capturing (probe passed, or forced)
    uint32_t level;
    float mrays;
    int mode;
    PFN_vkCreateAccelerationStructureKHR create_as;
    PFN_vkDestroyAccelerationStructureKHR destroy_as;
    PFN_vkGetAccelerationStructureBuildSizesKHR sizes;
    PFN_vkCmdBuildAccelerationStructuresKHR build;
    PFN_vkGetAccelerationStructureDeviceAddressKHR as_addr;
    PFN_vkGetBufferDeviceAddress buf_addr;
    VkDeviceSize scr_align;
    RtBuf cap, idx, arena, scratch, inst, info, stats, probe_v;
    uint32_t vcap, icap_slot;   // capture slots; indices per ring slot
    VkAccelerationStructureKHR tlas;
    RtBuf tlas_buf;
    VkDeviceSize tlas_scr;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkDescriptorPool dpool;
    VkDescriptorSet set[RT_SLOTS], ao_set[RT_SLOTS];
    VkPipeline check, probe, ao;
    // the frame's structures, when built before its end (rt_ao_trace): what rt_frame_end reports and traces against
    bool flushed;
    uint32_t fb_built, fb_refit, fb_wait, fb_ninst, fb_tris, fb_verts;
    uint8_t slot_ts[RT_SLOTS];   // timestamps written in that slot: 1 builds, 2 + AO trace
    double ms_build, ms_ao;       // GPU ms, mean over the log interval
    uint32_t ms_n;
    VkQueryPool qpool;
    TexBackend view;            // the debug view image
    uint64_t view_frame;        // frame the view was traced for
    // per frame
    uint32_t slot, vcur, icur, ngeo;
    uint64_t fcount, slot_seq[RT_SLOTS];
    uint8_t slot_check[RT_SLOTS], slot_probe[RT_SLOTS];
    uint32_t probe_runs;
    float probe_best;
    Geo geo[MAX_GEO];
    Geo pend;
    bool pend_ok;
    uint32_t left_out[LO_N], captured;
    TexBackend *scene, *tally_b[8];
    VkViewport vp;              // the viewport of this frame's captured draws (the last one; vp_odd: draws with another)
    uint32_t vp_n, vp_odd;
    uint32_t tally_n[8];
    // tables
    Mesh mesh[MESH_CAP];
    uint32_t nmesh, ntomb;
    struct { VkDeviceSize off, size; } hole[MAX_HOLES];
    uint32_t nhole;
    Dead dead[MESH_CAP];
    uint32_t ndead;
    struct { uint64_t key; uint32_t n; uint64_t fr; } ord[4096];
    GfxhostRtStats st;
    uint32_t log_every;
} R;

// ---- settings and caps (rt_wanted runs before the device exists: create_device)
static const char *probe_file = "cache/rt-probe.txt";
static bool probe_cached(float *mrays) {
    FILE *f = fopen(probe_file, "r");
    if (!f) return false;
    char line[128];
    uint32_t id[3];
    gfxhost__vk_rt_ids(g_vk.phys, id);
    bool ok = false;   // (the last matching line: a newer probe wins)
    float m;
    while (fgets(line, sizeof line, f))
        if (gfxhost__rt_probe_line(line, id[0], id[1], id[2], &m)) *mrays = m, ok = true;
    fclose(f);
    return ok;
}

bool rt_wanted(void) {
    R.mode = gfxhost__rt_mode();
    float m = 0;
    R.level = !gfxhost__vk_rt_listed(g_vk.phys) ? GFXHOST_RT_NONE
              : probe_cached(&m) ? (m >= GFXHOST_RT_PROBE_OK_MRAYS ? GFXHOST_RT_OK : GFXHOST_RT_SLOW) : GFXHOST_RT_UNTESTED;
    R.mrays = m;
    gfxhost__rt_set_caps(R.level, R.mrays, false);
    static const char *lv[] = {"none", "slow", "ok", "untested"};
    if (R.mode) LOG("[rt] caps: level %s%s (%.0f Mrays/s), setting %s\n", lv[R.level], R.level == GFXHOST_RT_NONE ? " (no ray queries)" : "",
        R.mrays, R.mode == 2 ? "force" : R.mode ? "on" : "off");
    if (!R.mode || R.level == GFXHOST_RT_NONE) return false;
    if (R.level == GFXHOST_RT_SLOW && R.mode != 2) { LOG("[rt] too slow on this device (probe): off (NXGLUE_RT=force runs it)\n"); return false; }
    return true;
}

void rt_device_made(bool on) {
    g_rt_on = on;
    if (R.mode && R.level != GFXHOST_RT_NONE && !on) LOG("[rt] the device could not be made with ray queries: off\n");
    gfxhost__rt_set_caps(R.level, R.mrays, on);
}

// ---- memory
static bool rt_buf(RtBuf *b, VkDeviceSize size, VkBufferUsageFlags usage, bool host, const char *what) {
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, &b->buf) != VK_SUCCESS) { LOG("[rt] %s: no buffer\n", what); return false; }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_vk.dev, b->buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                      : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t t = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && t == UINT32_MAX; i++)
        if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) t = i;
    VkMemoryAllocateFlagsInfo fi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &fi, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vkAllocateMemory(g_vk.dev, &ai, NULL, &b->mem) != VK_SUCCESS) {
        LOG("[rt] %s: no memory for %llu MB\n", what, (unsigned long long)(size >> 20));
        vkDestroyBuffer(g_vk.dev, b->buf, NULL);
        b->buf = VK_NULL_HANDLE;
        return false;
    }
    vkBindBufferMemory(g_vk.dev, b->buf, b->mem, 0);
    if (host && vkMapMemory(g_vk.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->ptr) != VK_SUCCESS) return false;
    VkBufferDeviceAddressInfo ba = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b->buf};
    b->addr = R.buf_addr(g_vk.dev, &ba);
    b->size = size;
    gfxhost__memtrace_note(what, size, -2);
    return true;
}

// arena: first fit over sorted holes, merged on free
static bool arena_take(VkDeviceSize size, VkDeviceSize *off) {
    size = (size + 255) & ~(VkDeviceSize)255;
    for (uint32_t i = 0; i < R.nhole; i++)
        if (R.hole[i].size >= size) {
            *off = R.hole[i].off;
            R.hole[i].off += size, R.hole[i].size -= size;
            if (!R.hole[i].size) memmove(&R.hole[i], &R.hole[i + 1], (R.nhole - i - 1) * sizeof R.hole[0]), R.nhole--;
            return true;
        }
    return false;
}
static void arena_give(VkDeviceSize off, VkDeviceSize size) {
    size = (size + 255) & ~(VkDeviceSize)255;
    uint32_t i = 0;
    while (i < R.nhole && R.hole[i].off < off) i++;
    bool prev = i > 0 && R.hole[i - 1].off + R.hole[i - 1].size == off, next = i < R.nhole && off + size == R.hole[i].off;
    if (prev && next) { R.hole[i - 1].size += size + R.hole[i].size; memmove(&R.hole[i], &R.hole[i + 1], (R.nhole - i - 1) * sizeof R.hole[0]); R.nhole--; }
    else if (prev) R.hole[i - 1].size += size;
    else if (next) R.hole[i].off = off, R.hole[i].size += size;
    else if (R.nhole < MAX_HOLES) { memmove(&R.hole[i + 1], &R.hole[i], (R.nhole - i) * sizeof R.hole[0]); R.hole[i].off = off, R.hole[i].size = size; R.nhole++; }
}

// ---- shaders (GLSL compiled once at init, SPIR-V 1.4: ray queries need it)
static const char k_common[] =
    "#version 460\n#extension GL_EXT_ray_query : require\nlayout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform accelerationStructureEXT tlas;\n"
    "layout(set = 0, binding = 6) buffer Stats { uint st[16]; };\n";
static const char k_check[] =
    "layout(set = 0, binding = 1) uniform sampler2D depth;\n"
    "layout(set = 0, binding = 2, rgba8) uniform writeonly image2D outv;\n"
    "layout(std430, set = 0, binding = 3) readonly buffer Cap { vec4 cap[]; };\n"
    "layout(std430, set = 0, binding = 4) readonly buffer Idx { uint idx[]; };\n"
    "layout(std430, set = 0, binding = 5) readonly buffer Inf { uvec4 inf[]; };\n"
    "layout(push_constant) uniform P { uvec4 sz; vec4 prm; vec4 vp; vec4 dr; } pc;\n"   // sz: w, h, view, info base; prm.x log2 range;
    // vp: the scene draws' Vulkan viewport (x, y, w, h; h < 0: y up, set_viewport); dr: its depth range (min, max)
    "void main() {\n"
    "  uvec2 p = gl_GlobalInvocationID.xy;\n  if (p.x >= pc.sz.x || p.y >= pc.sz.y) return;\n"
    "  vec2 ndc = ((vec2(p) + 0.5) - pc.vp.xy) / pc.vp.zw * 2.0 - 1.0;\n"   // (the inverse of the viewport transform)
    "  if (any(greaterThan(abs(ndc), vec2(1.0)))) { if (pc.sz.z != 0u) imageStore(outv, ivec2(p), vec4(0.0, 0.0, 0.0, 1.0)); return; }\n"
    "  float d = texelFetch(depth, ivec2(p), 0).r;\n"
    "  bool sky = d == 1.0 || d == 0.0;\n"
    "  if (pc.dr.y != pc.dr.x) d = (d - pc.dr.x) / (pc.dr.y - pc.dr.x);\n"
    "  rayQueryEXT q;\n  rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xFF, vec3(0.0), 0.0, vec3(ndc, 1.0), 1e30);\n"
    "  while (rayQueryProceedEXT(q)) {}\n"
    "  bool hit = rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT;\n"
    "  float t = 0.0, dt = -1.0;\n"
    "  if (hit) {\n"
    "    t = rayQueryGetIntersectionTEXT(q, true);\n"
    "    uvec4 f = inf[pc.sz.w + uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true))];\n"
    "    uint b3 = f.y + 3u * uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));\n"
    "    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, true);\n"
    "    float z = cap[f.x + idx[b3]].w * (1.0 - b.x - b.y) + cap[f.x + idx[b3 + 1u]].w * b.x + cap[f.x + idx[b3 + 2u]].w * b.y;\n"
    "    dt = t > 0.0 ? z / t : -1.0;\n"
    "  }\n"
    "  uint cls; vec3 c;\n"   // 1 sky, 2 sky hit, 3 miss, 4 exact, 5 close, 6 off
    "  float e = abs(dt - d);\n"
    "  if (sky) cls = hit ? 2u : 1u; else if (!hit) cls = 3u; else cls = e <= max(2e-5, 1e-4 * abs(d)) ? 4u : e <= 1e-2 ? 5u : 6u;\n"
    "  atomicAdd(st[0], 1u);\n  atomicAdd(st[cls], 1u);\n"
    "  if (pc.sz.z == 2u) c = cls == 1u ? vec3(0.05, 0.05, 0.25) : cls == 2u ? vec3(0.0, 0.8, 0.8) : cls == 3u ? vec3(0.9, 0.0, 0.9)\n"
    "                       : cls == 4u ? vec3(0.1, 0.8, 0.1) : cls == 5u ? vec3(0.9, 0.8, 0.1) : vec3(0.9, 0.1, 0.1);\n"
    "  else if (hit) { float g = 1.0 - clamp(log2(1.0 + t) / pc.prm.x, 0.0, 1.0); c = vec3(g, g * 0.92, g * 0.8); }\n"
    "  else c = vec3(0.05, 0.05, 0.25);\n"
    "  if (pc.sz.z != 0u) imageStore(outv, ivec2(p), vec4(c, 1.0));\n"
    "}\n";
static const char k_probe[] =   // 1024 x 1024 rays down onto the grid from above, slightly tilted (a hit count keeps them live)
    "void main() {\n"
    "  uvec2 p = gl_GlobalInvocationID.xy;\n"
    "  uint h = p.x * 1973u + p.y * 9277u + 26699u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;\n"
    "  vec2 j = vec2(float(h & 1023u), float((h >> 10) & 1023u)) / 1023.0 - 0.5;\n"
    "  vec3 o = vec3(vec2(p) / 1024.0 * 64.0, 20.0);\n"
    "  rayQueryEXT q;\n  rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xFF, o, 0.0, normalize(vec3(j, -1.0)), 1e4);\n"
    "  while (rayQueryProceedEXT(q)) {}\n"
    "  if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT) atomicAdd(st[15], 1u);\n"
    "}\n";

// ray-traced AO (rt_ao_trace): per half-size pixel one ray from the camera to the surface (the captured triangle: its
// position and face normal; cap[] holds (x, y, w, z)), then prm.w cosine-weighted rays over the normal's hemisphere, prm.z long, any hit occludes.
// Capture space (x, y, w) is view space scaled by the projection's (P00, P11, 1): positions and normals are taken back
// to view space (s = 1 / (P00, P11, 1)) and the rays sent through capture space as (o / s, d / s), so t stays in view units.
static const char k_ao[] =
    "layout(set = 0, binding = 1) uniform sampler2D zh;\n"
    "layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D outv;\n"
    "layout(std430, set = 0, binding = 3) readonly buffer Cap { vec4 cap[]; };\n"
    "layout(std430, set = 0, binding = 4) readonly buffer Idx { uint idx[]; };\n"
    "layout(std430, set = 0, binding = 5) readonly buffer Inf { uvec4 inf[]; };\n"
    "layout(push_constant) uniform P { uvec4 sz; vec4 prm; vec4 vp; vec4 dr; } pc;\n"   // sz: w, h, frame, info base;
    // prm: P00, P11, radius (view units), rays; vp: the scene draws' viewport (full size); dr.x: power
    "uint hsh(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }\n"
    "void main() {\n"
    "  uvec2 p = gl_GlobalInvocationID.xy;\n  if (p.x >= pc.sz.x || p.y >= pc.sz.y) return;\n"
    "  float z = texelFetch(zh, ivec2(p), 0).r;\n"
    "  vec2 ndc = ((vec2(p) * 2.0 + 1.0) - pc.vp.xy) / pc.vp.zw * 2.0 - 1.0;\n"
    "  float vis = 1.0;\n"
    "  if (all(lessThanEqual(abs(ndc), vec2(1.0)))) {\n"
    "    rayQueryEXT q;\n    rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xFF, vec3(0.0), 0.0, vec3(ndc, 1.0), 1e30);\n"
    "    while (rayQueryProceedEXT(q)) {}\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT) {\n"
    "      uvec4 f = inf[pc.sz.w + uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true))];\n"
    "      uint b3 = f.y + 3u * uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));\n"
    "      vec2 bc = rayQueryGetIntersectionBarycentricsEXT(q, true);\n"
    "      vec3 s = vec3(1.0 / pc.prm.x, 1.0 / pc.prm.y, 1.0);\n"
    "      vec3 A = cap[f.x + idx[b3]].xyz * s, B = cap[f.x + idx[b3 + 1u]].xyz * s, C = cap[f.x + idx[b3 + 2u]].xyz * s;\n"
    "      vec3 H = A * (1.0 - bc.x - bc.y) + B * bc.x + C * bc.y;\n"
    "      vec3 N = cross(B - A, C - A);\n"
    "      if (dot(N, N) > 1e-20) {\n"
    "        N = normalize(N);\n        if (dot(N, H) > 0.0) N = -N;\n"   // (facing the camera at the origin)
    "        vec3 T = normalize(abs(N.x) > 0.5 ? cross(N, vec3(0.0, 1.0, 0.0)) : cross(N, vec3(1.0, 0.0, 0.0))), U = cross(N, T);\n"
    "        float r = pc.prm.z;\n        uint n = max(uint(pc.prm.w), 1u);\n"
    "        vec3 o = H + N * (2e-3 * H.z + 1e-3 * r);\n"
    "        uint seed = hsh(p.x * 1973u + p.y * 9277u + hsh(pc.sz.z) * 26699u);\n"
    "        float occ = 0.0;\n"
    "        for (uint i = 0u; i < n; i++) {\n"
    "          uint h1 = hsh(seed + i * 0x9e3779b9u), h2 = hsh(h1 ^ 0x85ebca6bu);\n"
    "          float u1 = float(h1 & 0xffffu) / 65536.0, ph = 6.2831853 * float(h2 & 0xffffu) / 65536.0, rr = sqrt(u1);\n"
    "          vec3 d = T * (rr * cos(ph)) + U * (rr * sin(ph)) + N * sqrt(max(0.0, 1.0 - u1));\n"
    "          rayQueryEXT q2;\n"
    "          rayQueryInitializeEXT(q2, tlas, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0xFF, o / s, 0.0, d / s, r);\n"
    "          while (rayQueryProceedEXT(q2)) {}\n"
    "          if (rayQueryGetIntersectionTypeEXT(q2, true) == gl_RayQueryCommittedIntersectionTriangleEXT) {\n"
    "            float t = rayQueryGetIntersectionTEXT(q2, true) / r;\n"
    "            occ += 1.0 - t * t;\n"   // (nearer occluders count more: a soft edge at the range)
    "          }\n"
    "        }\n"
    "        vis = pow(clamp(1.0 - occ / float(n), 0.0, 1.0), pc.dr.x);\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "  imageStore(outv, ivec2(p), vec4(max(vis, 0.03), z, 0.0, 1.0));\n"
    "}\n";
static VkPipeline rt_pipe(const char *body, const char *name) {
    static char src[8192];
    snprintf(src, sizeof src, "%s%s", k_common, body);
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compile_options_set_target_spirv(o, shaderc_spirv_version_1_4);
    shaderc_compile_options_set_optimization_level(o, shaderc_optimization_level_performance);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(comp, src, strlen(src), shaderc_compute_shader, name, "main", o);
    VkPipeline p = VK_NULL_HANDLE;
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success)
        LOG("[rt] %s: GLSL compile failed: %s\n", name, shaderc_result_get_error_message(r));
    else {
        VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = shaderc_result_get_length(r),
                                       .pCode = (const uint32_t *)shaderc_result_get_bytes(r)};
        VkShaderModule m;
        if (vkCreateShaderModule(g_vk.dev, &mi, NULL, &m) == VK_SUCCESS) {
            VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = R.pl,
                .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}};
            if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
            vkDestroyShaderModule(g_vk.dev, m, NULL);
        }
    }
    shaderc_result_release(r);
    shaderc_compile_options_release(o);
    shaderc_compiler_release(comp);
    return p;
}

// ---- init (first frame end; once)
static bool rt_init(void) {
    R.init_done = true;
#define RT_FN(f, n) (R.f = (void *)vkGetDeviceProcAddr(g_vk.dev, n))
    RT_FN(create_as, "vkCreateAccelerationStructureKHR"), RT_FN(destroy_as, "vkDestroyAccelerationStructureKHR");
    RT_FN(sizes, "vkGetAccelerationStructureBuildSizesKHR"), RT_FN(build, "vkCmdBuildAccelerationStructuresKHR");
    RT_FN(as_addr, "vkGetAccelerationStructureDeviceAddressKHR"), RT_FN(buf_addr, "vkGetBufferDeviceAddress");
    if (!R.buf_addr) RT_FN(buf_addr, "vkGetBufferDeviceAddressKHR");
#undef RT_FN
    if (!R.create_as || !R.destroy_as || !R.sizes || !R.build || !R.as_addr || !R.buf_addr) { LOG("[rt] entry points missing: off\n"); return false; }
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ap};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
    R.scr_align = ap.minAccelerationStructureScratchOffsetAlignment ? ap.minAccelerationStructureScratchOffsetAlignment : 256;
    // budget split (MB): capture 1/4, index ring 3/16, arena 3/8, scratch 1/8, the rest small
    VkDeviceSize mb = (VkDeviceSize)gfxhost__rt_mem_mb() << 20;
    R.vcap = (uint32_t)(mb / 4 / 16);
    R.icap_slot = (uint32_t)(mb * 3 / 16 / RT_SLOTS / 4);
    const VkBufferUsageFlags asin = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bool ok = rt_buf(&R.cap, (VkDeviceSize)R.vcap * 16, asin, false, "rt capture") &&
              rt_buf(&R.idx, (VkDeviceSize)R.icap_slot * 4 * RT_SLOTS, asin, true, "rt indices") &&
              rt_buf(&R.arena, mb * 3 / 8, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, "rt structures") &&
              rt_buf(&R.scratch, mb / 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false, "rt scratch") &&
              rt_buf(&R.inst, (VkDeviceSize)MAX_GEO * RT_SLOTS * sizeof(VkAccelerationStructureInstanceKHR), asin, true, "rt instances") &&
              rt_buf(&R.info, (VkDeviceSize)MAX_GEO * RT_SLOTS * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, "rt instance info") &&
              rt_buf(&R.stats, 64 * RT_SLOTS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, "rt stats") &&
              rt_buf(&R.probe_v, (PROBE_N + 1) * (PROBE_N + 1) * 16 + PROBE_N * PROBE_N * 6 * 4, asin, true, "rt probe");
    if (!ok) return false;
    R.hole[0].off = 0, R.hole[0].size = R.arena.size, R.nhole = 1;
    memset(R.stats.ptr, 0, R.stats.size);
    // the top-level structure, sized once for MAX_GEO instances
    VkAccelerationStructureGeometryKHR tg = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry.instances = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR}};
    VkAccelerationStructureBuildGeometryInfoKHR tb = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1, .pGeometries = &tg};
    VkAccelerationStructureBuildSizesInfoKHR ts = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    uint32_t mg = MAX_GEO;
    R.sizes(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tb, &mg, &ts);
    if (!rt_buf(&R.tlas_buf, ts.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false, "rt top level")) return false;
    R.tlas_scr = ts.buildScratchSize;
    VkAccelerationStructureCreateInfoKHR tc = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = R.tlas_buf.buf,
        .size = ts.accelerationStructureSize, .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR};
    if (R.create_as(g_vk.dev, &tc, NULL, &R.tlas) != VK_SUCCESS) return false;
    // descriptors and pipelines
    VkDescriptorSetLayoutBinding b[7] = {
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 7, .pBindings = b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &R.dsl) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &R.dsl,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(g_vk.dev, &pli, NULL, &R.pl) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2 * RT_SLOTS}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * RT_SLOTS},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 * RT_SLOTS}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 * RT_SLOTS}};
    VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2 * RT_SLOTS, .poolSizeCount = 4, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(g_vk.dev, &dpi, NULL, &R.dpool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout ls[RT_SLOTS] = {R.dsl, R.dsl, R.dsl};
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = R.dpool,
                                       .descriptorSetCount = RT_SLOTS, .pSetLayouts = ls};
    if (vkAllocateDescriptorSets(g_vk.dev, &dai, R.set) != VK_SUCCESS) return false;
    if (vkAllocateDescriptorSets(g_vk.dev, &dai, R.ao_set) != VK_SUCCESS) return false;   // (the AO trace's: mid-frame, apart from the check's)
    R.check = rt_pipe(k_check, "rt_check.comp"), R.probe = rt_pipe(k_probe, "rt_probe.comp");
    if (!R.check || !R.probe) return false;
    R.ao = rt_pipe(k_ao, "rt_ao.comp");   // (none: rt_ao_trace says no, XeGTAO runs)
    // timestamps: 2 a slot for the probe, then 4 a slot (TS_BASE): around the builds, around the AO trace
    VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 6 * RT_SLOTS};
    if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &R.qpool) != VK_SUCCESS) return false;
    // the probe grid (host data, once)
    float *v = (float *)R.probe_v.ptr;
    for (int y = 0; y <= PROBE_N; y++)
        for (int x = 0; x <= PROBE_N; x++) {
            uint32_t h = (uint32_t)(x * 73856093 ^ y * 19349663);
            float *q = v + (y * (PROBE_N + 1) + x) * 4;
            q[0] = (float)x, q[1] = (float)y, q[2] = (float)(h % 1000) / 500.0f, q[3] = 0;
        }
    uint32_t *ix = (uint32_t *)(R.probe_v.ptr + (PROBE_N + 1) * (PROBE_N + 1) * 16);
    for (int y = 0, k = 0; y < PROBE_N; y++)
        for (int x = 0; x < PROBE_N; x++) {
            uint32_t a = (uint32_t)(y * (PROBE_N + 1) + x), c = a + PROBE_N + 1;
            ix[k++] = a, ix[k++] = a + 1, ix[k++] = c, ix[k++] = a + 1, ix[k++] = c + 1, ix[k++] = c;
        }
    const char *le = gfxhost__getenv("NXGLUE_DEBUG_LOG:rt_log");
    R.log_every = le && *le ? (uint32_t)atoi(le) : 60;
    R.live = R.level == GFXHOST_RT_OK || (R.mode == 2 && R.level != GFXHOST_RT_UNTESTED);
    R.vcur = 1;   // (slot 0 and the last slot: where a refused draw's stores land)
    LOG("[rt] on: capture %u vertices, indices %u a frame, structures %llu MB, scratch %llu MB (NXGLUE_DEBUG_TEST=rt_mem %u MB)%s\n", R.vcap,
        R.icap_slot, (unsigned long long)(R.arena.size >> 20), (unsigned long long)(R.scratch.size >> 20), gfxhost__rt_mem_mb(),
        R.live ? "" : "; the speed probe runs first");
    return true;
}

// ---- the draw path (translating thread)
static uint64_t mix64(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); h *= 0xff51afd7ed558ccdull; return h ^ (h >> 33); }

bool rt_draw_wanted(const CmdRec *r, bool indexed) {
    if (!R.live || g_ind.on) return false;
    if (R.flushed) { R.left_out[LO_FLUSHED]++; return false; }   // (the frame's structures are built: rt_ao_trace)
    NvnTexture *dt = st.rt.depth;
    if (!dt || !dt->backend || !st.ds[0]) { R.left_out[LO_DEPTH]++; return false; }
    if ((uint32_t)r->x[0] != 4) { R.left_out[LO_TOPO]++; return false; }   // (NVN triangle lists only)
    TexBackend *db = dt->backend;
    int i = 0;
    while (i < 8 && R.tally_b[i] && R.tally_b[i] != db) i++;
    if (i < 8) R.tally_b[i] = db, R.tally_n[i]++;
    if (db != R.scene) { R.left_out[LO_TARGET]++; return false; }
    if (st.rt.ncolor && st.rt.color[0] && (st.color_state[0] & 1)) { R.left_out[LO_BLEND]++; return false; }
    // no depth write: occlusion-query boxes, bounding-volume proxies, decals; not the scene's surfaces
    if (!st.ds[1]) { R.left_out[LO_NOWRITE]++; return false; }
    uint64_t count = r->x[2], inst = indexed ? r->x[6] : r->x[4];
    if (!inst) inst = 1;
    if (count < 3 || count % 3 || count * inst > BUILD_BUDGET) { R.left_out[LO_SIZE]++; return false; }
    if (R.ngeo >= MAX_GEO) { R.left_out[LO_FULL]++; return false; }
    return true;
}

// (exec_draw.c, a captured draw, after its set_viewport) the viewport the scene's depth was drawn with
void rt_draw_viewport(void) {
    if (R.vp_n && memcmp(&R.vp, &ss.vp, sizeof R.vp)) R.vp_odd++;
    R.vp = ss.vp, R.vp_n++;
}

static uint64_t index_hash(const uint8_t *p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    if (n <= 96) { for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull; return h; }
    const size_t at[3] = {0, n / 2 - 16, n - 32};
    for (int k = 0; k < 3; k++) for (size_t i = 0; i < 32; i++) h = (h ^ p[at[k] + i]) * 0x100000001B3ull;
    return h;
}

void rt_draw_capture(const CmdRec *r, bool indexed) {
    const int32_t last = (int32_t)R.vcap - 1;
    g_rt_rd[0] = last, g_rt_rd[1] = 0, g_rt_rd[2] = 0, g_rt_rd[3] = last;   // (refused: every store lands in the last slot)
    R.pend_ok = false;
    uint32_t count = (uint32_t)r->x[2], inst, inst0, lo = 0, hi = 0, isz = 0;
    int32_t bv = 0;
    const uint8_t *src = NULL;
    if (indexed) {
        uint32_t it = (uint32_t)r->x[1];
        isz = it == 0 ? 1 : it == 1 ? 2 : 4;
        src = (const uint8_t *)(uintptr_t)r->x[3];
        bv = (int32_t)r->x[4], inst0 = (uint32_t)r->x[5], inst = r->x[6] ? (uint32_t)r->x[6] : 1;
        uint32_t restart = isz == 1 ? 0xFFu : isz == 2 ? 0xFFFFu : 0xFFFFFFFFu;
        lo = UINT32_MAX;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t v = isz == 1 ? src[i] : isz == 2 ? ((const uint16_t *)src)[i] : ((const uint32_t *)src)[i];
            if (st.prim_restart && v == restart) { R.left_out[LO_RESTART]++; return; }
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    } else {
        uint32_t first = (uint32_t)r->x[1];
        inst0 = (uint32_t)r->x[3], inst = r->x[4] ? (uint32_t)r->x[4] : 1;
        lo = first, hi = first + count - 1;
    }
    uint32_t nv = hi - lo + 1;
    if (nv >= (1u << 21) || (uint64_t)nv * inst >= (1u << 22)) { R.left_out[LO_SIZE]++; return; }
    uint32_t total = nv * inst, nidx = count * inst;
    if ((uint64_t)R.vcur + total > (uint64_t)R.vcap - 1 || (uint64_t)R.icur + nidx > R.icap_slot) { R.left_out[LO_FULL]++; return; }
    uint32_t *dst = (uint32_t *)R.idx.ptr + (size_t)R.slot * R.icap_slot + R.icur;
    for (uint32_t k = 0; k < inst; k++)
        for (uint32_t i = 0; i < count; i++) {
            uint32_t v = !indexed ? lo + i : isz == 1 ? src[i] : isz == 2 ? ((const uint16_t *)src)[i] : ((const uint32_t *)src)[i];
            dst[k * count + i] = v - lo + k * nv;
        }
    uint64_t key = mix64(mix64(mix64(mix64(indexed ? r->x[3] : r->x[1], (uint64_t)(uint32_t)bv), (uint64_t)count << 8 | isz),
                               inst), st.program ? st.program->stages[0].code_addr : 0);
    uint32_t oi = (uint32_t)(key & 4095), n = 0;   // the n-th draw of that mesh this frame (a small table; a clash only splits keys)
    if (R.ord[oi].fr == R.fcount + 1 && R.ord[oi].key == key) n = ++R.ord[oi].n;
    else R.ord[oi].key = key, R.ord[oi].n = 0, R.ord[oi].fr = R.fcount + 1;
    key = mix64(key, n) | 2;   // (0 empty, 1 tomb)
    uint64_t ih = mix64(mix64(indexed ? index_hash(src, (size_t)count * isz) : count, inst), nv);
    R.pend = (Geo){.key = key, .ihash = ih, .vfirst = R.vcur, .nvert = total, .ifirst = R.slot * R.icap_slot + R.icur, .ntri = nidx / 3};
    R.pend_ok = true;
    g_rt_rd[0] = (int32_t)R.vcur - (int32_t)lo - (indexed ? bv : 0), g_rt_rd[1] = (int32_t)nv, g_rt_rd[2] = (int32_t)inst0;
}

void rt_draw_commit(void) {
    if (!R.pend_ok) return;
    R.pend_ok = false;
    R.geo[R.ngeo++] = R.pend;
    R.vcur += R.pend.nvert;
    R.icur += R.pend.ntri * 3;
    R.captured++;
}

VkDescriptorBufferInfo rt_cap_info(void) {
    return (VkDescriptorBufferInfo){R.cap.buf ? R.cap.buf : VK_NULL_HANDLE, 0, R.cap.buf ? R.cap.size : VK_WHOLE_SIZE};
}

TexBackend *rt_view_image(void) {
    return R.view.image && gfxhost__rt_view() && R.view_frame + 2 >= R.fcount ? &R.view : NULL;
}

// ---- the mesh table
static Mesh *mesh_find(uint64_t key, bool add) {
    uint32_t i = (uint32_t)(key * 0x9E3779B97F4A7C15ull >> 50) & (MESH_CAP - 1), tomb = UINT32_MAX;
    for (uint32_t k = 0; k < MESH_CAP; k++, i = (i + 1) & (MESH_CAP - 1)) {
        if (R.mesh[i].key == key) return &R.mesh[i];
        if (R.mesh[i].key == 1 && tomb == UINT32_MAX) tomb = i;
        if (!R.mesh[i].key) {
            if (!add || R.nmesh >= MESH_CAP / 2) return NULL;
            if (tomb != UINT32_MAX) i = tomb, R.ntomb--;
            R.mesh[i] = (Mesh){.key = key};
            R.nmesh++;
            return &R.mesh[i];
        }
    }
    return NULL;
}
static void mesh_drop(Mesh *m, uint64_t seq) {
    if (m->as && R.ndead < MESH_CAP) R.dead[R.ndead++] = (Dead){m->as, m->off, m->size, seq};
    m->as = VK_NULL_HANDLE, m->built = 0;
}
static void mesh_evict(Mesh *m, uint64_t seq) {
    mesh_drop(m, seq);
    m->key = 1, R.nmesh--, R.ntomb++;
}
static void dead_sweep(void) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < R.ndead; i++)
        if (vk_seq_done(R.dead[i].seq)) R.destroy_as(g_vk.dev, R.dead[i].as, NULL), arena_give(R.dead[i].off, R.dead[i].size);
        else R.dead[k++] = R.dead[i];
    R.ndead = k;
}

// ---- the packet: everything rt_record needs, by value; pointers rebuilt from it
typedef struct {
    uint32_t nb, ntop, dispatch, gx, gy, ts_q;   // dispatch: how many times; ts_q: the first of two timestamp queries around them, or ~0
    uint32_t ts_b;                               // the first of two timestamp queries around the builds, or ~0
    VkPipeline pipe;
    VkPipelineLayout pl;
    VkDescriptorSet set;
    uint32_t pc[16];
    VkAccelerationStructureBuildGeometryInfoKHR top;
    VkAccelerationStructureGeometryKHR top_geo;
    VkAccelerationStructureBuildRangeInfoKHR top_range;
    PFN_vkCmdBuildAccelerationStructuresKHR build;
} RecHdr;
typedef struct { VkAccelerationStructureBuildGeometryInfoKHR info; VkAccelerationStructureGeometryKHR geo; VkAccelerationStructureBuildRangeInfoKHR range; } RecBuild;
static struct { RecHdr h; RecBuild b[MAX_GEO + 1]; } pkt;

static void barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    g_vk.fn.CmdPipelineBarrier2(cb, &di);
}

// (recorder thread, or this thread with the recorder off) the frame's builds, the top level, the probe / check
static void rt_record(VkCommandBuffer cb, const void *data) {
    static const VkAccelerationStructureBuildRangeInfoKHR *rp[MAX_GEO + 1];
    static VkAccelerationStructureBuildGeometryInfoKHR infos[MAX_GEO + 1];
    const RecHdr *h = data;
    const RecBuild *b = (const RecBuild *)((const uint8_t *)data + sizeof(RecHdr));
    barrier_all(cb);
    if (h->ts_b != ~0u) vkCmdResetQueryPool(cb, R.qpool, h->ts_b, 2), vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, R.qpool, h->ts_b);
    if (h->nb) {
        for (uint32_t i = 0; i < h->nb; i++) infos[i] = b[i].info, infos[i].pGeometries = &b[i].geo, rp[i] = &b[i].range;
        h->build(cb, h->nb, infos, rp);
        barrier_all(cb);
    }
    if (h->ntop) {
        infos[0] = h->top, infos[0].pGeometries = &h->top_geo, rp[0] = &h->top_range;
        h->build(cb, 1, infos, rp);
        barrier_all(cb);
    }
    if (h->ts_b != ~0u) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, R.qpool, h->ts_b + 1);
    if (h->dispatch) {
        if (h->ts_q != ~0u) vkCmdResetQueryPool(cb, R.qpool, h->ts_q, 2), vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, R.qpool, h->ts_q);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, h->pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, h->pl, 0, 1, &h->set, 0, NULL);
        vkCmdPushConstants(cb, h->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, h->pc);
        for (uint32_t i = 0; i < h->dispatch; i++) vkCmdDispatch(cb, h->gx, h->gy, 1);   // (the probe's dispatches only read)
        if (h->ts_q != ~0u) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, R.qpool, h->ts_q + 1);
        barrier_all(cb);
    }
}

static void blas_info(RecBuild *o, const Geo *g, const Mesh *m, bool update, VkDeviceAddress scr) {
    o->geo = (VkAccelerationStructureGeometryKHR){.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR, .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
        .geometry.triangles = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexStride = 16, .maxVertex = g->nvert ? g->nvert - 1 : 0,
            .vertexData.deviceAddress = R.cap.addr + (VkDeviceAddress)g->vfirst * 16, .indexType = VK_INDEX_TYPE_UINT32,
            .indexData.deviceAddress = R.idx.addr + (VkDeviceAddress)g->ifirst * 4}};
    o->info = (VkAccelerationStructureBuildGeometryInfoKHR){.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR,
        .mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .srcAccelerationStructure = update ? m->as : VK_NULL_HANDLE, .dstAccelerationStructure = m->as, .geometryCount = 1,
        .scratchData.deviceAddress = scr};
    o->range = (VkAccelerationStructureBuildRangeInfoKHR){.primitiveCount = g->ntri};
}

// a mesh's structure: sizes, arena place, the object (false: no room this frame)
static bool mesh_make(Mesh *m, const Geo *g) {
    RecBuild t;
    blas_info(&t, g, m, false, 0);
    t.info.pGeometries = &t.geo;
    VkAccelerationStructureBuildSizesInfoKHR sz = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    R.sizes(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &t.info, &g->ntri, &sz);
    VkDeviceSize off;
    if (!arena_take(sz.accelerationStructureSize, &off)) return false;
    VkAccelerationStructureCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = R.arena.buf,
        .offset = off, .size = sz.accelerationStructureSize, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR};
    if (R.create_as(g_vk.dev, &ci, NULL, &m->as) != VK_SUCCESS) { arena_give(off, sz.accelerationStructureSize); m->as = VK_NULL_HANDLE; return false; }
    VkAccelerationStructureDeviceAddressInfoKHR ai = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = m->as};
    m->addr = R.as_addr(g_vk.dev, &ai);
    m->off = off, m->size = sz.accelerationStructureSize, m->scr_build = sz.buildScratchSize, m->scr_update = sz.updateScratchSize;
    m->ntri = g->ntri, m->nvert = g->nvert, m->built = 0;
    return true;
}

static void set_write(uint32_t slot, VkImageView depth_view) {
    VkWriteDescriptorSetAccelerationStructureKHR wa = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                                                       .accelerationStructureCount = 1, .pAccelerationStructures = &R.tlas};
    VkDescriptorBufferInfo bb[4] = {{R.cap.buf, 0, VK_WHOLE_SIZE}, {R.idx.buf, 0, VK_WHOLE_SIZE}, {R.info.buf, 0, VK_WHOLE_SIZE},
                                    {R.stats.buf, (VkDeviceSize)slot * 64, 64}};
    VkDescriptorImageInfo di = {vk_default_sampler(false), depth_view, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo oi = {VK_NULL_HANDLE, R.view.image ? vk_image_view(&R.view, VK_IMAGE_VIEW_TYPE_2D, R.view.format, 0, 1, 0, 1,
                                (VkComponentMapping){0}, VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[7];
    uint32_t n = 0;
    w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &wa, .dstSet = R.set[slot], .dstBinding = 0,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR};
    if (depth_view) w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.set[slot], .dstBinding = 1,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di};
    if (oi.imageView) w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.set[slot], .dstBinding = 2,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &oi};
    for (uint32_t i = 0; i < 4; i++)
        w[n++] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.set[slot], .dstBinding = 3 + i,
                                        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bb[i]};
    vkUpdateDescriptorSets(g_vk.dev, n, w, 0, NULL);
}

static bool depth_fmt(VkFormat f) {
    return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 ||
           f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT;
}

// results of the slot whose GPU work is done (its next use is the coming frame)
static void slot_results(uint32_t s) {
    const uint32_t *c = (const uint32_t *)(R.stats.ptr + s * 64);
    if (R.slot_probe[s]) {
        uint64_t ts[2] = {0, 0};
        float mr = 0;
        if (vkGetQueryPoolResults(g_vk.dev, R.qpool, 2 * s, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] > ts[0]) {
            double ns = (double)(ts[1] - ts[0]) * g_vk.props.limits.timestampPeriod;
            mr = (float)(PROBE_REPS * 1024.0 * 1024.0 / (ns * 1e-9) / 1e6);
        }
        R.slot_probe[s] = 0;
        if (mr > R.probe_best) R.probe_best = mr;
        if (++R.probe_runs < PROBE_RUNS) {
            LOG("[rt] speed probe run %u: %.0f Mrays/s\n", R.probe_runs, mr);
            goto check;
        }
        mr = R.probe_best;
        R.mrays = mr;
        R.level = mr >= GFXHOST_RT_PROBE_OK_MRAYS ? GFXHOST_RT_OK : GFXHOST_RT_SLOW;
        mkdir("cache", 0777);
        FILE *f = fopen(probe_file, "a");
        uint32_t id[3];
        gfxhost__vk_rt_ids(g_vk.phys, id);
        if (f) { fprintf(f, "%x %x %x %.1f\n", id[0], id[1], id[2], mr); fclose(f); }
        R.live = R.level == GFXHOST_RT_OK || R.mode == 2;
        LOG("[rt] speed probe: %.0f Mrays/s (best of %u; %u of %u rays hit; gate %.0f): %s%s\n", mr, PROBE_RUNS, c[15], PROBE_REPS << 20, GFXHOST_RT_PROBE_OK_MRAYS,
            R.level == GFXHOST_RT_OK ? "ok" : "slow", R.live ? ", capturing" : ": off (NXGLUE_RT=force runs it)");
        gfxhost__rt_set_caps(R.level, R.mrays, true);
    }
check:
    for (int k = 0; k < 2; k++) {   // GPU ms: builds (bottom + top levels), the AO trace
        if (!(R.slot_ts[s] & (1u << k))) continue;
        uint64_t ts[2] = {0, 0};
        if (vkGetQueryPoolResults(g_vk.dev, R.qpool, TS_BASE + 4 * s + 2 * k, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[1] > ts[0]) {
            double ms = (double)(ts[1] - ts[0]) * g_vk.props.limits.timestampPeriod * 1e-6;
            if (k) R.ms_ao += ms; else R.ms_build += ms, R.ms_n++;
        }
    }
    R.slot_ts[s] = 0;
    if (R.slot_check[s] && c[0]) {
        uint32_t geo = c[3] + c[4] + c[5] + c[6];
        float g = geo ? (float)geo : 1.0f;
        R.st.check_exact = c[4] / g, R.st.check_close = c[5] / g, R.st.check_off = c[6] / g, R.st.check_miss = c[3] / g;
        if (R.log_every && R.st.frames % R.log_every < RT_SLOTS)
            LOG("[rt] check: %u px, sky %u (rays hit %u), geometry %u: exact %.1f%%, close %.1f%%, off %.1f%%, miss %.1f%%\n", c[0], c[1],
                c[2], geo, 100 * R.st.check_exact, 100 * R.st.check_close, 100 * R.st.check_off, 100 * R.st.check_miss);
    }
    R.slot_check[s] = 0;
    memset(R.stats.ptr + s * 64, 0, 64);
}

// the frame's bottom levels (meshes: the captured draws; else only the instances already written, the probe's) and its
// top level into h; figures in R.fb_*
static void rt_build(uint32_t s, RecHdr *h, uint64_t seq, uint32_t ninst, bool meshes) {
    VkAccelerationStructureInstanceKHR *ins = (VkAccelerationStructureInstanceKHR *)R.inst.ptr + (size_t)s * MAX_GEO;
    uint32_t *inf = (uint32_t *)R.info.ptr + (size_t)s * MAX_GEO * 4;
    uint32_t built = 0, refit = 0, wait = 0, tris = 0, verts = 0;
    VkDeviceSize scr = 0;
    uint64_t tris_built = 0;
    for (uint32_t i = 0; i < R.ngeo && meshes; i++) {
        const Geo *g = &R.geo[i];
        Mesh *m = mesh_find(g->key, true);
        if (!m || m->seen == R.fcount + 1) { wait++; continue; }   // (no room, or the same key twice this frame)
        if (m->as && (m->ihash != g->ihash || m->ntri != g->ntri || m->nvert != g->nvert)) mesh_drop(m, seq);   // (other triangles)
        m->ihash = g->ihash, m->seen = R.fcount + 1;
        bool update = m->as && m->built;
        if (!update && (tris_built && tris_built + g->ntri > BUILD_BUDGET)) { wait++; continue; }
        if (!m->as && !mesh_make(m, g)) { wait++; continue; }
        VkDeviceSize need = update ? m->scr_update : m->scr_build;
        VkDeviceSize at = (scr + R.scr_align - 1) & ~(R.scr_align - 1);
        if (at + need > R.scratch.size) { wait++; continue; }
        scr = at + need;
        blas_info(&pkt.b[h->nb++], g, m, update, R.scratch.addr + at);
        if (update) refit++; else built++, tris_built += g->ntri, m->built = 1;
        ins[ninst] = (VkAccelerationStructureInstanceKHR){.transform = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}},
            .instanceCustomIndex = ninst, .mask = 0xFF,
            .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR,
            .accelerationStructureReference = m->addr};
        inf[ninst * 4] = g->vfirst, inf[ninst * 4 + 1] = g->ifirst, inf[ninst * 4 + 2] = g->ntri, inf[ninst * 4 + 3] = i;
        ninst++, tris += g->ntri, verts += g->nvert;
    }
    if (ninst) {
        h->ntop = 1;
        h->top_geo = (VkAccelerationStructureGeometryKHR){.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR, .geometry.instances = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .data.deviceAddress = R.inst.addr + (VkDeviceAddress)s * MAX_GEO * sizeof(VkAccelerationStructureInstanceKHR)}};
        h->top = (VkAccelerationStructureBuildGeometryInfoKHR){.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
            .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
            .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .dstAccelerationStructure = R.tlas, .geometryCount = 1,
            .scratchData.deviceAddress = R.scratch.addr};   // (after the bottom levels' barrier: the scratch is free again)
        h->top_range = (VkAccelerationStructureBuildRangeInfoKHR){.primitiveCount = ninst};
        if (R.tlas_scr > R.scratch.size) h->ntop = 0;
    }
    R.fb_built = built, R.fb_refit = refit, R.fb_wait = wait, R.fb_ninst = ninst, R.fb_tris = tris, R.fb_verts = verts;
}
// (exec_ao.c) the AO trace at a mid-frame point: the frame's structures from the draws captured so far, then the trace
bool rt_ao_trace(VkImageView zh, VkImageView out, uint32_t w, uint32_t hh, const float prm[4]) {
    if (!R.init_done || R.init_failed || !R.live || !R.ao || R.flushed || !R.ngeo || !zh || !out) return false;
    uint32_t s = R.slot;
    vk_end_pass();
    RecHdr *h = &pkt.h;
    *h = (RecHdr){.ts_q = ~0u, .ts_b = ~0u, .build = R.build, .pl = R.pl, .set = R.ao_set[s]};
    rt_build(s, h, vk_pending_seq(), 0, true);
    R.flushed = true;   // (from here the frame's later draws are not captured; rt_frame_end traces the check against these)
    bool ok = h->ntop > 0;
    if (ok) {
        VkWriteDescriptorSetAccelerationStructureKHR wa = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                                                           .accelerationStructureCount = 1, .pAccelerationStructures = &R.tlas};
        VkDescriptorBufferInfo bb[4] = {{R.cap.buf, 0, VK_WHOLE_SIZE}, {R.idx.buf, 0, VK_WHOLE_SIZE}, {R.info.buf, 0, VK_WHOLE_SIZE},
                                        {R.stats.buf, (VkDeviceSize)s * 64, 64}};
        VkDescriptorImageInfo zi = {vk_default_sampler(false), zh, VK_IMAGE_LAYOUT_GENERAL}, oi = {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr[7] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &wa, .dstSet = R.ao_set[s], .dstBinding = 0, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.ao_set[s], .dstBinding = 1, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &zi},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.ao_set[s], .dstBinding = 2, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &oi}};
        for (uint32_t i = 0; i < 4; i++)
            wr[3 + i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = R.ao_set[s], .dstBinding = 3 + i,
                                               .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bb[i]};
        vkUpdateDescriptorSets(g_vk.dev, 7, wr, 0, NULL);
        float vpf[4] = {R.vp.x, R.vp.y, R.vp.width, R.vp.height};
        if (!R.vp_n || R.vp.width == 0 || R.vp.height == 0) vpf[0] = 0, vpf[1] = (float)(2 * hh), vpf[2] = (float)(2 * w), vpf[3] = -(float)(2 * hh);
        float p11 = 1.0f / tanf(prm[0] * 0.5f), p00 = p11 * fabsf(vpf[3]) / fabsf(vpf[2]);
        float pf[8] = {p00, p11, prm[1], prm[2], vpf[0], vpf[1], vpf[2], vpf[3]}, dr[4] = {prm[3], 0, 0, 0};
        h->dispatch = 1, h->pipe = R.ao, h->gx = (w + 7) / 8, h->gy = (hh + 7) / 8;
        h->pc[0] = w, h->pc[1] = hh, h->pc[2] = (uint32_t)R.fcount, h->pc[3] = s * MAX_GEO;
        memcpy(&h->pc[4], pf, sizeof pf);
        memcpy(&h->pc[12], dr, sizeof dr);
        h->ts_q = TS_BASE + 4 * s + 2, R.slot_ts[s] |= 2;
    }
    if (h->nb || h->ntop) h->ts_b = TS_BASE + 4 * s, R.slot_ts[s] |= 1;
    if (h->nb || h->ntop || h->dispatch) {
        rec_call(vk_cmd(), rt_record, &pkt, sizeof(RecHdr) + (size_t)h->nb * sizeof(RecBuild));
        st.rt_dirty = true;
    }
    static int logged;
    if (ok && logged++ < 2) LOG("[rt] AO trace: %ux%u, %u meshes, fov %.1f, P00 %.3f P11 %.3f, radius %g, %g rays, power %g\n", w, hh,
                                R.fb_ninst, prm[0] * 57.29578f, ((float *)&h->pc[4])[0], ((float *)&h->pc[4])[1], prm[1], prm[2], prm[3]);
    return ok;
}

void rt_frame_end(uint64_t frame) {
    if (!R.init_done && !rt_init()) R.init_failed = true;
    if (R.init_failed) { if (g_rt_on) LOG("[rt] could not start: off\n"); g_rt_on = 0; gfxhost__rt_set_caps(R.level, R.mrays, false); return; }
    uint32_t s = R.slot;
    vk_end_pass();   // (nothing below may record inside the game's pass: images made, the frame's packet)
    // the scene depth for the next frame: the depth target with the most captured-kind draws this frame
    TexBackend *top = NULL;
    uint32_t topn = 0;
    for (int i = 0; i < 8 && R.tally_b[i]; i++) if (R.tally_n[i] > topn) top = R.tally_b[i], topn = R.tally_n[i];
    TexBackend *traced = R.scene && R.ngeo ? R.scene : NULL;   // (this frame's: what the meshes were drawn into)
    R.scene = topn >= 8 ? top : NULL;
    memset(R.tally_b, 0, sizeof R.tally_b), memset(R.tally_n, 0, sizeof R.tally_n);
    dead_sweep();
    uint64_t seq = vk_pending_seq();
    RecHdr *h = &pkt.h;
    *h = (RecHdr){.ts_q = ~0u, .ts_b = ~0u, .build = R.build, .pl = R.pl, .set = R.set[s]};
    VkAccelerationStructureInstanceKHR *ins = (VkAccelerationStructureInstanceKHR *)R.inst.ptr + (size_t)s * MAX_GEO;
    uint32_t ninst = 0;
    bool probe = !R.live && R.level == GFXHOST_RT_UNTESTED && !R.slot_probe[0] && !R.slot_probe[1] && !R.slot_probe[2] &&
                 R.fcount >= PROBE_FROM && R.probe_runs < PROBE_RUNS;
    if (probe) {   // the synthetic grid as one mesh (key 3: never a draw's), traced from above
        Geo g = {.key = 3, .vfirst = 0, .nvert = (PROBE_N + 1) * (PROBE_N + 1), .ifirst = 0, .ntri = PROBE_N * PROBE_N * 2};
        Mesh *m = mesh_find(3, true);
        if (m && (m->as || mesh_make(m, &g))) {
            RecBuild *o = &pkt.b[h->nb++];
            blas_info(o, &g, m, false, R.scratch.addr);
            o->geo.geometry.triangles.vertexData.deviceAddress = R.probe_v.addr;
            o->geo.geometry.triangles.indexData.deviceAddress = R.probe_v.addr + (PROBE_N + 1) * (PROBE_N + 1) * 16;
            ins[0] = (VkAccelerationStructureInstanceKHR){.transform = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}}, .mask = 0xFF,
                .flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR, .accelerationStructureReference = m->addr};
            ninst = 1;
            h->dispatch = PROBE_REPS, h->pipe = R.probe, h->gx = 1024 / 8, h->gy = 1024 / 8, h->ts_q = 2 * s;
            R.slot_probe[s] = 1;
            set_write(s, VK_NULL_HANDLE);
        }
    }
    if (R.flushed) h->nb = 0;   // (built at rt_ao_trace: the check traces against those)
    else {
        rt_build(s, h, seq, ninst, !probe);
        if (!probe && (h->nb || h->ntop)) h->ts_b = TS_BASE + 4 * s, R.slot_ts[s] |= 1;
    }
    uint32_t built = R.fb_built, refit = R.fb_refit, wait = R.fb_wait, tris = R.fb_tris, verts = R.fb_verts;
    ninst = R.fb_ninst;
    bool have_top = R.flushed ? ninst > 0 : h->ntop > 0;
    // the check / debug view: one ray a pixel against the frame's scene depth
    int view = gfxhost__rt_view();
    bool check_due = R.log_every && (R.st.frames % R.log_every) == 0;
    if (!probe && have_top && traced && traced->image && depth_fmt(traced->format) && traced->samples <= 1 && (view || check_due)) {
        uint32_t w = (uint32_t)content_extent((int)traced->width, traced->scalable, traced->sx, traced->ax);
        uint32_t hh = (uint32_t)content_extent((int)traced->height, traced->scalable, traced->sy, traced->ay);
        if (w && hh && vk_up_image(&R.view, VK_FORMAT_R8G8B8A8_UNORM, w, hh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            static const VkComponentMapping id = {0};
            set_write(s, vk_image_view(traced, VK_IMAGE_VIEW_TYPE_2D, traced->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_DEPTH_BIT));
            h->dispatch = 1, h->pipe = R.check, h->gx = (w + 7) / 8, h->gy = (hh + 7) / 8;
            h->pc[0] = w, h->pc[1] = hh, h->pc[2] = (uint32_t)view, h->pc[3] = s * MAX_GEO;
            float lr = 12.0f, vpf[8] = {R.vp.x, R.vp.y, R.vp.width, R.vp.height, R.vp.minDepth, R.vp.maxDepth, 0, 0};
            if (!R.vp_n) vpf[0] = 0, vpf[1] = (float)hh, vpf[2] = (float)w, vpf[3] = -(float)hh, vpf[4] = 0, vpf[5] = 1;
            memcpy(&h->pc[4], &lr, 4);
            memcpy(&h->pc[8], vpf, sizeof vpf);
            R.slot_check[s] = 1;
            R.view_frame = R.fcount;
        }
    }
    if (h->nb || h->ntop || h->dispatch) {
        rec_call(vk_cmd(), rt_record, &pkt, sizeof(RecHdr) + (size_t)h->nb * sizeof(RecBuild));
        st.rt_dirty = true;
    }
    R.slot_seq[s] = seq;
    // figures
    VkDeviceSize used = R.arena.size;
    for (uint32_t i = 0; i < R.nhole; i++) used -= R.hole[i].size;
    R.st = (GfxhostRtStats){.size = sizeof R.st, .frames = R.st.frames + (ninst > 0), .meshes = ninst, .triangles = tris, .vertices = verts,
        .draws_captured = R.captured, .built = built, .refitted = refit, .waiting = wait, .table = R.nmesh, .as_bytes = used,
        .check_exact = R.st.check_exact, .check_close = R.st.check_close, .check_off = R.st.check_off, .check_miss = R.st.check_miss};
    for (int i = 0; i < LO_N; i++) R.st.draws_left_out += i == LO_TARGET ? 0 : R.left_out[i];
    gfxhost__rt_set_stats(&R.st);
    if (R.log_every && ninst && R.st.frames % R.log_every == 1)
        LOG("[rt] frame %llu: %u meshes, %u triangles, %u vertices; built %u, refitted %u, waiting %u; table %u, structures %llu MB; "
            "draws captured %u, left out: target %u topology %u depth %u blend %u size %u full %u restart %u no-depth-write %u "
            "after-build %u; viewport %.0f %.0f %.0f %.0f (%u draws on another); GPU ms build %.2f, AO trace %.2f (mean of %u)\n",
            (unsigned long long)frame, ninst, tris, verts, built, refit, wait, R.nmesh, (unsigned long long)(used >> 20), R.captured,
            R.left_out[LO_TARGET], R.left_out[LO_TOPO], R.left_out[LO_DEPTH], R.left_out[LO_BLEND], R.left_out[LO_SIZE], R.left_out[LO_FULL],
            R.left_out[LO_RESTART], R.left_out[LO_NOWRITE], R.left_out[LO_FLUSHED], R.vp.x, R.vp.y, R.vp.width, R.vp.height, R.vp_odd,
            R.ms_n ? R.ms_build / R.ms_n : 0.0, R.ms_n ? R.ms_ao / R.ms_n : 0.0, R.ms_n);
    if (R.log_every && ninst && R.st.frames % R.log_every == 1) R.ms_build = R.ms_ao = 0, R.ms_n = 0;
    // eviction: a slice of the table a frame
    for (uint32_t k = 0, i = (uint32_t)(R.fcount * (MESH_CAP / 64)) & (MESH_CAP - 1); k < MESH_CAP / 64; k++, i = (i + 1) & (MESH_CAP - 1))
        if (R.mesh[i].key > 3 && R.mesh[i].seen + KEEP_FRAMES < R.fcount + 1) mesh_evict(&R.mesh[i], seq);
    if (R.ntomb > MESH_CAP / 8) {   // (too many tombs: drop every mesh once; rebuilt as seen)
        for (uint32_t i = 0; i < MESH_CAP; i++) if (R.mesh[i].key > 1) mesh_drop(&R.mesh[i], seq);
        memset(R.mesh, 0, sizeof R.mesh), R.nmesh = R.ntomb = 0;
    }
    // the next frame: its slot, once the GPU is done with that slot's last use
    R.fcount++;
    R.slot = (s + 1) % RT_SLOTS;
    if (R.slot_seq[R.slot]) vk_wait_seq(R.slot_seq[R.slot]);
    slot_results(R.slot);
    R.vcur = 1, R.icur = 0, R.ngeo = 0, R.captured = 0, R.vp_n = R.vp_odd = 0, R.flushed = false;
    memset(R.left_out, 0, sizeof R.left_out);
}

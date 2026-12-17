"""(gfx-host) Feedback reads (exec.c resolve_feedback): which sampled views of a texture the draw also renders into need a
snapshot, and which level copies a draw's write makes stale. No GPU is needed.

Extracts vk_view_range (textures.c), attachment_overlaps and the snapshot level masks (exec.c) by their markers,
compiles them with stubs, and checks: a bloom / blur mip chain (draw into level N, sample level N-1 or N+1) needs no
snapshot; a view of the target's level (alone or within a range) does; layers and 3D slices; a draw's write ends only
the copy of the level it writes.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
ex = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
tx = (root / 'src/nvn/vulkan/textures.c').read_text()
rng = tx[tx.index('void vk_view_range('):tx.index('// bytes per texel of a render-target format')]
ovl = ex[ex.index('static bool attachment_overlaps('):ex.index('// Which slot a texture without one takes')]  # (attachment_level, once between them, is in exec_int.h)
masks = ex[ex.index('static NvnTexture *snap_tex[8];'):ex.index('int feedback_levels(void) {')]

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct NvnTexture { int id; } NvnTexture;
typedef void *VkImage;
typedef enum { VK_IMAGE_VIEW_TYPE_2D = 1, VK_IMAGE_VIEW_TYPE_2D_ARRAY = 5, VK_IMAGE_VIEW_TYPE_3D = 2 } VkImageViewType;
typedef struct { VkImageViewType base_type; uint32_t levels, layers; } TexBackend;
typedef struct { uint32_t setmask; uint16_t base_level, num_levels, min_layer, num_layers; } NvnTextureView;
typedef struct { NvnTexture *color[8]; NvnTextureView cview[8]; uint8_t has_cview[8]; int ncolor; NvnTexture *depth;
                 NvnTextureView dview; uint8_t has_dview; } RtState;
static struct { RtState rt; } st;
''' + rng + ovl + masks + r'''
static NvnTextureView lv(int base, int n) { NvnTextureView v = {0}; v.setmask = 1; v.base_level = base; v.num_levels = n; return v; }
// is a sampled view v (NULL: none) of t a feedback read, with t bound as colour target 0 at level target_lv?
static bool fb(NvnTexture *t, TexBackend *b, const NvnTextureView *v, int target_lv) {
    memset(&st, 0, sizeof st);
    st.rt.ncolor = 1; st.rt.color[0] = t; st.rt.cview[0] = lv(target_lv, 1); st.rt.has_cview[0] = 1;
    uint32_t a, n, l, nl;
    vk_view_range(b, v, &a, &n, &l, &nl);
    return attachment_overlaps(t, b, a, n, l, nl);
}
int main(void) {
    NvnTexture t = {1}, u = {2};
    TexBackend chain = {VK_IMAGE_VIEW_TYPE_2D, 6, 1};
    NvnTextureView v;
    // a bloom chain: draw into level N, sample level N-1 (down) or N+1 (up): no feedback
    for (int n = 1; n < 6; n++) { v = lv(n - 1, 1); assert(!fb(&t, &chain, &v, n)); }
    for (int n = 0; n < 5; n++) { v = lv(n + 1, 1); assert(!fb(&t, &chain, &v, n)); }
    // the target's own level sampled: feedback; alone or as part of a range, or with no view (the whole chain)
    v = lv(2, 1); assert(fb(&t, &chain, &v, 2));
    v = lv(0, 4); assert(fb(&t, &chain, &v, 3));
    v = lv(0, 0); assert(fb(&t, &chain, &v, 5));  // (num_levels 0: to the end)
    assert(fb(&t, &chain, NULL, 0) && fb(&t, &chain, NULL, 4));
    v = lv(3, 2); assert(!fb(&t, &chain, &v, 2) && !fb(&t, &chain, &v, 5));
    // a level past the chain clamps to the last one (as vk_view does)
    v = lv(9, 1); assert(fb(&t, &chain, &v, 5));
    // another texture bound as the target: never
    memset(&st, 0, sizeof st); st.rt.ncolor = 1; st.rt.color[0] = &u;
    assert(!attachment_overlaps(&t, &chain, 0, 6, 0, 1));
    // layers: an array target at layer 2, sampled at layers 0-1 / 2-3 of the same level
    TexBackend arr = {VK_IMAGE_VIEW_TYPE_2D_ARRAY, 1, 4};
    memset(&st, 0, sizeof st); st.rt.ncolor = 1; st.rt.color[0] = &t; st.rt.has_cview[0] = 1;
    st.rt.cview[0].setmask = 2; st.rt.cview[0].min_layer = 2; st.rt.cview[0].num_layers = 1;
    assert(!attachment_overlaps(&t, &arr, 0, 1, 0, 2) && attachment_overlaps(&t, &arr, 0, 1, 2, 2));
    // 3D: a slice target overlaps any sampled view of its level (the slices are not layers of the view)
    TexBackend vol = {VK_IMAGE_VIEW_TYPE_3D, 1, 1};
    assert(attachment_overlaps(&t, &vol, 0, 1, 0, 1));
    // the depth buffer counts as an attachment
    memset(&st, 0, sizeof st); st.rt.depth = &t;
    assert(attachment_overlaps(&t, &chain, 0, 1, 0, 1) && !attachment_overlaps(&t, &chain, 1, 2, 0, 1));
    puts("PASS: attachment_overlaps - mip chains, own level, ranges, whole chain, clamp, other textures, layers, 3D, depth");

    // level masks: a draw into level 2 ends only level 2's copy; a whole-texture event ends all; other textures stay
    snap_tex[0] = &t; snap_ok[0] = 0x3f; snap_tex[1] = &u; snap_ok[1] = 0x1;
    snap_reason = "draw";
    snapshots_invalidate_level(&t, 2);
    assert(snap_ok[0] == 0x3b && snap_ok[1] == 0x1 && !strcmp(snap_why[0], "draw"));
    snapshots_invalidate_level(&t, 40);  // (a level past the masks: all of them)
    assert(snap_ok[0] == 0 && snap_ok[1] == 0x1);
    snap_ok[0] = 0x7;
    snap_reason = "clear";
    snapshots_invalidate(NULL);
    assert(snap_ok[0] == 0 && snap_ok[1] == 0 && !strcmp(snap_why[1], "clear"));
    puts("PASS: snapshot level masks - per-level ends, past the mask, whole-texture events");
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'fb.c'
    exe = Path(d) / 'fb'
    src.write_text(harness)
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + ['-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Wno-unused-variable',
                    str(src), '-o', str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True, timeout=10).stdout, end='')

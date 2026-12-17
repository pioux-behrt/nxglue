// gfx-host Vulkan executor: transform feedback.
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"

void xfb_writeback(void);   // (transform feedback captures, into guest memory: called from gmir_writeback)

// ================================================================== transform feedback (VK_EXT_transform_feedback)
// NVN: Bind(Transform)FeedbackBuffer(s) names the guest buffers, Begin / End bracket the draws, and the program's
// vertex stage says what it captures (objects.c xfb_decode; translate.c xfb_declare: XfbBuffer / Offset / Stride
// outputs). The GPU writes the capture into a host-visible ring here (xfb_buf), not into the guest buffer itself:
// guest ranges are imported, copied, or mirrored depending on the device and the pool, and on every one of those the
// CPU has to see the words, so the one path is a ring the GPU writes and the CPU copies out of once the work is done.
//  - per span (Begin .. End) each bound buffer gets a ring range of its bound size (xfb_span_alloc);
//  - each capturing draw is its own Vulkan begin / end inside the open pass (Vulkan's may not cross a render pass
//    end), the byte offsets carried in the span's counter words: the span's first draw starts at 0, later ones
//    resume where the last stopped (pCounterBuffers);
//  - End queues the span (xfb_q). xfb_writeback (gmir_writeback's moments: the game's fence waits, flushes) copies a
//    done span's bytes, min(counter, bound size), into the guest buffer inside an os_write pair (tracked pages stay
//    right), and its submission ends with the host barrier (sub_host_writes).
// The game's control buffer (Begin / End's argument) is left alone: what the console's driver keeps there is not
// known (one port passes two addresses 0x20 apart and never reads them back that we saw). DrawTransformFeedback (a draw
// of the captured count) is not implemented (no game seen calling it). Pause / Resume: draws in between capture
// nothing.
// No VK_EXT_transform_feedback (PanVK, as of Mesa 26.2) or transformFeedback off: the capturing programs' draws are
// skipped as before (no fragment stage) or drawn without capture, and the buffers keep what the CPU put there
// (logged once, xfb_log_missing).
#define XFB_RING (8ull << 20)
#define XFB_Q 64
typedef struct {
    uint64_t seq;               // submission it is in (0: free)
    uint64_t guest[4], size[4]; // the bound guest buffers (size 0: not bound)
    uint64_t off[4];            // their ring ranges
    uint64_t cnt;               // ring offset of the four counter words (bytes written per buffer)
    uint8_t mask;               // buffers with a ring range
    bool drawn;                 // a capturing draw ended in it: the counters are valid
} XfbSpan;
static VkBuffer xfb_buf;
static VmaAllocation xfb_mem;
static uint8_t *xfb_ptr;
static uint64_t xfb_head;                    // (render thread) next free ring byte
uint64_t xfb_bound[4][2];             // (render thread) the game's bound buffers: address, size
static bool xfb_open, xfb_paused;            // (render thread) between Begin and End; paused
static XfbSpan xfb_cur;                      // (render thread) the open span
static XfbSpan xfb_q[XFB_Q];                 // ended spans waiting for their submission (xfb_lock)
static pthread_mutex_t xfb_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t stat_xfb_draws, stat_xfb_bytes, stat_xfb_spans;

void xfb_log_missing(void) {
    static bool done;
    if (done) return;
    done = true;
    LOG("[vk] transform feedback: the game captures vertex outputs, the device has no VK_EXT_transform_feedback: "
        "capturing programs without a fragment stage are skipped and the capture buffers keep their contents\n");
}

static bool xfb_ring_init(void) {
    if (xfb_buf) return true;
    static bool failed;
    if (failed) return false;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = XFB_RING,
                             .usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &xfb_buf, &xfb_mem, &info) != VK_SUCCESS || !info.pMappedData) {
        failed = true;
        LOG("[vk] transform feedback: no %llu MB host-visible ring: no capture\n", (unsigned long long)(XFB_RING >> 20));
        return false;
    }
    xfb_ptr = info.pMappedData;
    LOG("[vk] transform feedback: %llu MB capture ring\n", (unsigned long long)(XFB_RING >> 20));
    return true;
}

// [off, off + n) of the ring is not held by a queued span (done ones are written back first)
static bool xfb_range_free(uint64_t off, uint64_t n) {
    for (int i = 0; i < XFB_Q; i++) {
        XfbSpan *s = &xfb_q[i];
        if (!s->seq) continue;
        for (int b = 0; b < 4; b++)
            if ((s->mask >> b) & 1 && off < s->off[b] + s->size[b] && s->off[b] < off + n) return false;
        if (off < s->cnt + 16 && s->cnt < off + n) return false;
    }
    return true;
}

// The open span's ring ranges (its first capturing draw): false when they don't fit
static bool xfb_span_alloc(void) {
    uint64_t need = 256;  // (the counters, then each buffer 256-aligned)
    for (int b = 0; b < 4; b++) if (xfb_bound[b][1]) need += (xfb_bound[b][1] + 255) & ~255ull;
    if (need > XFB_RING / 2) {
        static int nlog;
        if (nlog++ < 4) LOG("[vk] transform feedback: %llu KB of capture buffers, over the ring's half: not captured\n", (unsigned long long)(need >> 10));
        return false;
    }
    pthread_mutex_lock(&xfb_lock);
    if (xfb_head + need > XFB_RING) xfb_head = 0;
    bool ok = xfb_range_free(xfb_head, need);
    if (!ok) {  // (spans still queued there: those whose submission is done go to guest memory now)
        pthread_mutex_unlock(&xfb_lock);
        xfb_writeback();
        pthread_mutex_lock(&xfb_lock);
        ok = xfb_range_free(xfb_head, need);
    }
    if (ok) {
        uint64_t o = xfb_head;
        xfb_cur.cnt = o;
        o += 256;
        for (int b = 0; b < 4; b++) {
            xfb_cur.guest[b] = xfb_bound[b][0], xfb_cur.size[b] = xfb_bound[b][1] & ~3ull;
            if (!xfb_cur.size[b] || !xfb_cur.guest[b]) { xfb_cur.size[b] = 0; continue; }
            xfb_cur.off[b] = o;
            xfb_cur.mask |= (uint8_t)(1u << b);
            o += (xfb_cur.size[b] + 255) & ~255ull;
        }
        xfb_head = o;
    }
    pthread_mutex_unlock(&xfb_lock);
    if (!ok) {
        static int nlog;
        if (nlog++ < 4) LOG("[vk] transform feedback: the capture ring is full of spans not yet done: not captured\n");
    }
    return ok;
}


static void xfb_end_span(void) {
    if (xfb_cur.drawn && xfb_cur.mask) {
        xfb_cur.seq = vk_pending_seq();
        pthread_mutex_lock(&xfb_lock);
        int k = -1;
        for (int i = 0; i < XFB_Q && k < 0; i++) if (!xfb_q[i].seq) k = i;
        if (k >= 0) xfb_q[k] = xfb_cur;
        pthread_mutex_unlock(&xfb_lock);
        if (k < 0) {
            static int nlog;
            if (nlog++ < 4) LOG("[vk] transform feedback: %d spans waiting for the GPU: this one dropped\n", XFB_Q);
        }
        stat_xfb_spans++;
    }
    memset(&xfb_cur, 0, sizeof xfb_cur);
}

void xfb_cmd(uint32_t op, uint64_t ctrl) {
    (void)ctrl;
    if (!g_vk.xfb) return;
    switch (op) {
    case CMD_XFB_BEGIN:
        if (xfb_open) xfb_end_span();  // (Begin without End: the last span ends here)
        memset(&xfb_cur, 0, sizeof xfb_cur);
        xfb_open = true, xfb_paused = false;
        break;
    case CMD_XFB_END: if (xfb_open) xfb_end_span(); xfb_open = xfb_paused = false; break;
    case CMD_XFB_PAUSE: xfb_paused = true; break;
    case CMD_XFB_RESUME: xfb_paused = false; break;
    }
}

// Before a draw (inside its pass, its pipeline bound): its program's capture buffers bound and capture begun.
// Returns the buffer count to end with (0: no capture).
uint32_t xfb_draw_begin(VkCommandBuffer cb, const Prog *pr) {
    if (!xfb_open || xfb_paused || !pr->vi->xfb_mask || !g_vk.xfb) return 0;
    if (!xfb_cur.mask && !xfb_cur.drawn) {
        if (!xfb_ring_init() || !xfb_span_alloc()) { xfb_cur.drawn = true; return 0; }  // (drawn, no mask: not retried this span)
    }
    if (!xfb_cur.mask) return 0;
    uint32_t n = 0;
    for (int b = 0; b < 4; b++) if ((pr->vi->xfb_mask >> b) & 1) n = (uint32_t)b + 1;
    if (n > g_vk.xfb_buffers) return 0;
    VkBuffer bufs[4], cbufs[4];
    VkDeviceSize offs[4], sizes[4], coffs[4];
    for (uint32_t b = 0; b < n; b++) {
        bufs[b] = cbufs[b] = xfb_buf;
        bool on = (xfb_cur.mask >> b) & 1;
        offs[b] = on ? xfb_cur.off[b] : xfb_cur.cnt + 64;  // (a buffer the game didn't bind: 4 spare bytes, written over)
        sizes[b] = on ? xfb_cur.size[b] : 4;
        coffs[b] = xfb_cur.cnt + 4 * b;
    }
    rec_CmdBindTransformFeedbackBuffersEXT(cb, 0, n, bufs, offs, sizes);
    rec_CmdBeginTransformFeedbackEXT(cb, 0, xfb_cur.drawn ? n : 0, cbufs, coffs);  // (first draw: from 0)
    return n;
}
void xfb_draw_end(VkCommandBuffer cb, uint32_t n) {
    VkBuffer cbufs[4];
    VkDeviceSize coffs[4];
    for (uint32_t b = 0; b < n; b++) cbufs[b] = xfb_buf, coffs[b] = xfb_cur.cnt + 4 * b;
    rec_CmdEndTransformFeedbackEXT(cb, 0, n, cbufs, coffs);
    xfb_cur.drawn = true;
    sub_host_writes = true;  // (the submission ends with the host barrier: the CPU reads the ring)
    stat_xfb_draws++;
}

// Spans whose submission is done: their captured bytes into the guest buffers
void xfb_writeback(void) {
    if (!xfb_ptr) return;
    VkDone d = vk_done_begin();
    pthread_mutex_lock(&xfb_lock);
    bool inval = false;
    for (int i = 0; i < XFB_Q; i++) {
        XfbSpan *s = &xfb_q[i];
        if (!s->seq || !vk_done(&d, s->seq)) continue;
        if (!inval) vmaInvalidateAllocation(g_vk.vma, xfb_mem, 0, VK_WHOLE_SIZE), inval = true;
        const uint32_t *cnt = (const uint32_t *)(xfb_ptr + s->cnt);
        for (int b = 0; b < 4; b++) {
            if (!((s->mask >> b) & 1)) continue;
            uint64_t n = cnt[b] < s->size[b] ? cnt[b] : s->size[b];
            if (!n) continue;
            gfxhost__os_write_begin(s->guest[b], n);
            memcpy((void *)(uintptr_t)s->guest[b], xfb_ptr + s->off[b], n);
            gfxhost__os_write_end();
            stat_xfb_bytes += n;
            static int nlog;  // (the first few write-backs and their first words)
            if (nlog < 8) {
                nlog++;
                const float *f = (const float *)(xfb_ptr + s->off[b]);
                LOG("[xfb] seq %llu buffer %d -> %llx: %llu of %llu bytes; first %g %g %g %g %g %g\n", (unsigned long long)s->seq, b,
                    (unsigned long long)s->guest[b], (unsigned long long)n, (unsigned long long)s->size[b], f[0], f[1], f[2], f[3], f[4], f[5]);
            }
        }
        s->seq = 0;
    }
    pthread_mutex_unlock(&xfb_lock);
}


// sys-host: the SDK's movie library (nn "movie": MediaData, Buffer, Extractor, Decoder) on FFmpeg, as ONE shared
// implementation for every port (proposal proposals/sys-host/20261120-movie-hle-shared.md; until 11-20 each port kept
// its own runtime/hle/movie.c copy). The game owns the objects (vtable at +0); the library keeps host state at +8.
//
// Not part of SYSHOST_ABI: its own version below, its own archive (libsyshost_movie.a, built only with FFmpeg: `make
// movie DEPS=<prefix with include/ and lib/>`); libsyshost.a never needs FFmpeg. A port binds it through core/rt's
// header-only binder core/rt/binders/nxglue_rt_movie.h (the HLE table rows and the guest calls); the library sees no
// Cpu and no port type: guest registers come in as an array, guest calls go out through SyshostMovieHost.
//
// FFmpeg at run time (4.14 r18): the archive needs FFmpeg's headers to build but no FFmpeg to link. It uses the FFmpeg
// already in the process (a port that links it), else loads one with dlopen: a system FFmpeg of the same major version
// when it has a hardware decoder for this device, else the bundled one (MOVIE_FFMPEG, NXGLUE_FFMPEG_DIR; link -ldl).
// Video decodes on hardware first (MOVIE_HWDEC: auto / off / a method list) with a software fallback; the decoder
// chosen is logged (`[movie] video decoder: ...`). src/movie/movie_ff.h and movie_hw.h have the details.
//
// Library invariant (evidence: a port at 1 fps on PanVK 11-20, the 250 ms core-gate escapes): NO host lock of the library
// is held while it calls into the guest (guest_call: SignalEvent, ClearEvent, the game's allocator) or waits for
// another guest thread. Every guest call is a preemption point: a caller that loses its core while holding a lock
// blocks every other guest thread that wants the lock while holding its own core. A Stop that must wait for a signal
// in flight on another thread first gives its core back (block_begin / block_end). SyshostMovieStats.lock_violations
// counts guest calls made with a lock held (always 0; tests/unit/t_movie.c checks it).
//
// Per-game behaviour is profile values (`[hos] MOVIE_*` in nxglue.profile, or SYSHOST_MOVIE_* in the environment),
// never port names: CONTRACTS 4.14. SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_H
#define SYSHOST_MOVIE_H
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SYSHOST_MOVIE_API
#define SYSHOST_MOVIE_API __attribute__((visibility("default")))
#endif


// ---- entries: one host function each. The binder makes one HLE function per entry; the vtable slots the library
// builds point at entries too (make_fn). X(id)
#define SYSHOST_MOVIE_ENTRIES(X) \
    X(MD_CTOR) X(MD_COPY) X(MD_DTOR) X(MD_CLEAR) X(MD_FIND_I32) X(MD_FIND_I64) X(MD_FIND_STR) \
    X(BUF_CTOR) X(BUF_CTOR_EXT) X(BUF_CTOR_ALLOC) X(BUF_COPY) X(BUF_ASSIGN) X(BUF_DTOR) X(BUF_BASE) X(BUF_SIZE) \
    X(BUF_DATA) X(BUF_OFFSET) X(BUF_CAPACITY) X(BUF_SET_RANGE) X(BUF_SET_DATA) X(BUF_SET_I64) X(BUF_GET_I64) X(BUF_SET_U32) \
    X(BUF_GET_U32) X(BUF_SET_I32) \
    X(SET_ALLOCATOR) X(NOP) X(GET_THREAD_PRIO) X(OK) X(LOG_SLOT) \
    X(EX_CTOR) X(EX_CTOR2) X(EX_DTOR) X(EX_SRC) X(EX_SRC_PATH) X(EX_SRC_MEM) X(EX_TRACK_COUNT) X(EX_TRACK_CONFIG) \
    X(EX_SELECT) X(EX_SEEK) X(EX_SAMPLE_TRACK) X(EX_READ) X(EX_ADVANCE) X(EX_SAMPLE_TIME) X(EX_CACHED_DURATION) \
    X(EX_BUFFERED_RANGE) \
    X(DEC_CTOR) X(DEC_CTOR2) X(DEC_DTOR) X(DEC_CONFIGURE) X(DEC_REGISTER) X(DEC_OUT_FORMAT) X(DEC_START) X(DEC_STOP) \
    X(DEC_FLUSH) X(DEC_ACQ_IN) X(DEC_GET_IN) X(DEC_SEND) X(DEC_ACQ_OUT) X(DEC_GET_OUT) X(DEC_COUNTS) X(DEC_OUT_SIZE) \
    X(DEC_RELEASE) X(DEC_OUT_BUF_FORMAT) X(DEC_COPY_OUT) X(DEC_COPY_OUT_SIZE) \
    X(VP9_CONFIG)   /* ids are append-only: a new entry goes at the end, so binders built against an older header keep their ids */

enum {
#define SYSHOST_MOVIE_ENUM_(id) SYSHOST_MOVIE_##id,
    SYSHOST_MOVIE_ENTRIES(SYSHOST_MOVIE_ENUM_)
#undef SYSHOST_MOVIE_ENUM_
    SYSHOST_MOVIE_N_ENTRIES
};

// ---- the SDK functions bound by name (the dump's exports; a row binds only where the dump has the name). Hand
// written, one per function implemented (no generated or extracted list). X(tag, entry id, "mangled name")
#define SYSHOST_MOVIE_NAMES(X) \
    X(md_ctor, MD_CTOR, "_ZN5movie9MediaDataC1Ev") \
    X(md_copy, MD_COPY, "_ZN5movie9MediaDataC1ERKS0_") \
    X(md_dtor, MD_DTOR, "_ZN5movie9MediaDataD1Ev") \
    X(md_clear, MD_CLEAR, "_ZN5movie9MediaData5ClearEv") \
    X(md_find_i32, MD_FIND_I32, "_ZNK5movie9MediaData9FindInt32EPKcPi") \
    X(md_find_i64, MD_FIND_I64, "_ZNK5movie9MediaData9FindInt64EPKcPl") \
    X(md_find_str, MD_FIND_STR, "_ZNK5movie9MediaData10FindStringEPKcPS2_") \
    X(buf_ctor, BUF_CTOR, "_ZN5movie6BufferC1Ev") \
    X(buf_ctor_ext, BUF_CTOR_EXT, "_ZN5movie6BufferC1EPvm") \
    X(buf_ctor_alloc, BUF_CTOR_ALLOC, "_ZN5movie6BufferC1Em") \
    X(buf_copy, BUF_COPY, "_ZN5movie6BufferC1ERKS0_") \
    X(buf_assign, BUF_ASSIGN, "_ZN5movie6BufferaSERKS0_") \
    X(buf_dtor, BUF_DTOR, "_ZN5movie6BufferD1Ev") \
    X(buf_base, BUF_BASE, "_ZNK5movie6Buffer4BaseEv") \
    X(buf_data, BUF_DATA, "_ZNK5movie6Buffer4DataEv") \
    X(buf_size, BUF_SIZE, "_ZNK5movie6Buffer4SizeEv") \
    X(buf_offset, BUF_OFFSET, "_ZNK5movie6Buffer6OffsetEv") \
    X(buf_capacity, BUF_CAPACITY, "_ZNK5movie6Buffer8CapacityEv") \
    X(buf_set_range, BUF_SET_RANGE, "_ZN5movie6Buffer8SetRangeEii") \
    X(buf_set_data, BUF_SET_DATA, "_ZN5movie6Buffer18SetDataAndCapacityEPvm") \
    X(buf_set_i64, BUF_SET_I64, "_ZN5movie6Buffer12SetInt64DataEl") \
    X(buf_get_i64, BUF_GET_I64, "_ZNK5movie6Buffer12GetInt64DataEv") \
    X(buf_set_u32, BUF_SET_U32, "_ZN5movie6Buffer13SetUint32DataEj") \
    X(buf_get_u32, BUF_GET_U32, "_ZNK5movie6Buffer13GetUint32DataEv") \
    X(buf_set_i32, BUF_SET_I32, "_ZN5movie6Buffer12SetInt32DataEi") \
    X(set_allocator, SET_ALLOCATOR, "_ZN5movie12SetAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_") \
    X(set_thread_prio, NOP, "_ZN5movie17SetThreadPriorityEi") \
    X(get_thread_prio, GET_THREAD_PRIO, "_ZN5movie17GetThreadPriorityEv") \
    X(set_core_mask, NOP, "_ZN5movie11SetCoreMaskEm") \
    X(vp9_config, VP9_CONFIG, "_ZN5movie33CreateVp9DecoderConfigurationDataEiiiPNS_9MediaDataE") \
    X(ex_ctor, EX_CTOR, "_ZN5movie9ExtractorC1ENS_13ContainerTypeE") \
    X(ex_ctor2, EX_CTOR2, "_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE") \
    X(dec_ctor, DEC_CTOR, "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi") \
    X(dec_ctor3, DEC_CTOR, "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE") \
    X(dec_ctor2, DEC_CTOR2, "_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatE") \
    /* direct members (SDK 4.x / 7.x libraries: the game calls members by name, not through the vtable) */ \
    X(exd_dtor, EX_DTOR, "_ZN5movie9ExtractorD1Ev") \
    X(exd_src_reader, EX_SRC, "_ZN5movie9Extractor13SetDataSourceEPNS_18ClientStreamReaderEPKc") \
    X(exd_src_mem, EX_SRC_MEM, "_ZN5movie9Extractor13SetDataSourceEPKvi") \
    X(exd_track_count, EX_TRACK_COUNT, "_ZN5movie9Extractor13GetTrackCountEPi") \
    X(exd_track_config, EX_TRACK_CONFIG, "_ZN5movie9Extractor21GetTrackConfigurationEiPNS_9MediaDataE") \
    X(exd_select, EX_SELECT, "_ZN5movie9Extractor11SelectTrackEi") \
    X(exd_seek, EX_SEEK, "_ZN5movie9Extractor6SeekToEl") \
    X(exd_sample_track, EX_SAMPLE_TRACK, "_ZN5movie9Extractor29GetTrackIndexForAvailableDataEPm") \
    X(exd_read, EX_READ, "_ZN5movie9Extractor4ReadEPNS_6BufferE") \
    X(exd_advance, EX_ADVANCE, "_ZN5movie9Extractor7AdvanceEv") \
    X(exd_sample_time, EX_SAMPLE_TIME, "_ZN5movie9Extractor13GetSampleTimeEPl") \
    X(decd_dtor, DEC_DTOR, "_ZN5movie7DecoderD1Ev") \
    X(decd_configure, DEC_CONFIGURE, "_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE") \
    X(decd_register, DEC_REGISTER, "_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE") \
    X(decd_start, DEC_START, "_ZN5movie7Decoder5StartEv") \
    X(decd_stop, DEC_STOP, "_ZN5movie7Decoder4StopEv") \
    X(decd_acq_in, DEC_ACQ_IN, "_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_") \
    X(decd_get_in, DEC_GET_IN, "_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE") \
    X(decd_send, DEC_SEND, "_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj") \
    X(decd_acq_out, DEC_ACQ_OUT, "_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_") \
    X(decd_copy_out, DEC_COPY_OUT, "_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE") \
    X(decd_copy_out_size, DEC_COPY_OUT_SIZE, "_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_") \
    X(decd_release, DEC_RELEASE, "_ZN5movie7Decoder24ReleaseOutputBufferIndexEi")

// One entry call: the guest's x registers (x[0..7] arguments, x[30] the return address; the result goes in x[0]) and
// the runtime's own cpu pointer, passed back unchanged to guest_call.
typedef struct SyshostMovieCall {
    uint64_t *x;
    void *cpu;
} SyshostMovieCall;

struct SyshostDmabufFrame;   // (below: present_dmabuf)

// What the runtime gives the library. Guest addresses are host addresses (the runtimes map the guest 1:1).
typedef struct SyshostMovieHost {
    uint32_t size;          // sizeof(SyshostMovieHost)
    void *ctx;
    // the guest address of an exported function (nn::os::SignalEvent / ClearEvent); 0 = absent
    uint64_t (*guest_sym)(void *ctx, const char *mangled);
    // call guest code at fn with args in x0..x(n-1) (n <= 8); returns x0; the caller's x0..x7 are kept. A preemption
    // point: the library never calls it with a lock held.
    uint64_t (*guest_call)(void *ctx, void *cpu, uint64_t fn, const uint64_t *args, int n);
    // a guest-callable address that runs entry `entry` (SYSHOST_MOVIE_N_ENTRIES = no function: the runtime's
    // unimplemented slot); `name` is for traces
    uint64_t (*make_fn)(void *ctx, const char *name, uint32_t entry);
    void *(*alloc)(void *ctx, uint64_t size);   // zeroed guest-visible memory, kept until the next reset
    // a decoded video frame for a texture-mode output buffer (the game's NVNtexture at `texture`)
    void (*upload_rgba)(void *ctx, uint64_t texture, const void *rgba, uint32_t w, uint32_t h, uint32_t stride);
    // optional: give the guest core back while waiting in host code / take it back (Stop waiting for a signal in
    // flight). NULL: Stop never waits (a signal that lands after a Stop is cleared again by its signaller).
    void (*block_begin)(void *ctx);
    void (*block_end)(void *ctx);
    // the game's RomFS. romfs_dir: the extracted romfs/ folder (a movie path "rom:/a/b.webm" opens <dir>/a/b.webm);
    // romfs_find / romfs_read (optional): a RomFS image (sys-host's virtual image or an image file) for a movie
    // with no file in the folder: the file's start and size in the image, and reads at image offsets (-1 = error).
    const char *romfs_dir;
    int (*romfs_find)(void *ctx, const char *rel, uint64_t *start, uint64_t *size);
    int64_t (*romfs_read)(void *ctx, void *dst, uint64_t n, uint64_t off);
    // optional: the player's movie audio (menu row movie_audio); NULL = on
    int (*movie_audio)(void *ctx);
    // optional (profile MOVIE_SKIP): the buttons held now (bit 0 A, 1 B, 10 Plus) and a press of Plus for the game
    uint64_t (*buttons)(void *ctx);
    void (*press_plus)(void *ctx);
    // optional: one log line (no newline); NULL = stderr
    void (*log)(void *ctx, const char *line);
    // optional: a setting the port resolves itself (after the environment and the profile); NULL = none
    const char *(*setting)(void *ctx, const char *name);
    // optional (version 2): a decoded video frame for a texture-mode output buffer as NV12 (Y plane at 0, interleaved
    // UV at uv_off, both `stride` bytes a row), for the host to convert on the GPU. The host copies the planes before
    // it returns (the frame's buffer is the decoder's again after ReleaseOutputBufferIndex). Returns 1 when it took
    // the frame, 0 when it cannot (e.g. a texture format it does not convert into): the library then converts on the
    // CPU and calls upload_rgba. NULL = always the CPU path. Profile MOVIE_CONVERT=cpu forces the CPU path.
    int (*upload_nv12)(void *ctx, uint64_t texture, const void *nv12, uint32_t w, uint32_t h, uint32_t stride,
                       uint32_t uv_off);
    // (appended 4.14 r20, size-gated; both optional) zero-copy video: a hardware frame (VA-API surface, DRM-PRIME
    // frame) for a texture-mode output buffer, as a DMA-BUF the renderer imports and converts on the GPU, in place of
    // the download + CPU conversion + upload_rgba (SyshostDmabufFrame below). 0 = taken: release(arg) is then called
    // EXACTLY once, from any thread, when the renderer no longer reads the frame. Non-zero = not taken (release is not
    // called) and the library converts this frame itself: >0 = not now (try the next frame), <0 = never for this
    // decoder. NULL = every frame is downloaded. Setting MOVIE_ZEROCOPY = auto (default) / off.
    int (*present_dmabuf)(void *ctx, uint64_t texture, const struct SyshostDmabufFrame *f, void (*release)(void *arg),
                          void *arg);
    // the renderer's GPU as a DRM render node ("/dev/dri/renderD128"): with zero-copy on, the VA-API device is the
    // renderer's own (two GPUs), unless MOVIE_HWDEC_DEVICE names one. NULL or "" = FFmpeg's default.
    const char *(*render_node)(void *ctx);
    // (appended, size-gated, optional) upload_nv12 with the frame's colour word: bits 0-7 the YUV matrix as an ITU-T H.273
    // MatrixCoefficients value (1 BT.709, 4 FCC, 6 BT.601, 7 SMPTE 240M, 9 / 10 BT.2020; 0 and any other value:
    // BT.601), bit 8 full range (clear: limited). Word 0 = BT.601 limited, what upload_nv12 converts with. The library
    // resolves the word from the stream (profile MOVIE_COLOUR) and calls this instead of upload_nv12 when it is set;
    // returns as upload_nv12. A host with only upload_nv12 gets every frame there (converted as BT.601 limited).
    int (*upload_nv12_cs)(void *ctx, uint64_t texture, const void *nv12, uint32_t w, uint32_t h, uint32_t stride,
                          uint32_t uv_off, uint32_t colour);
} SyshostMovieHost;

// One decoded NV12 frame as DMA-BUFs (present_dmabuf). Plane 0 = Y (width x height, one byte a texel), plane 1 = UV
// (width / 2 x height / 2, two bytes a texel: U then V). The fds (plane fds, sync_fd) stay the library's and are valid
// only during the call: the renderer dups what it keeps. plane[0].fd may equal plane[1].fd (one buffer object).
typedef struct SyshostDmabufPlane {
    int fd;
    uint32_t offset, pitch;      // bytes from the object's start; bytes a row
    uint64_t modifier;           // DRM format modifier (0 = linear); never DRM_FORMAT_MOD_INVALID
    uint64_t object_size;        // the buffer object's size (0 = unknown)
} SyshostDmabufPlane;
typedef struct SyshostDmabufFrame {
    uint32_t size;               // sizeof(SyshostDmabufFrame)
    uint32_t width, height;      // the picture (even); the planes may be larger (coded size, alignment)
    uint32_t fourcc;             // DRM fourcc of the picture: 'NV12' (the only one today)
    uint32_t nplanes;            // 2
    uint32_t reserved;
    SyshostDmabufPlane plane[2];
    uint64_t key;                // the decoder surface (an import cache key: same key + same dma-buf = same memory)
    int sync_fd;                 // -1 = decoded already; else a sync_file the GPU waits on before reading
    uint32_t reserved2;
} SyshostDmabufFrame;

typedef struct SyshostMovieStats {
    uint32_t size;          // sizeof(SyshostMovieStats)
    uint32_t reserved;
    uint64_t opens, frames, guest_calls, lock_violations, stop_waits, late_clears;
    uint64_t acq_in, sends, acq_out, get_out, rel_out, flushes;
    uint64_t owned_bytes;   // live movie::Buffer(size_t) storage
    uint64_t tex_gpu, tex_cpu;   // (version 2) texture-mode frames given to upload_nv12 / converted on the CPU
    // (appended 4.14 r18, size-gated) video frames decoded on hardware / in software, hardware decoders that failed
    // and went on in software (src/movie/movie_hw.h)
    uint64_t hw_frames, sw_frames, hw_fallbacks;
    // (appended 4.14 r20, size-gated) frames present_dmabuf took; frames for a texture that went the download way
    // although zero-copy was on (export failed, the renderer declined, too many frames still held by the renderer)
    uint64_t zc_frames, zc_fallbacks;
} SyshostMovieStats;

// Copies *host (size-gated). Safe to call again (a new host table; the objects stay). 0 ok, -1 bad table.
SYSHOST_MOVIE_API int syshost_movie_init(const SyshostMovieHost *host);
// Run one entry (HLE function or vtable slot) on the calling guest thread.
SYSHOST_MOVIE_API void syshost_movie_entry(uint32_t entry, const SyshostMovieCall *call);
SYSHOST_MOVIE_API const char *syshost_movie_entry_name(uint32_t entry);   // "MD_CTOR" ...; NULL past the end
// A reboot of the game: close what movies left open; vtables and pooled buffers belong to the old HLE heap.
SYSHOST_MOVIE_API void syshost_movie_reset(void);
SYSHOST_MOVIE_API void syshost_movie_stats(SyshostMovieStats *out);
SYSHOST_MOVIE_API void syshost_movie_summary(void);   // one log line with the run's totals (at quit)

#ifdef __cplusplus
}
#endif
#endif

// gfx-host: variable refresh (VRR) detection (vrr.h). The kernel's display state through the DRM mode ioctls on
// /dev/dri/card*: read-only (GET ioctls, no master: a first opener that became master drops it at once). The few
// structs and ioctl numbers are the kernel's stable uapi (include/uapi/drm/drm_mode.h, MIT), restated here so a
// build needs no kernel or libdrm headers.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "vrr.h"

int gfxhost__vrr_mode(const char *v) {
    if (v && (!strcmp(v, "on") || !strcmp(v, "1"))) return GFXHOST_VRR_ON;
    if (v && (!strcmp(v, "off") || !strcmp(v, "0"))) return GFXHOST_VRR_OFF;
    return GFXHOST_VRR_AUTO;
}

bool gfxhost__vrr_edid_name(const uint8_t *e, size_t n, char *out, size_t cap) {
    static const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    if (cap) out[0] = 0;
    if (!cap || n < 128 || memcmp(e, hdr, 8)) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t *d = e + 54 + 18 * i;
        if (d[0] || d[1] || d[2] || d[3] != 0xFC) continue;
        size_t k = 0;
        for (int j = 5; j < 18 && k + 1 < cap; j++) {
            if (d[j] == 0x0A) break;
            out[k++] = d[j] >= 32 && d[j] < 127 ? (char)d[j] : '?';
        }
        while (k && out[k - 1] == ' ') k--;
        out[k] = 0;
        if (k) return true;
    }
    uint16_t m = (uint16_t)((e[8] << 8) | e[9]);
    char id[4] = {(char)('A' + ((m >> 10) & 31) - 1), (char)('A' + ((m >> 5) & 31) - 1), (char)('A' + (m & 31) - 1), 0};
    snprintf(out, cap, "%s %04X", id, (unsigned)(e[10] | (e[11] << 8)));
    return true;
}

bool gfxhost__vrr_edid_range(const uint8_t *e, size_t n, double *min_hz, double *max_hz) {
    if (!e || n < 128) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t *d = e + 54 + 18 * i;
        if (d[0] || d[1] || d[2] || d[3] != 0xFD) continue;
        int lo = d[5] + ((d[4] & 3) == 3 ? 255 : 0), hi = d[6] + ((d[4] & 2) ? 255 : 0);
        if (lo <= 0 || hi < lo) return false;
        *min_hz = lo, *max_hz = hi;
        return true;
    }
    return false;
}

bool gfxhost__vrr_edid_hdr(const uint8_t *e, size_t n, float *max_nits, float *avg_nits, float *min_nits) {
    *max_nits = *avg_nits = *min_nits = 0;
    if (!e || n < 256) return false;
    for (size_t b = 128; b + 128 <= n; b += 128) {   // (each extension block; a CTA block is tag 0x02)
        const uint8_t *x = e + b;
        if (x[0] != 0x02 || x[1] < 3) continue;
        size_t end = x[2] >= 4 && x[2] <= 127 ? x[2] : 4;   // (the detailed timings start here: the data blocks end)
        for (size_t i = 4; i < end;) {
            int tag = x[i] >> 5, len = x[i] & 31;
            if (i + 1 + (size_t)len > end) break;
            if (tag == 7 && len >= 3 && x[i + 1] == 6) {   // (extended tag 6: HDR static metadata)
                const uint8_t *d = x + i + 2;   // d[0] EOTFs, d[1] descriptor types, d[2] max, d[3] max frame-average, d[4] min
                if (len >= 4 && d[2]) *max_nits = (float)(50.0 * pow(2.0, d[2] / 32.0));
                if (len >= 5 && d[3]) *avg_nits = (float)(50.0 * pow(2.0, d[3] / 32.0));
                if (len >= 6 && d[4] && *max_nits > 0) *min_nits = (float)(*max_nits * (d[4] / 255.0) * (d[4] / 255.0) / 100.0);
                return true;
            }
            i += 1 + (size_t)len;
        }
    }
    return false;
}

int gfxhost__vrr_pick(const GfxhostVrrOutput *o, int n, double refresh_hz) {
    int best = -1, score = -1;
    for (int i = 0; i < n; i++) {
        int s = (refresh_hz > 1 && fabs(o[i].mode_hz - refresh_hz) < 0.6 ? 4 : 0) + (o[i].active ? 2 : 0) + (o[i].capable ? 1 : 0);
        if (s > score) best = i, score = s;
    }
    return best;
}

void gfxhost__vrr_fill(GfxhostVrr *s, const GfxhostVrrOutput *o, int n, double refresh_hz, const char *source) {
    memset(s, 0, sizeof *s);
    snprintf(s->source, sizeof s->source, "%s", n > 0 && source ? source : "none");
    s->outputs = n > 0 ? n : 0;
    int i = gfxhost__vrr_pick(o, n, refresh_hz);
    if (i < 0) return;
    s->known = true;
    s->capable = o[i].capable, s->active = o[i].active;
    s->min_hz = o[i].min_hz, s->max_hz = o[i].max_hz, s->mode_hz = o[i].mode_hz;
    snprintf(s->output, sizeof s->output, "%s", o[i].name);
    snprintf(s->model, sizeof s->model, "%s", o[i].model);
    s->mode_w = o[i].mode_w, s->mode_h = o[i].mode_h;
    s->hdr_max = o[i].hdr_max, s->hdr_avg = o[i].hdr_avg, s->hdr_min = o[i].hdr_min;
}

bool gfxhost__vrr_use(int mode, const GfxhostVrr *s) {
    if (mode == GFXHOST_VRR_ON) return true;
    if (mode == GFXHOST_VRR_OFF) return false;
    return s && s->known && s->capable && s->active;
}

void gfxhost__vrr_text(int mode, const GfxhostVrr *s, char *out, size_t n) {
    char range[24] = "";
    if (s && s->known && s->max_hz > 0) snprintf(range, sizeof range, " %.0f-%.0f Hz", s->min_hz, s->max_hz);
    if (mode == GFXHOST_VRR_ON) snprintf(out, n, "VRR on (NXGLUE_DEBUG_TUNE=vrr=on)%s", range);
    else if (mode == GFXHOST_VRR_OFF) snprintf(out, n, "VRR off (NXGLUE_DEBUG_TUNE=vrr=off)");
    else if (!s || !s->known) snprintf(out, n, "VRR off: not reported here");
    else if (s->capable && s->active) snprintf(out, n, "VRR on: %s%s (%s)", s->output, range, s->source);
    else if (s->capable) snprintf(out, n, "VRR off: %s can, not active now (%s)", s->output, s->source);
    else snprintf(out, n, "VRR off: %s has fixed refresh (%s)", s->output, s->source);
}

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

// (the kernel's uapi: include/uapi/drm/drm.h + drm_mode.h)
struct vd_card_res { uint64_t fb, crtc, conn, enc; uint32_t n_fb, n_crtc, n_conn, n_enc, minw, maxw, minh, maxh; };
struct vd_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew, vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char name[32];
};
struct vd_crtc { uint64_t set_conn; uint32_t n_conn, crtc_id, fb_id, x, y, gamma, mode_valid; struct vd_modeinfo mode; };
struct vd_encoder { uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones; };
struct vd_connector {
    uint64_t enc, modes, props, values;
    uint32_t n_modes, n_props, n_enc, encoder_id, connector_id, type, type_id, connection, mm_w, mm_h, subpixel, pad;
};
struct vd_property { uint64_t values, enums; uint32_t prop_id, flags; char name[32]; uint32_t n_values, n_enums; };
struct vd_blob { uint32_t blob_id, length; uint64_t data; };
struct vd_obj_props { uint64_t props, values; uint32_t n_props, obj_id, obj_type; };
struct vd_client_cap { uint64_t cap, value; };
#define VD_IOWR(nr, t) _IOWR('d', nr, struct t)
#define VD_GETRESOURCES VD_IOWR(0xA0, vd_card_res)
#define VD_GETCRTC VD_IOWR(0xA1, vd_crtc)
#define VD_GETENCODER VD_IOWR(0xA6, vd_encoder)
#define VD_GETCONNECTOR VD_IOWR(0xA7, vd_connector)
#define VD_GETPROPERTY VD_IOWR(0xAA, vd_property)
#define VD_GETPROPBLOB VD_IOWR(0xAC, vd_blob)
#define VD_OBJ_GETPROPERTIES VD_IOWR(0xB9, vd_obj_props)
#define VD_SET_CLIENT_CAP _IOW('d', 0x0d, struct vd_client_cap)
#define VD_DROP_MASTER _IO('d', 0x1f)
#define VD_CAP_ATOMIC 3
#define VD_OBJ_CRTC 0xccccccccu
#define VD_OBJ_CONNECTOR 0xc0c0c0c0u

static int vd_ioctl(int fd, unsigned long req, void *arg) {
    int r;
    do r = ioctl(fd, req, arg); while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r;
}

#define VD_CARDS 4
static int vd_fd[VD_CARDS], vd_nfd = -1;
static void vd_open(void) {
    vd_nfd = 0;
    for (int i = 0; i < 16 && vd_nfd < VD_CARDS; i++) {
        char p[32];
        snprintf(p, sizeof p, "/dev/dri/card%d", i);
        int fd = open(p, O_RDWR | O_CLOEXEC);
        if (fd < 0) fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        (void)vd_ioctl(fd, VD_DROP_MASTER, NULL);   // (a first opener became master: never keep it from the port's KMS window)
        struct vd_client_cap c = {VD_CAP_ATOMIC, 1};   // (the atomic properties: VRR_ENABLED, CRTC_ID)
        (void)vd_ioctl(fd, VD_SET_CLIENT_CAP, &c);
        struct vd_card_res r = {0};
        if (vd_ioctl(fd, VD_GETRESOURCES, &r) < 0 || !r.n_conn) { close(fd); continue; }   // (a render-only card)
        vd_fd[vd_nfd++] = fd;
    }
}

// property ids -> what they are (names read once per id)
enum { P_OTHER, P_VRR_CAPABLE, P_VRR_ENABLED, P_EDID, P_CRTC_ID };
#define VD_PCACHE 256
static struct { int fd; uint32_t id; uint8_t kind; } vd_pc[VD_PCACHE];
static int vd_npc;
static int vd_kind(int fd, uint32_t id) {
    for (int i = 0; i < vd_npc; i++) if (vd_pc[i].fd == fd && vd_pc[i].id == id) return vd_pc[i].kind;
    struct vd_property p = {0};
    p.prop_id = id;
    int k = P_OTHER;
    if (vd_ioctl(fd, VD_GETPROPERTY, &p) == 0) {
        p.name[31] = 0;
        k = !strcmp(p.name, "vrr_capable") ? P_VRR_CAPABLE : !strcmp(p.name, "VRR_ENABLED") ? P_VRR_ENABLED
          : !strcmp(p.name, "EDID") ? P_EDID : !strcmp(p.name, "CRTC_ID") ? P_CRTC_ID : P_OTHER;
    }
    if (vd_npc < VD_PCACHE) vd_pc[vd_npc].fd = fd, vd_pc[vd_npc].id = id, vd_pc[vd_npc].kind = (uint8_t)k, vd_npc++;
    return k;
}
// the EDID's range, cached by blob id (a blob is immutable; a new EDID is a new blob)
static struct { int fd; uint32_t blob; bool ok; double lo, hi; char name[32]; float hdr[3]; } vd_ec[8];
static int vd_nec;
static bool vd_edid(int fd, uint32_t blob, double *lo, double *hi, char *name, float hdr[3]) {
    for (int i = 0; i < vd_nec; i++)
        if (vd_ec[i].fd == fd && vd_ec[i].blob == blob) {
            *lo = vd_ec[i].lo, *hi = vd_ec[i].hi;
            memcpy(name, vd_ec[i].name, 32), memcpy(hdr, vd_ec[i].hdr, sizeof vd_ec[i].hdr);
            return vd_ec[i].ok;
        }
    struct vd_blob b = {blob, 0, 0};
    bool ok = false;
    *lo = *hi = 0;
    name[0] = 0;
    hdr[0] = hdr[1] = hdr[2] = 0;
    if (vd_ioctl(fd, VD_GETPROPBLOB, &b) == 0 && b.length >= 128 && b.length <= 4096) {
        uint8_t *d = malloc(b.length);
        if (d) {
            b.data = (uint64_t)(uintptr_t)d;
            if (vd_ioctl(fd, VD_GETPROPBLOB, &b) == 0) {
                ok = gfxhost__vrr_edid_range(d, b.length, lo, hi);
                (void)gfxhost__vrr_edid_name(d, b.length, name, 32);
                (void)gfxhost__vrr_edid_hdr(d, b.length, &hdr[0], &hdr[1], &hdr[2]);
            }
            free(d);
        }
    }
    int at = vd_nec < 8 ? vd_nec++ : (int)(blob % 8);
    vd_ec[at].fd = fd, vd_ec[at].blob = blob, vd_ec[at].ok = ok, vd_ec[at].lo = *lo, vd_ec[at].hi = *hi, memcpy(vd_ec[at].name, name, 32);
    memcpy(vd_ec[at].hdr, hdr, sizeof vd_ec[at].hdr);
    return ok;
}
static const char *vd_type(uint32_t t) {
    static const char *const n[] = {"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO", "LVDS", "Component",
                                    "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual", "DSI", "DPI", "Writeback", "SPI", "USB"};
    return t < sizeof n / sizeof *n ? n[t] : "Unknown";
}

#define VD_MAXP 64
static int vd_card(int fd, GfxhostVrrOutput *o, int cap) {
    struct vd_card_res r = {0};
    if (vd_ioctl(fd, VD_GETRESOURCES, &r) < 0 || !r.n_conn) return 0;
    uint32_t conn[32], crtcs[32];
    if (r.n_conn > 32) r.n_conn = 32;
    if (r.n_crtc > 32) r.n_crtc = 32;
    r.n_fb = r.n_enc = 0, r.fb = r.enc = 0;
    r.conn = (uint64_t)(uintptr_t)conn, r.crtc = (uint64_t)(uintptr_t)crtcs;
    if (vd_ioctl(fd, VD_GETRESOURCES, &r) < 0) return 0;
    int n = 0;
    for (uint32_t c = 0; c < r.n_conn && c < 32 && n < cap; c++) {
        struct vd_modeinfo m1;
        uint32_t pid[VD_MAXP];
        uint64_t pval[VD_MAXP];
        struct vd_connector k = {0};
        k.connector_id = conn[c];
        k.n_modes = 1, k.modes = (uint64_t)(uintptr_t)&m1;   // (count_modes 0 would ask the kernel to probe: never)
        if (vd_ioctl(fd, VD_GETCONNECTOR, &k) < 0 || k.connection != 1) continue;
        uint32_t np = k.n_props < VD_MAXP ? k.n_props : VD_MAXP;
        memset(&k, 0, sizeof k);
        k.connector_id = conn[c];
        k.n_modes = 1, k.modes = (uint64_t)(uintptr_t)&m1;
        k.n_props = np, k.props = (uint64_t)(uintptr_t)pid, k.values = (uint64_t)(uintptr_t)pval;
        if (vd_ioctl(fd, VD_GETCONNECTOR, &k) < 0 || k.connection != 1) continue;
        if (k.n_props < np) np = k.n_props;
        GfxhostVrrOutput out = {0};
        uint32_t crtc = 0, edid = 0;
        bool have_crtc_prop = false;
        for (uint32_t i = 0; i < np; i++) {
            int kd = vd_kind(fd, pid[i]);
            if (kd == P_VRR_CAPABLE) out.capable = pval[i] != 0;
            else if (kd == P_EDID) edid = (uint32_t)pval[i];
            else if (kd == P_CRTC_ID) crtc = (uint32_t)pval[i], have_crtc_prop = true;
        }
        if (!have_crtc_prop && k.encoder_id) {   // (a driver without atomic: the legacy encoder link)
            struct vd_encoder e = {0};
            e.encoder_id = k.encoder_id;
            if (vd_ioctl(fd, VD_GETENCODER, &e) == 0) crtc = e.crtc_id;
        }
        if (!crtc) continue;   // (connected but dark)
        struct vd_crtc cr = {0};
        cr.crtc_id = crtc;
        if (vd_ioctl(fd, VD_GETCRTC, &cr) < 0 || !cr.mode_valid) continue;
        double t = (double)cr.mode.htotal * cr.mode.vtotal * (cr.mode.vscan > 1 ? cr.mode.vscan : 1);
        out.mode_hz = t > 0 ? cr.mode.clock * 1000.0 / t : cr.mode.vrefresh;
        if (cr.mode.flags & 0x10) out.mode_hz *= 2;   // (DRM_MODE_FLAG_INTERLACE: fields)
        struct vd_obj_props op = {0};
        op.obj_id = crtc, op.obj_type = VD_OBJ_CRTC;
        op.n_props = VD_MAXP, op.props = (uint64_t)(uintptr_t)pid, op.values = (uint64_t)(uintptr_t)pval;
        if (vd_ioctl(fd, VD_OBJ_GETPROPERTIES, &op) == 0)
            for (uint32_t i = 0; i < op.n_props && i < VD_MAXP; i++)
                if (vd_kind(fd, pid[i]) == P_VRR_ENABLED) out.active = pval[i] != 0;
        out.mode_w = cr.mode.hdisplay, out.mode_h = cr.mode.vdisplay;
        if (edid) {
            float h[3];
            (void)vd_edid(fd, edid, &out.min_hz, &out.max_hz, out.model, h);
            out.hdr_max = h[0], out.hdr_avg = h[1], out.hdr_min = h[2];
        }
        snprintf(out.name, sizeof out.name, "%s-%u", vd_type(k.type), k.type_id);
        o[n++] = out;
    }
    return n;
}

int gfxhost__vrr_scan(GfxhostVrrOutput *o, int cap) {
    if (vd_nfd < 0) vd_open();
    if (!vd_nfd) return -1;
    int n = 0;
    for (int i = 0; i < vd_nfd && n < cap; i++) n += vd_card(vd_fd[i], o + n, cap - n);
    return n;
}
bool gfxhost__vrr_probe(double refresh_hz, GfxhostVrr *s) {
    GfxhostVrrOutput o[8];
    int n = gfxhost__vrr_scan(o, 8);
    gfxhost__vrr_fill(s, o, n, refresh_hz, "drm");
    return s->known;
}
#else
int gfxhost__vrr_scan(GfxhostVrrOutput *o, int cap) { (void)o, (void)cap; return -1; }
bool gfxhost__vrr_probe(double refresh_hz, GfxhostVrr *s) {   // (Windows: DXGI is the v0.3.0 work; macOS: none)
    gfxhost__vrr_fill(s, NULL, 0, refresh_hz, "none");
    return false;
}
#endif

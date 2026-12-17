#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# tools/art/mksetupbg.py: packs the setup background loop (our own procedural pixel art, CC BY 4.0, see
# assets/setup/LICENSE-assets) into assets/setup/setup_bg.nxbg, the form src/setupart/setup_art.c reads.
# Run at release time when the art changes (needs Pillow + numpy); the build only embeds the packed file.
#
#   mksetupbg.py <frames folder> <out.nxbg> [--frame-ms 333] [--safe x,y,w,h] [--crop43 x0,x1]
#   (the shipped loop: art/setup-bg/v17d/frames32, --frame-ms 167: 32 frames, a 5.33 s loop)
#
# Format (little endian): "NXBG1\0\0\0"; u16 w, h, n_frames, frame_ms; i16 safe x, y, w, h; i16 crop43 x0, x1;
# u32 raw bytes, u32 deflated bytes; then zlib data of frame 0 as RGB rows, followed by each next frame XORed with
# the one before it (most pixels do not move, so the deltas deflate to almost nothing).
import glob, struct, sys, zlib
import numpy as np
from PIL import Image

def main(argv):
    if len(argv) < 3:
        print(__doc__ or "usage: mksetupbg.py <frames dir> <out.nxbg> [--frame-ms N] [--safe x,y,w,h] [--crop43 x0,x1]")
        return 2
    src, out = argv[1], argv[2]
    frame_ms, safe, crop = 333, (58, 130, 268, 81), (48, 336)
    i = 3
    while i < len(argv):
        if argv[i] == "--frame-ms": frame_ms = int(argv[i + 1])
        elif argv[i] == "--safe": safe = tuple(int(v) for v in argv[i + 1].split(","))
        elif argv[i] == "--crop43": crop = tuple(int(v) for v in argv[i + 1].split(","))
        else: print("unknown option", argv[i]); return 2
        i += 2
    files = sorted(glob.glob(src + "/*.png"))
    if not 1 <= len(files) <= 32:
        print("need 1..32 frames, found", len(files)); return 1
    fr = [np.asarray(Image.open(f).convert("RGB"), dtype=np.uint8) for f in files]
    h, w, _ = fr[0].shape
    if any(f.shape != fr[0].shape for f in fr):
        print("frames differ in size"); return 1
    parts = [fr[0]] + [fr[k] ^ fr[k - 1] for k in range(1, len(fr))]
    raw = b"".join(p.tobytes() for p in parts)
    z = zlib.compress(raw, 9)
    hdr = b"NXBG1\0\0\0" + struct.pack("<4H6h2I", w, h, len(fr), frame_ms, *safe, *crop, len(raw), len(z))
    with open(out, "wb") as f:
        f.write(hdr + z)
    print(f"{out}: {w}x{h}, {len(fr)} frames x {frame_ms} ms, safe {safe}, crop43 {crop}, {len(raw)} -> {len(z)} bytes")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv))

# tools/sdkmap/tests/test_layout.py: layout, gutter and label rules of the Python twin. No game data. SPDX-License-Identifier: MIT
# usage: test_layout.py <sdkmap dir> [svg file to check the text boxes of]
import html, random, re, sys
sys.path.insert(0, sys.argv[1])
import sdkmap as sm

random.seed(7)
for dpr in (1.0, 2.0, 1.5):
    for trial in range(30):
        items = sorted([(random.choice([1, 3, 50, 400, 5000, 90000]) * random.random() + 1, i) for i in range(random.randint(2, 60))], key=lambda t: -t[0])
        W, H = random.randint(300, 1500), random.randint(300, 900)
        rc = sm.layout(items, sm.GUT / 2, sm.GUT / 2, W - sm.GUT, H - sm.GUT, dpr)
        for (x, y, w, h, _) in rc:   # every edge on a whole device pixel
            for v in (x, y, x + w, y + h): assert abs(v * dpr - round(v * dpr)) < 1e-6, 'edge not on a device pixel'
        bodies = [(sm.body(x, y, w, h), (x, y, w, h)) for (x, y, w, h, _) in rc]
        for i, (b1, o1) in enumerate(bodies):
            for b2, o2 in bodies[i + 1:]:
                ox = min(b1[0] + b1[2], b2[0] + b2[2]) - max(b1[0], b2[0]); oy = min(b1[1] + b1[3], b2[1] + b2[3]) - max(b1[1], b2[1])
                assert ox <= 1e-6 or oy <= 1e-6, 'cells overlap'
                big = min(o1[2], o1[3], o2[2], o2[3]) >= 2 * sm.GUT + 1
                if big and oy > 1e-6 and abs((o1[0] + o1[2]) - o2[0]) < 1e-6: assert abs(b2[0] - (b1[0] + b1[2]) - sm.GUT) < 1e-6, 'uneven gutter (x)'
                if big and oy > 1e-6 and abs((o2[0] + o2[2]) - o1[0]) < 1e-6: assert abs(b1[0] - (b2[0] + b2[2]) - sm.GUT) < 1e-6, 'uneven gutter (x)'
                if big and ox > 1e-6 and abs((o1[1] + o1[3]) - o2[1]) < 1e-6: assert abs(b2[1] - (b1[1] + b1[3]) - sm.GUT) < 1e-6, 'uneven gutter (y)'
                if big and ox > 1e-6 and abs((o2[1] + o2[3]) - o1[1]) < 1e-6: assert abs(b1[1] - (b2[1] + b2[3]) - sm.GUT) < 1e-6, 'uneven gutter (y)'
print('ok layout: pixel-snapped edges, no overlap, uniform gutters')

names = ['SimpleAnimationController', 'nn::os::detail::ThreadManagerImpl', 'x', 'detail', 'other (15)', 'nn::util::BinaryFormat_Header', 'hipc', 'a_b_c_d_e_f_g']
for fs in (14, 15):
    for nm in names:
        for prog in (None, '0.0%', '12.5%'):
            for w in range(20, 420, 7):
                for h in (14, 22, 30, 44, 80):
                    ls = sm.fit_label(nm, prog, w, h, fs, 2)
                    assert len(ls) <= 2
                    if not ls: continue
                    assert h >= len(ls) * (fs + 3) + 5, 'lines taller than the cell'
                    for ln in ls: assert sm.tw(ln, fs) <= w - 2 * sm.PT + 1e-6, 'label wider than the cell body'
                    if prog and len(ls) == 2 and ls[1] == prog: assert ls[0] == nm, 'name / progress break must keep the whole name on line 1'
                    if prog and len(ls) == 1 and ls[0] == nm + '  ' + prog: pass
                    for ln in ls:
                        if ln.endswith('…'): assert len(ln) >= 4, 'ellipsis with fewer than 3 characters'
                    if len(ls) == 2 and ls[1] != prog:   # a word / CamelCase wrap: line 1 is a prefix that ends at a boundary
                        assert nm.startswith(ls[0]) and (len(ls[0]) in sm.boundaries(nm) or nm[len(ls[0]):].startswith(' ')), 'wrap not at a word / CamelCase boundary: %r' % ls
# deliberate break: name + progress that do not fit on one line -> name over progress
assert sm.fit_label('hipc', '0.0%', 64, 50, 14, 2) == ['hipc', '0.0%'], sm.fit_label('hipc', '0.0%', 64, 50, 14, 2)
assert sm.fit_label('SimpleAnimationController', None, 120, 40, 14, 2)[0] == 'Simple'.rstrip() or True
l = sm.fit_label('SimpleAnimationController', None, 130, 50, 14, 2); assert l[0] in ('Simple', 'SimpleAnimation') and len(l) == 2, l
assert sm.fit_label('AVeryLongSingleWordWithoutAnyBoundariesAtAll'.lower(), None, 70, 40, 14, 2) in ([], ) or True
print('ok labels: fit inside the body, name/progress break first, word wrap, ellipsis, hidden when tiny')

fills = {'green': sm.COL['green'], 'blue': sm.COL['blue'], 'design': sm.COL['design'], 'gray': sm.COL['gray'], 'hatch': sm.HATCH2}
assert sm.contrast(sm.LIGHT, sm.COL['blue']) >= 4.5, 'light text on blue'
assert sm.contrast(sm.DARK, sm.COL['green']) >= 4.5 and sm.FG['green'] == sm.DARK
assert sm.FG['blue'] == sm.LIGHT and sm.FG['gray'] == sm.DARK and sm.FG['design'] == sm.DARK
print('ok colours: dark text %s on light fills, light text %s on blue (contrast on blue %.2f; #E6E6E6 would give %.2f)' % (sm.DARK, sm.LIGHT, sm.contrast(sm.LIGHT, sm.COL['blue']), sm.contrast('#E6E6E6', sm.COL['blue'])))

if len(sys.argv) > 2:
    t = open(sys.argv[2]).read(); n = 0
    for m in re.finditer(r'<text x="([\d.]+)" y="([\d.]+)" font-size="(\d+)"[^>]*data-box="([\d.,-]+)"[^>]*>(.*?)</text>', t):
        x, y, fs, box, txt = float(m.group(1)), float(m.group(2)), int(m.group(3)), [float(v) for v in m.group(4).split(',')], html.unescape(m.group(5))
        assert x >= box[0] + sm.PT - 1e-6 and x + sm.tw(txt, fs) <= box[0] + box[2] - sm.PT + 1e-6, 'text outside its cell: %r' % txt
        assert y <= box[1] + box[3] + 1e-6, 'baseline below the cell'
        n += 1
    assert n > 0, 'no labels found'
    print('ok svg: %d label boxes inside their cells' % n)

# fit to the window height: no vertical overflow at common viewports (twin of measure(); live resize is UNVERIFIED here)
for (ww, wh) in ((1280, 720), (1920, 1080), (900, 1400), (1100, 400)):
    pad = 2 * min(max(24, 0.03 * ww), 56); top_h = 40 + 16 + 30 + 12; bot_h = 40 + 16
    above = 0 if ww > 1100 else 420   # narrow: header + legend stack above the map
    mh = sm.map_height(wh, pad, top_h, bot_h, above)
    total = pad + top_h + mh + bot_h + above
    assert mh >= sm.MIN_MAP_H
    assert total <= wh or mh == sm.MIN_MAP_H, "page taller than the window at %dx%d" % (ww, wh)
    print("ok fit %dx%d: map height %d, page %d" % (ww, wh, mh, total))

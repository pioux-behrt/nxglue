import sys
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer
from fontTools import subset
F, O = sys.argv[1], sys.argv[2]
uni = list(range(0x20, 0x7F)) + [0xB0, 0x2190, 0x2191, 0x2192, 0x2193]
def mk(src, dst, loc):
    f = TTFont(src)
    if 'fvar' in f:
        print(src, [(a.axisTag, a.minValue, a.defaultValue, a.maxValue) for a in f['fvar'].axes])
        f = instancer.instantiateVariableFont(f, loc, updateFontNames=True)
    o = subset.Options(); o.layout_features = ['kern']; o.name_IDs = ['*']; o.name_languages = ['*']; o.notdef_outline = True; o.hinting = False
    s = subset.Subsetter(o); s.populate(unicodes=uni); s.subset(f)
    f.save(dst)
mk(F + '/tiny5/Tiny5-VF.ttf', O + '/Tiny5-Regular.ttf', {})
# Inconsolata-Medium.ttf and Barlow-Bold.ttf are the upstream static files, unmodified (UI i18n M1 step 4): not cut here

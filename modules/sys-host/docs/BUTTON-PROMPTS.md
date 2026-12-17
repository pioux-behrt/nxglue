# Button prompts (CONTRACTS 4.11, r13)

`assets/buttons/syshost_buttons.ttf` is our own button-prompt font for the shared font button type (type 5), built by
`tools/art/mkbuttonfont.py` at release time and shipped prebuilt with `third_party/fonts/DejaVu-LICENSE.txt`.

- One file is a glyph bank: four pad families (letters east-confirm, letters south-confirm, shapes, positional dots)
  x 21 host buttons x outline / filled, keycaps by USB key usage, an "unbound" mark, 256 hex rings for unmapped codes.
- The cmap is format 4 with one segment per private-use code (U+E000-E0FF); the glyph is chosen by `idDelta`. Choosing
  a set or following a rebinding rewrites those 256 uint16 values. The private `NXBG` table gives the bank layout
  and the offset of the idDelta array, so the library needs no font tool at run time.
- Selection: glyph(code) = drawing(set, host control bound to the console control the code names, style). The set is
  the `button_prompts` row (Auto: from the facts `syshost_pl_buttons` was given; the nxglue binder
  `core/binders/nxglue_buttons.h` makes them from input-host). Without facts: Nintendo letters at the console's
  positions. Rules and tests: CONTRACTS 4.11.
- Art revision 2: L3 / R3 drawn as one solid disc so the text has room; both d-pad styles mark
  their arm with the same small arrow (replaced in revision 3); Nintendo L / R are pills like the other shoulders.
- Art revision 3: both d-pad styles draw the arm to press solid and a little larger (about +14% reach
  and width) with the other arms as an outline, and no arrow (the filled style has the heavier line); the positional
  face buttons have no ring or disc around the group: the position to press is a large solid dot, the others small
  rings (outline) or small dots (filled).

Regenerate: `python3 tools/art/mkbuttonfont.py font third_party/fonts/DejaVuSans-Bold.ttf assets/buttons/syshost_buttons.ttf`
(Python standard library only; the output is byte-identical between runs). Contact sheets: `... sheet <base> <dir>`.

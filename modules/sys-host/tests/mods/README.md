# tests/mods: synthetic fixtures for the mods layer (modding API M1, CONTRACTS 4.12)

No game data: every file here is written by hand. `base/` stands in for an extracted RomFS; `sample-text/` is a
data-only mod with a manifest. Its files are kept in `sample-text/files/`, not `romfs/`: the tree's deny patterns
refuse any `romfs/` path (the game-data guard), so each test copies `files/` to `<tmp>/mods/sample-text/romfs/` first.
`tests/unit/t_mods.c` `t_fixture` uses them; it and `t_romfs.c`'s layer cases assert:

- no layers: the image of `base/` is byte-identical to the one `syshost_romfs_open` builds today;
- with `sample-text` on: `Text/en/menu.txt` reads the mod's bytes (a different size), `Extra/new.txt` exists in a new
  folder, `Text/en/menu-fr.txt` reads `base/Text/fr/menu.txt`'s bytes; stats count 1 replaced, 2 added (file + alias);
- with it off (state file `[order] sample-text = off`): the image equals the no-layers one again;
- a copy of the mod under a second id placed below it: every path shadowed, the conflict report names both;
- the rest of the case list in docs/MODDING.md and research design s13 (unsafe paths, case folding, layouts,
  manifest errors, tiers, grants), built as temporary folders by the test itself.

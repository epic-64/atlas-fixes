# atlas-fixes

## Font sizes

- ImGui's font size is the line height (ascender to descender), not the font size as Windows, CSS or a person means it. For Segoe UI the line height is 1.33 em, so an ImGui "17 px" font is a 12.8 px font with 9 px capitals.
- Talk about and choose sizes in em (real font size). `LineHeightPerEm` in `src/render/fonts.cpp` converts em to ImGui sizes using the font file's own metrics. The full screens (inventory, character, crafting) use em sizes: labels 16, text 18, headings 22, titles 28 at 1080p.
- Never report a configured ImGui size as "the font size". Before calling text sizes done, measure the cap height in a screenshot or preview: real size is about cap height / 0.7.
- Text on the full screens is read up close and must be comfortably readable at 1080p. When in doubt, go bigger. Lay out from measured text widths, not fixed pixel widths, so larger text doesn't overlap.

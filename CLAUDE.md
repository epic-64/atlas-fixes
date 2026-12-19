# atlas-fixes

## Principle

Perfection is achieved when nothing else can be removed.

## Font sizes

- ImGui's font size is the line height (ascender to descender), not the font size as Windows, CSS or a person means it. For Segoe UI the line height is 1.33 em, so an ImGui "17 px" font is a 12.8 px font with 9 px capitals.
- Talk about and choose sizes in em (real font size). `LineHeightPerEm` in `src/render/fonts.cpp` converts em to ImGui sizes using the font file's own metrics. The full screens (inventory, character, crafting) use em sizes: labels 16, text 18, headings 22, titles 28 at 1080p.
- Never report a configured ImGui size as "the font size". Before calling text sizes done, measure the cap height in a screenshot or preview: real size is about cap height / 0.7.
- Text on the full screens is read up close and must be comfortably readable at 1080p. When in doubt, go bigger. Lay out from measured text widths, not fixed pixel widths, so larger text doesn't overlap.

## Project board

- All planned and ongoing work is tracked at https://github.com/users/epic-64/projects/3. Check it when picking up work, add a card for new work, and move cards as the work progresses.
- Columns: Backlog (ideas), Ready (decided, can start), In progress, In review (built, still to confirm in the game), Done. Set Priority (P0 to P2) only where it matters.
- The board is private, but this repo is public. Use draft cards, not repo issues, unless the user asks for an issue.
- Use the GitHub CLI (`gh`, needs the `project` scope; the user signs in themselves):
  - List: `gh project item-list 3 --owner epic-64 --limit 200 --format json`
  - Add: `gh project item-create 3 --owner epic-64 --title "..." --body "..." --format json --jq .id`. A new card has no column until you set one.
  - Move: `gh project item-edit --id <card id> --project-id PVT_kwHOBkJi984BvxvP --field-id PVTSSF_lAHOBkJi984BvxvPzhtwoFI --single-select-option-id <column id>`
  - Column ids: Backlog `f75ad846`, Ready `61e4505c`, In progress `47fc9ee4`, In review `df73e18b`, Done `98236657`

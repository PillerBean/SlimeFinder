# SlimeFinder QML icon set

Hand-authored line icons for the Qt Quick (QML) UI rebuild in v3.18.

- 35 self-contained SVG files, `24 x 24` viewBox, designed to stay readable at 18 px.
- Original artwork drawn for SlimeFinder: no emoji, no icon-font glyphs, no borrowed
  third-party icon-set paths, no embedded fonts, gradients, or shadows. The set is
  project-owned and carries no separate MIT/attribution requirement.
- Visual language: 1.7 px rounded strokes (`stroke-linecap` / `stroke-linejoin: round`),
  friendly technical line style, minimal fill.
- Default ink is `#23302A`, matching the light-theme `Theme.ink` token. Every file sets
  `fill="none"` on the root and draws with strokes so the QML layer can recolor icons at
  runtime with `MultiEffect` tinting (dark theme, disabled states, hover states).
- A few status glyphs use one small solid ink dot (`fill="#23302A" stroke="none"`,
  2.2 px or smaller); tinting treats it the same as the strokes.
- Each file carries a `<title>`, references nothing external, and is valid SVG 1.1/2.

## Icons

| File | Purpose |
| --- | --- |
| `search.svg` | Search / find |
| `cache.svg` | Cache center, world data storage |
| `settings.svg` | Settings |
| `play.svg` | Start search |
| `stop.svg` | Stop search |
| `sliders.svg` | Advanced controls / tuning |
| `sun.svg` | Light theme |
| `moon.svg` | Dark theme |
| `info.svg` | Information |
| `refresh.svg` | Refresh / reload |
| `folder.svg` | Folder / open file |
| `download.svg` | Download |
| `upload.svg` | Upload |
| `trash.svg` | Delete / clear |
| `copy.svg` | Copy |
| `check.svg` | Confirm / success |
| `close.svg` | Close / dismiss |
| `plus.svg` | Add |
| `minus.svg` | Remove |
| `fit.svg` | Fit to view / expand |
| `map.svg` | Map |
| `terminal.svg` | Terminal |
| `log.svg` | Log / document |
| `feedback.svg` | Feedback / message |
| `help.svg` | Help |
| `update.svg` | Update / upgrade |
| `chevron-down.svg` | Expand / dropdown |
| `chevron-right.svg` | Collapse / drill-in |
| `external.svg` | Open externally |
| `warning.svg` | Warning |
| `grid.svg` | Grid view |
| `target.svg` | Target / focus |
| `arrow-right.svg` | Next / continue |
| `menu.svg` | Menu |
| `home.svg` | Home / overview |

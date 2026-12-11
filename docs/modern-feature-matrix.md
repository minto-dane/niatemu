# Feature matrix

How niatemu compares with the feature sets documented for
[WezTerm](https://wezterm.org/features.html),
[kitty](https://sw.kovidgoyal.net/kitty/overview/),
[Ghostty](https://ghostty.org/docs/features), and
[Alacritty](https://github.com/alacritty/alacritty/blob/master/docs/features.md).
"basic" means a bounded subset of what the largest competitors offer;
"core" means the implementation covers the normal use of the feature.

## Terminal core

| feature | niatemu status |
|---|---|
| true color | core: full 24-bit color |
| unicode/graphemes/emoji | core: grapheme clusters, ZWJ emoji, combining marks, shaped runs for complex scripts |
| ligatures/font features | core: HarfBuzz shaping across all scripts, per-style font variants; no variable-font axes |
| hyperlinks (OSC 8) | basic: rendering plus confirmed opening through the pre-sandbox broker |
| mouse reporting | basic: xterm modes |
| synchronized output | implemented |
| kitty keyboard protocol | core: full flag set, comprehensive key table; exotic layout edge cases remain |
| XTGETTCAP | implemented: TN/colors/RGB with correct failure replies |
| light/dark mode notification (mode 2031) | basic |
| progress reporting (OSC 9;4) | core: full state machine, progress bar rendering |
| image protocols | core: kitty direct-medium PNG inline with chunked transmission; Sixel with streaming decoder; no file medium (sandbox) |
| underline color SGR 58/59 | parse-accurate consumption, deliberately not rendered: a third color per cell costs +20% grid memory for near-zero real-world use |
| GPU rendering | intentional non-goal: CPU pixman rendering for memory and attack-surface reasons |

## Windowing and workspace

| feature | niatemu status |
|---|---|
| tabs | core: broker-created sandboxed PTYs, drag reorder, close buttons, middle-click close |
| splits/panes | core: binary-tree splits, directional/cycling focus, mouse-adjustable ratios, close contraction |
| multiple OS windows | core: process-per-window (crash isolation) via broker spawn |
| session save/restore | core: full split layout tree, ratios, per-pane scrollback/cwd, titles, autosave |
| scrollback search | implemented, with highlight-all |
| scrollback export/pager | basic: plaintext snapshot export and pager handoff in a new tab |
| persistent scrollback history | core: durable history file via pre-sandbox fd |
| vi-style navigation/selection | basic: bounded navigation/selection/copy subset |
| keyboard-driven URL hints | basic: visible OSC8 targets, up to 26 one-key labels |
| rectangular selection | core: alt+drag block selection with per-row-trim copy |
| pane zoom | core: toggle fills the tab with the active pane, full PTY resize propagation |
| drag-and-drop paste | core: file/text drop with shell-safe quoting |
| serial port transport | core: broker-mediated open, configurable baud, full-duplex |
| remote control | basic: opt-in local Unix socket; SSH/multiplexer domains are intentionally out of scope |

## Desktop integration

| feature | niatemu status |
|---|---|
| shell integration | core: OSC 133 injection for bash, prompt navigation, copy-last-command |
| notifications | basic: OSC 9/777 overlays plus desktop notification forwarding through the broker |
| unicode codepoint input | core: ctrl+shift+u hex input with preedit overlay |
| IME | core: verified end-to-end with ibus-mozc on Wayland; see `docs/ime-testing.md` |
| close confirmation | implemented: foreground-process detection with y/N prompt |
| configurable keybindings | basic: bounded action/key subset |
| named profiles/themes | implemented: live switching, bundled presets (solarized, gruvbox, dracula, nord, tokyo-night, monokai) |
| runtime theme toggle/contrast | basic: keybindable and in menu |
| minimum contrast enforcement | core: WCAG luminance ratio, configurable |
| font zoom | core: runtime zoom through the sandboxed font broker |
| quake-style dropdown | basic: borderless top-positioned window with hide/show action |
| Wayland decorations | cairo-plugin client-side decorations; the heavyweight GTK decoration plugin is deliberately excluded (memory, seccomp) |

## Interactive UI surfaces

All interactive UI is custom-rendered in pixels rather than on the text
grid: rounded panels, drop shadows, accent hover states, section
separators, and right-aligned keybinding hints that follow user
configuration.

| surface | form |
|---|---|
| tab strip | pixel-rendered pills: active accent underline, hover highlight, attention dot, close buttons, new-tab button |
| hamburger menu | dropdown from the tab strip with scrolling for small windows |
| right-click context menu | sectioned panel at cursor |
| settings dialog | centered panel with live theme application |
| search bar | floating rounded bar at the bottom of the pane |
| paste/hyperlink confirmations | floating prompt bars |
| notification toast | bottom-right floating toast |
| unicode input | floating panel showing the hex accumulation |
| close confirmation | centered modal-style panel |
| URL hints | rounded accent badges |

Design tokens are centralized in `sdl_platform.c` (panel, accent, text,
separator colors); every surface shares the same muted low-saturation
visual language. Rendering cost is bounded scanline work on the existing
framebuffer with no dynamic allocation, skipped entirely when no overlay
is open.

## Workspace architecture consequence

Tabs, splits, and session restore are not bolted onto the terminal loop:
a workspace model owns a window layout tree of panes, each pane holding
a terminal core, a PTY endpoint, renderer state, and serializable
session metadata. Session restore serializes this tree; tab drag,
detach, and merge move nodes within or between windows.

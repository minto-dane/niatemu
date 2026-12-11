# Modern terminal feature matrix

Sources reviewed: [WezTerm features](https://wezterm.org/features.html), [WezTerm multiplexing](https://wezterm.org/multiplexing.html), [kitty overview](https://sw.kovidgoyal.net/kitty/overview/), [kitty sessions](https://sw.kovidgoyal.net/kitty/sessions/), [Ghostty features](https://ghostty.org/docs/features), and [Alacritty features](https://github.com/alacritty/alacritty/blob/master/docs/features.md).

| Feature area | Modern competitors | niatemu status | Priority |
|---|---|---|---|
| tabs | WezTerm, kitty, Ghostty | implemented with broker-created sandboxed PTYs | done/basic |
| splits/panes/layouts | WezTerm, kitty, Ghostty | implemented: binary-tree splits, directional/cycling focus, adjustable ratios, close contraction, separators, full layout persistence in workspace v2 | done-core |
| multiple OS windows | WezTerm, kitty, Ghostty | implemented process-per-window (alacritty-style crash isolation) via sandboxed broker spawn, ctrl+shift+m; no shared multiplexer | done-core |
| session files/startup layouts | kitty sessions, WezTerm multiplexing domains | bounded workspace save/restore and autosave implemented | done/basic |
| session/tab state save and restore | partial platform-specific support in competitors; tmux-like persistence in WezTerm | full split layout tree, ratios, per-pane scrollback/cwd, titles and active tab restore implemented (v2) | done-core |
| persistent scrollback/history export | kitty scrollback pager, WezTerm searchable scrollback | bounded plaintext scrollback snapshots, persistent history file, pager handoff | done-core |
| scrollback search | all serious competitors | implemented | done |
| scrollback pager/editor handoff | kitty, Alacritty pipes | plaintext pager handoff in a new tab implemented | done/basic |
| vi-style keyboard navigation/selection | Alacritty, kitty | bounded navigation/selection/copy subset implemented | done/basic |
| keyboard-driven URL/text hints | Alacritty, kitty hints | visible OSC8 URL hints implemented, maximum 26 one-key labels | done/basic |
| image protocols | kitty graphics, iTerm2 images, Sixel in WezTerm/kitty | implemented bounded subset: kitty direct-medium PNG inline with chunked transmission, scroll-anchored placement, eviction; no file medium (sandbox); Sixel implemented with streaming decoder | done-core |
| ligatures/font features/variable fonts | Ghostty, kitty, WezTerm | implemented: HarfBuzz-shaped text runs across all scripts, ligature glyphs verified with JetBrains Mono, per-style font variants; no variable-font axes | done-core |
| font zoom | all mainstream terminals | implemented: runtime zoom via sandboxed font broker passing read-only mmap fds | done-core |
| configurable keybindings | kitty, Ghostty, Alacritty, WezTerm | configurable bounded action/key subset implemented | done/basic |
| shell integration/prompt marks | kitty, Ghostty, WezTerm, modern OSC 133 ecosystem | OSC 133 prompt navigation and command-output copy implemented | done/basic |
| notification protocols | OSC 9/777 in modern terminals; bell urgency in xterm | OSC 9/777 overlay notifications plus bell flash implemented | done/basic |
| light/dark mode notification | Ghostty and modern mode-2031 ecosystems | mode 2031 query/report/update implemented | done/basic |
| kitty keyboard protocol | kitty, Ghostty, WezTerm | implemented: full flag set (disambiguate/event types/alternate keys/all-keys/text-as-codepoints), comprehensive functional key table including keypad/media/modifier keys; exotic layout edge cases remain | done-core |
| synchronized output | Ghostty/modern xterm ecosystem | implemented | done |
| true color/unicode/grapheme/emoji | all modern competitors | implemented: true color, grapheme clusters, ZWJ emoji, combining marks, shaped runs for complex scripts | done-core |
| hyperlinks | all modern competitors | OSC 8 plus confirmed opening implemented | done/basic |
| mouse reporting | all modern competitors | xterm modes implemented | done/basic |
| pane zoom | tmux zoom-style maximize is standard in multiplexing terminals | zoom toggle implemented: active pane fills the tab with full PTY resize propagation (ctrl+shift+y), restores on toggle-off | done-core |
| drag-and-drop | file drop to paste path is common in modern GUI terminals | drop file/text paste implemented with shell-safe single-quote escaping verified against real shell round-trips including adversarial inputs | done-core |
| tab bar mouse interaction | clicking tabs to switch is expected in GUI terminals | tab bar hit testing implemented: variable-width segments, click switches both directions | done-core |
| unicode codepoint input | ctrl+shift+u hex input is standard on Linux desktops | implemented with preedit overlay, hex accumulation, surrogate/range validation, verified end-to-end via PTY echo | done-core |
| progress reporting | OSC 9;4 progress is emerging standard (Windows Terminal, ConEmu, WezTerm) | full state machine (normal/error/indeterminate/warning + clear), bottom progress bar rendering, percent clamping | done-core |
| scrollbar | visual scroll position is common in GUI terminals | per-pane scrollbar with proportional thumb and position tracking implemented | done-core |
| shell integration injection | kitty/wezterm inject OSC 133 integration into shells automatically | implemented: bash spawned with generated --rcfile (secure 0700 runtime dir) emitting OSC 133 A/B/C/D; prompt navigation and copy-last-command live in practice; configurable via shell_integration | done-core |
| context menu | right-click action menu is standard in GUI terminals | implemented: overlay menu exposing full UI action set, items activate configured keybindings (custom bindings respected), verified end-to-end | done-core |
| close confirmation | confirming close with running foreground process is standard in GUI terminals | implemented: tcgetpgrp foreground detection vs shell pgid, [y/N] prompt, verified end-to-end | done-core |
| initial window size config | standard in all GUI terminals | window_columns/window_rows config implemented, verified pixel-exact | done-core |
| rectangular selection | alt+drag block selection in xterm/kitty/wezterm/alacritty | implemented: alt+drag rectangular select with box overlay, core rectangular copy with per-row trim and newline joins, unit tested | done-core |
| search highlight-all | all-matches highlight is standard in modern search UIs | implemented: exact match spans across all visible rows, UTF-8-aware column computation, current match emphasized | done-core |
| minimum contrast | foot/kitty/wezterm enforce configurable contrast | implemented: WCAG luminance ratio enforcement blending toward white/black, configurable, verified with pixel measurement | done-core |
| scrollbar dragging | draggable scrollbar is standard GUI behavior | implemented: proportional thumb drag mapping to scroll offset, verified end-to-end | done-core |
| divider dragging | mouse-adjustable split ratios in wezterm/tmux-style terminals | implemented: divider hit testing, live ratio drag with PTY resize propagation, verified end-to-end | done-core |
| runtime theme toggle | dark/light switching at runtime is standard in modern terminals | implemented: keybindable action plus context menu item swaps default foreground/background live with full renderer recreation, verified black-to-light pixel transition | done-basic |
| runtime contrast control | adjustable contrast at runtime appears in wezterm/kitty | implemented: keybindable action plus context menu item cycles minimum contrast 1.0/4.5/7.0 live | done-basic |
| underline color SGR 58/59 | kitty/wezterm render colored underlines | parse-accurate consumption implemented (no attribute leak); rendering deliberately absent: third color per cell costs +20% memory for near-zero real-world use | intentional non-goal |
| XTGETTCAP | xterm capability queries used by applications | implemented: TN/colors/RGB with hex-encoded replies, correct failure responses | done-core |
| IME | expected in modern desktop terminals | implemented and verified end-to-end with ibus-mozc on wayland (preedit/candidates/commit); X11/XIM path untestable in this environment | done-core |
| serial ports | rare in modern terminals; present in some embedded-focused ones | serial device transport implemented (`serial_device=/dev/ttyUSB0:baud` in config): broker-mediated open, raw termios, configurable baud, full-duplex verified end-to-end | done-core |
| remote SSH/multiplexer domains | WezTerm, kitty remote-control ecosystem | opt-in local Unix-socket remote control implemented; SSH intentionally out of scope (runs as shell command like alacritty/foot); workspace persistence covers multiplexer restoration | partial |
| GPU rendering | Ghostty, kitty, Alacritty, WezTerm | deliberately absent: CPU pixman chosen for memory/security | intentional non-goal initially |

## Architectural consequence

Tabs, splits, session restore, history, and ligature-quality shaping should not be bolted onto the single-terminal main loop. The next required architectural unit is a **workspace model**:

```text
workspace
  window layout tree
    pane/tab
      terminal core
      PTY/session endpoint
      renderer snapshot/viewport state
      serializable session metadata
```

Implementation order:

1. Extract per-session state from the SDL main loop into a reusable terminal-session object.
2. Add multiple tabs sharing one window and one SDL event loop.
3. Add split panes after tab ownership is stable.
4. Add serializable workspace/session metadata and bounded persistent scrollback snapshots.
5. Add font zoom using a pre-sandbox font broker or memory-backed font faces, not broad `openat` sandbox relaxation.
6. Integrate fcft/HarfBuzz text-run shaping for ligatures and complex scripts.
7. Add shell integration/prompt navigation, vi mode, keyboard hints, configurable bindings.
8. Evaluate image protocols only with explicit security isolation and user-controlled policy.

## Rich GUI layer (2025-12 round)

| Feature | Status | Verification |
| --- | --- | --- |
| Settings overlay dialog (in-terminal, wezterm launch-menu style) | implemented | real-GUI test: opens on keybinding, navigates, live theme application reaches framebuffer, closes cleanly |
| Named profiles with live switching | implemented | real-GUI pixel verification of theme/font switching |
| Bundled theme presets (solarized dark/light, gruvbox, dracula, nord, tokyo-night, monokai) | implemented | settings overlay cycling; pixel-exact theme verification |
| Menu access to all actions (context menu, 20 entries) | implemented | menu items synthesize configured keybindings so custom bindings are honored |
| Rich tab bar: close buttons, middle-click close, drag reorder | implemented | real-GUI verification of reorder/close |
| Grid padding | implemented | `window_padding_x/y` config; visual verification |
| Inactive pane dimming | implemented | `inactive_dim_alpha`; pixel-ratio verification |
| Transparency/opacity | implemented | `_NET_WM_WINDOW_OPACITY` verified by real-GUI test |
| Quake-style dropdown mode | implemented | `quake=enabled` borderless top-positioned window + `quake_toggle` hide/show action; real-GUI visibility flip verification |
| Desktop notification integration | implemented | unfocused OSC 9/777 forwarded through the sandbox-external broker via gdbus to org.freedesktop.Notifications; end-to-end dbus delivery verification (requires a notification daemon; test skips cleanly without one) |
| Session restore UI | implemented | in-terminal "workspace restored: N tabs" notification on startup restore |

## Modern GUI rendering layer (2025-12-10)

All interactive UI is custom-rendered with pixel precision free of the text grid,
in the style of VSCode/Electron custom menus: rounded panels (radius 10-12px),
drop shadows, accent-colored hover states, section separators, right-aligned
keybinding hints that follow user configuration.

| Surface | Style |
| --- | --- |
| Hamburger menu (tab strip ≡ button) | GUI dropdown opening downward from the top strip; item-based scrolling with ▲/▼ indicators when the window is too small |
| Right-click context menu | same sectioned GUI panel at cursor, same scrolling |
| Settings dialog | centered GUI panel, accent selection, right-aligned values |
| Tab strip (top) | pixel-rendered pills: active accent underline, hover highlight, attention dot, × close buttons |
| Search bar | floating rounded prompt bar with accent label, bottom of the pane |
| Paste / hyperlink confirmations | same floating prompt bar design |
| Notification toast | bottom-right floating rounded toast |
| Unicode input | floating panel showing the U+hex accumulation |
| Close confirmation | centered modal-style panel with warning colors |
| URL hints | small rounded accent badges with dark letters |

Design tokens are centralized in sdl_platform.c (UI_PANEL_COLOR, UI_ACCENT_COLOR,
UI_TEXT_PRIMARY/SECONDARY, UI_SEPARATOR_COLOR): every interactive surface shares the
same muted, low-saturation visual language. The default terminal palette was refined
from legacy VGA primaries to a muted palette on a soft blue-grey background (#181a21),
with 6x4px default content padding.

Rendering cost: bounded scanline operations on the existing framebuffer, no new
dependencies, no dynamic allocation; skipped entirely when no menu is open.
Measured: core throughput 42.5MiB/s, maxrss 4608KiB, unchanged-frame 6.51us —
all identical to the pre-GUI baseline.

# Modern terminal feature matrix

Sources reviewed: [WezTerm features](https://wezterm.org/features.html), [WezTerm multiplexing](https://wezterm.org/multiplexing.html), [kitty overview](https://sw.kovidgoyal.net/kitty/overview/), [kitty sessions](https://sw.kovidgoyal.net/kitty/sessions/), [Ghostty features](https://ghostty.org/docs/features), and [Alacritty features](https://github.com/alacritty/alacritty/blob/master/docs/features.md).

| Feature area | Modern competitors | aegis-term status | Priority |
|---|---|---|---|
| tabs | WezTerm, kitty, Ghostty | absent | critical |
| splits/panes/layouts | WezTerm, kitty, Ghostty | absent | critical |
| multiple OS windows | WezTerm, kitty, Ghostty | absent | high |
| session files/startup layouts | kitty sessions, WezTerm multiplexing domains | absent | critical |
| session/tab state save and restore | partial platform-specific support in competitors; tmux-like persistence in WezTerm | absent | critical |
| persistent scrollback/history export | kitty scrollback pager, WezTerm searchable scrollback | volatile scrollback and search only | high |
| scrollback search | all serious competitors | implemented | done |
| scrollback pager/editor handoff | kitty, Alacritty pipes | absent | high |
| vi-style keyboard navigation/selection | Alacritty, kitty | absent | high |
| keyboard-driven URL/text hints | Alacritty, kitty hints | mouse hyperlink confirmation only | high |
| image protocols | kitty graphics, iTerm2 images, Sixel in WezTerm/kitty | absent | high, but security isolation required |
| ligatures/font features/variable fonts | Ghostty, kitty, WezTerm | partial grapheme/fallback rendering; no correct text-run shaping | critical |
| font zoom | all mainstream terminals | absent because sandboxed font loading needs redesign | critical |
| configurable keybindings | kitty, Ghostty, Alacritty, WezTerm | fixed bindings only | high |
| shell integration/prompt marks | kitty, Ghostty, WezTerm, modern OSC 133 ecosystem | absent | high |
| notification protocols | OSC 9/777 in modern terminals; bell urgency in xterm | bell flash/urgency only | medium |
| light/dark mode notification | Ghostty and modern mode-2031 ecosystems | absent | medium |
| kitty keyboard protocol | kitty, Ghostty, WezTerm | xterm modifyOtherKeys only | high |
| synchronized output | Ghostty/modern xterm ecosystem | implemented | done |
| true color/unicode/grapheme/emoji | all modern competitors | substantially implemented; complex shaping incomplete | partial |
| hyperlinks | all modern competitors | OSC 8 plus confirmed opening implemented | done/basic |
| mouse reporting | all modern competitors | xterm modes implemented | done/basic |
| IME | expected in modern desktop terminals | SDL IME pipeline implemented, daemon end-to-end unverified | partial |
| remote SSH/serial/multiplexer domains | WezTerm, kitty remote-control ecosystem | absent | low for this project initially |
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

# Terminal semantics contract

This document is the authoritative meaning of the terminal core. Tests must assert these observable semantics, not implementation details.

## Coordinate model

- Cell coordinates are zero-based.
- `row` increases downward; `column` increases rightward.
- Byte offsets, pixel coordinates, and cell coordinates are distinct types and must never be silently converted.
- A cursor position is always inside the screen unless the terminal is in wrap-pending state.
- Wrap-pending means the next printable glyph starts a new line before being written.

## Cursor save/restore semantics

`ESC 7`/`ESC 8` and the ANSI-compatible `CSI s`/`CSI u` forms save and restore more than the cursor coordinate. Following the VT420/xterm semantics, the saved state includes the cursor position, pending-wrap flag, origin-mode state, active graphic rendition attributes, foreground/background colors, and the implemented G0/G1 charset selections. Saved cursor state is independent for the normal and alternate screens. Restore after resize clamps the coordinate to the current grid. Restoring without a previous save resets the implemented rendition and charset state to defaults. Hyperlink attachment is intentionally not part of this state because OSC 8 metadata is not an SGR rendition attribute.

## Input model

Input is a byte stream from a PTY. C0 controls may occur between bytes of printable text. Invalid UTF-8 produces U+FFFD. UTF-8 decoding rejects overlong forms, surrogates, and values above U+10FFFF.

Initial implemented controls:

- NUL: ignored
- BEL: recorded as a bell event
- BS: move one column left when possible
- HT: move to next 8-column tab stop
- CR: column zero
- LF/VT/FF: line feed
- ESC: starts escape processing

## Initial CSI subset

- `A/B/C/D`: cursor up/down/right/left
- `E/F`: next/previous line, column zero
- `G`: absolute column
- `H`, `f`: cursor position
- `J`: erase display modes 0, 1, 2
- `K`: erase line modes 0, 1, 2
- `X`: erase characters
- `@`: insert blank characters
- `P`: delete characters
- `L`: insert lines
- `M`: delete lines
- `S/T`: scroll up/down
- `m`: rendition attributes and colors
- `r`: vertical scroll region
- `s/u`: save/restore cursor

Unsupported but well-formed sequences must be consumed without corrupting later input. Unsupported sequences are not silently treated as supported operations.

## Grid invariants

- Every cell always has a defined glyph, width, attributes, foreground, and background.
- The right half of a wide glyph is a continuation cell and cannot independently contain text.
- Erasing any part of a wide glyph clears both cells.
- Scrollback is a bounded ring; oldest lines are discarded first.
- Resize never leaves cursor, scroll region, or continuation cells outside the grid.

## Security exclusions for the first milestone

Hyperlinks that launch external programs require explicit confirmation. Clipboard-writing OSC 52 is disabled by default; `osc52=confirm` holds each write for explicit user approval (a remote application must not plant clipboard contents unprompted) and `osc52=enabled` applies writes immediately. Clipboard-reading OSC 52 queries are not implemented because they disclose user data to the child process. Pasted input passes through a control-character filter that also strips invisible formatting characters — bidi controls (U+202A–U+202E, U+2066–U+2069), zero-width characters (U+200B–U+200F) and U+FEFF — so pasted text cannot display differently from what it is; pastes beyond 64KB or containing newlines are held for confirmation with the stripped count shown. Image protocols (kitty direct medium, Sixel, iTerm2 inline) are implemented with pixel-data-only transfer — file-medium transfer is deliberately unsupported because terminal output must never cause the emulator itself to read the filesystem. Shell integration injection is opt-out (`shell_integration=disabled`) and writes integration scripts into a private 0700 runtime directory. Network access is not a terminal feature: remote shells run as ordinary child shell commands.

## Screen buffers and modes

The terminal has a normal screen and an alternate screen. They have independent row order, contents, and active cursor state. Scrollback is collected only from the normal screen. DEC private modes 47, 1047, 1048, and 1049 follow xterm semantics: 1049 saves the cursor, enters a cleared alternate screen, and restores the cursor on exit; leaving 1047 clears the alternate screen before returning.

Mode state is explicit. Initially autowrap and cursor visibility are enabled. Private mode changes are part of terminal state rather than UI-side guesses.

## Input and output protocol additions

The parser consumes CSI/OSC/DCS/APC/PM/SOS sequences as bounded strings or parameter/intermediate sequences. Malformed CSI sequences are ignored without discarding unrelated later printable input. Empty and colon-separated CSI subparameters retain distinct meanings where terminal semantics require them.

Implemented mode-sensitive behavior includes autowrap, insert mode, origin mode, application cursor keys, cursor visibility/style, focus reporting, bracketed paste, mouse reporting, configurable tab stops, REP repetition of the preceding grapheme, ECMA HPA/HPR/VPA/VPR cursor-position aliases, and DEC special graphics. OSC title changes are bounded and sanitized. OSC 52 write payloads are limited to 2048 decoded bytes, require strict canonical base64 and valid non-NUL UTF-8, support only clipboard (`c`) and primary selection (`p`) targets, and are delivered to the window system only when explicitly enabled in UI configuration.

## Character protection and selective erasure

`CSI Ps " q` (DECSCA) marks subsequently written characters as protected when `Ps` is 1; values 0 and 2 return to ordinary erasable characters. Selective erase in line/display (`CSI ? Ps K` and `CSI ? Ps J`) clears only unprotected cells and normalizes wide-character pairs exposed at partial erasure boundaries. `CSI 3 J` clears saved scrollback lines, matching xterm's erase-saved-lines operation; the selective form is treated equivalently because scrollback cells no longer participate in interactive protection state.

## Horizontal column shifting

`CSI Ps SP @` (SL) and `CSI Ps SP A` (SR) shift the columns inside the active left/right and top/bottom margins. Following xterm's ISO-6429 behavior, the operation is ignored when the cursor is outside either marginal region, the cursor itself is not moved, and vacated cells use the current rendition. Wide-cell pairs broken at a margin boundary are normalized rather than left half-valid.

## DECRQSS state reporting

`DCS $ q Pt ST` implements xterm/DEC request-status-string reporting for the supported state domains: DECSCA protection, SGR rendition, DECSCUSR cursor shape, DECSTBM/DECSLRM margins, DECSLPP/DECSNLS page height, DECSACE rectangle extent, XTQMODKEYS key-modifier state, and XTQFMTKEYS key-format state. Valid replies use `DCS 1 $ r ... ST`; unknown or unsupported requests use the empty invalid reply `DCS 0 $ r ST`. The implementation was checked against xterm's exact byte format for margins, rendition, cursor shape, and invalid requests.

## Rectangular area operations

The VT400 rectangular operations DECERA (`CSI Pt;Pl;Pb;Pr $ z`), DECFRA (`CSI Pc;Pt;Pl;Pb;Pr $ x`), DECSERA (`CSI Pt;Pl;Pb;Pr $ {`), and DECCRA (`CSI Pt;Pl;Pb;Pr;Pp;Pt;Pl;Pp $ v`) operate on inclusive one-based rectangles. Coordinates are interpreted relative to origin-mode margins when origin mode is enabled, clamped to the valid coordinate range, and ignored if the rectangle is inverted. DECSERA preserves DECSCA-protected cells. DECCRA copies through a temporary snapshot so overlapping source and target rectangles are well-defined; page parameters are accepted but only the single current page exists.

DECSACE modes 0 and 1 select stream semantics for DECCARA (`... $ r`) and DECRARA (`... $ t`): the initial coordinates are interpreted with the usual origin-mode rules, then the affected cells proceed row-major from the start position to the end position using full rows between them, independent of margin boundaries. Only cells explicitly drawn by printable or rectangle-fill operations are affected. Mode 2 selects exact-rectangle semantics; undrawn cells in the rectangle are first materialized as blank drawn cells. Character-drawn state is stored per cell and travels with rectangular copies, scrolling, and resize preservation, while erase/insertion blanking clears it.

## SGR rendition stack

`CSI # {` (XTPUSHSGR) saves the current rendition on a ten-level LIFO stack. Optional parameters select bold, faint, italic, underline, blink, inverse, invisible/conceal, strike-through, double-underline, foreground color, or background color; omitted parameters save the complete rendition. `CSI # }` and `CSI # q` (XTPOPSGR) restore only the selected components from the most recent save. DECSCA protection is intentionally not part of SGR reset or the rendition stack because it is a character-erasure protection state rather than a video rendition.

## DEC column operations

`CSI Ps ' }` (DECIC) and `CSI Ps ' ~` (DECDC) insert or delete columns at the cursor column across the vertical margin region. `ESC 6` (DECBI) and `ESC 9` (DECFI) normally move the cursor one column; at the corresponding margin they instead shift the marginal column region horizontally. As with ISO SL/SR, these operations are ignored when the cursor row lies outside the vertical margins, and broken wide-cell pairs are normalized at margin boundaries.

## Wrapped-line identity and reverse wrapping

Rows that are continued by automatic wrapping are marked as wrapped logical-line fragments. Copying a selection joins such rows without inserting a newline; rows separated by an explicit line feed retain the newline. The wrapped mark is stored with the physical row content, so it follows rows through ring-buffer scrolling and is preserved when complete lines enter scrollback. Clearing the end of a row clears the mark.

Normal-screen resize treats scrollback plus the visible screen as one ordered sequence of logical lines. Each physical row contributes cells through its last explicitly drawn cell; trailing undrawn padding is not logical content, while explicitly written spaces and rectangle-filled blanks are content. The cursor row is extended at least through the cursor insertion column so its position survives even when no cell has been drawn there. Resize then rewraps each logical line at the new width and keeps the bottom of the resulting sequence visible: expanded lines push older rows into bounded scrollback, contracted lines may pull rows back, and rows beyond the scrollback bound are discarded oldest-first. This preserves cell text, attributes, wide-cell pairing, composed clusters, hyperlink references, and logical-line wrapped marks, but not the rectangular visual layout of the old width. The cursor is mapped through the same logical-cell sequence and pending-wrap state is reset. The alternate screen has no scrollback and therefore retains the simpler clipping preservation model rather than logical reflow.

Private mode 45 enables xterm-style reverse wrapping. Backspace or backward cursor movement at the left edge moves to the right edge of the immediately previous row only when autowrap is enabled and that row is marked wrapped. Private mode 1045 enables the extended variant: wrapping does not require the previous-row mark and, at the top of the vertical scroll region, continues at its bottom.

## Left/right margin semantics

Private mode 69 (DECLRMM) enables inclusive left/right margins. `CSI Pl ; Pr s` sets them using one-based columns, defaults omitted values to the first and last column, resets the cursor home, and is ignored for empty or inverted ranges. With the mode disabled, `CSI s` retains its ANSI save-cursor meaning; disabling the mode or resizing resets the margins to the full width.

The implemented margin effects follow current xterm behavior for the core editing operations: origin-mode cursor addressing is relative to the margins, forward/backward cursor movement and tabs stop at margin boundaries, carriage return uses the xterm margin rule, automatic wrapping continues at the left margin after the right margin, and insert/delete-character operations affect only the marginal region, and vertical scrolling within the scroll region moves only marginal columns when the horizontal margins are not full-width. Partial-width scrolled-out lines do not enter scrollback because they are not complete logical lines. Text written while the cursor is already outside the margins continues to use the full screen width, matching xterm's outside-margin rule. Character erasure and full-line/full-display erasure remain full-width operations. xterm's configurable XTMARGINS variants are not yet implemented.

## Private-mode persistence and reporting

`CSI ? Ps s` (XTSAVE) and `CSI ? Ps r` (XTRESTORE) provide one-level persistence for the implemented boolean DEC private modes. Mode 1048 is intentionally excluded because it is a cursor save/restore action rather than persistent boolean state. Modes 47, 1047, and 1049 report the observable alternate-screen state. Mouse encodings remain mutually exclusive when a restored mode is enabled. `CSI ? Ps $ p` implements DECRQM using xterm's exact response form `CSI ? Ps ; Pm $ y`, where state 1 is set, 2 is reset, and 0 means unrecognized; permanently-set/reset states are not used because the implementation has no immutable runtime modes.

## Character set and shift semantics

The core implements the VT locking shifts `SI`/`SO` (LS0/LS1), `ESC n`/`ESC o` (LS2/LS3), single shifts `ESC N`/`ESC O` (SS2/SS3), and four G-set designations using `ESC (`, `ESC )`, `ESC *`, and `ESC +`. DEC special graphics (`0`) and ASCII (`B`) are implemented; other national replacement character sets are consumed as unsupported designations rather than misinterpreted as ASCII. Because terminal input is UTF-8, the charset state applies to GL text bytes. GR/8-bit NRC behavior is outside the UTF-8 input model. A single shift affects exactly one subsequent GL printable scalar. Charset and locking-shift state is included in cursor save/restore state.

## Unicode grapheme semantics

Input is segmented with utf8proc grapheme-break state. A combining/ZWJ grapheme cluster occupies the cell of its base glyph rather than advancing the cursor independently. Composed clusters are interned in a bounded per-terminal table and referenced by wide-cell copies; the invariant checker compares exact reference counts across normal screen, alternate screen, and scrollback. Resource exhaustion is explicit and bounded: clusters longer than 16 scalars or beyond the 4096-entry table cannot be represented as composed clusters and must not cause unbounded allocation.

East Asian Ambiguous width defaults to narrow and can be configured wide through `TermConfig`. Wide clusters occupy exactly two cells with a continuation cell; copy/paste reconstructs the original scalar sequence rather than a rendering approximation.

## Keyboard and IME semantics

Special keys are encoded by a pure key-encoding layer rather than ad-hoc UI string construction. Cursor keys follow normal/application mode, xterm modifier parameters are used for modified special keys, Shift-Tab uses `CSI Z`, and printable text reaches the PTY through validated UTF-8 text-input events. IME preedit text is never sent to the child process before commit; it is an overlay at the terminal cursor. The input area is reported to SDL so the platform IME can position candidate UI near the cursor.

`modifyOtherKeys` modes 1-3 encode ordinary modified keys as xterm's `CSI 27;modifier;scalar~` form by default. `XTFMTKEYS` (`CSI > category ; value f`) selects the alternative `CSI scalar ; modifier u` form, and `XTQMODKEYS`/`XTQFMTKEYS` report restorable state. The XTMODKEYS ignore subparameter (`CSI > category ; value : mask m`) factors modifier bits out of the encoded modifier parameter without changing the underlying key scalar. Cursor- and function-key categories implement xterm modes -1 through 4; keypad, modifier-key, and predefined special-key categories implement the xterm extended mode 4. Mode 4 uses the Unicode private-use encoding that xterm derives from X11 keysyms. Non-extended keypad/modifier/special-key legacy interactions remain limited because those modes depend on xterm keyboard-type and XKB details outside the platform abstraction.

## Mouse protocol semantics

Mouse reporting supports X10 button-only mode, normal click mode, drag and any-motion modes, and X10-packed, UTF-8-extended (1005), SGR (1006), urxvt decimal (1015), and SGR-pixel-position (1016) encodings. Encoding is implemented in the pure input layer so byte format behavior is tested without depending on a window system. Coordinate conversion from pixels to terminal cells remains a platform-boundary responsibility.

## Scrollback search and selection validity

Ctrl+Shift+F opens a bounded scrollback search. Search operates on reconstructed logical terminal lines, including composed grapheme sequences, rather than on implementation-internal cells. Enter or live editing jumps to the most recent match and highlights the containing viewport line. Escape closes the search and clears the query.

Selection coordinates use logical positions across the combined normal-screen scrollback and visible screen. Ordinary scrolling preserves selection identity because scrollback insertion increments the logical row base while visible row numbers decrease correspondingly. When bounded scrollback eviction discards lines, surviving logical positions are adjusted by the eviction count. Copied text is an immutable snapshot. Resize still invalidates UI selection because row reflow and clipping do not preserve a simple rectangular identity model.

## Device attributes and window/title reporting

Primary device attributes intentionally claim a VT220-compatible base (`CSI ? 62 ; 6 ; 21 ; 22 ; 28 c`) rather than overclaiming a complete VT420/VT520 implementation. The extension parameters are limited to implemented selective erase, horizontal column shifting, ANSI color, and rectangular editing. Secondary attributes report terminal type VT220 with implementation version 1 (`CSI > 1 ; 1 ; 0 c`). Tertiary attributes use the xterm-compatible zero terminal-unit-id response because no meaningful hardware identity exists.

`CSI 18 t` reports the text-area size in characters. `CSI 21 t` reports the window title as xterm's `OSC l title ST` form. `CSI 22 ; Ps t` and `CSI 23 ; Ps t` implement a bounded ten-entry title stack, including xterm's optional direct slot parameter. Icon and window titles share one implementation title because the UI exposes only a window title; unsupported window manipulation operations are ignored rather than allowing the child process to move, raise, resize, or otherwise control the user's window.

## Dynamic color semantics

OSC 4 updates or queries entries in the full 256-color palette. The implementation accepts the bounded machine-checkable RGB forms `#RGB`, `#RRGGBB`, longer xterm-style hexadecimal RGB triples, and `rgb:r/g/b` with one to four hexadecimal digits per component; X11 color names and floating-point `rgbi:` forms are intentionally unsupported rather than silently approximated. Queries answer with canonical `rgb:rr/gg/bb` values and reuse BEL or ST according to the terminator of the query, matching xterm's response rule. OSC 10 and OSC 11 update or query the default text foreground and background. OSC 104 resets palette entries, while OSC 110 and OSC 111 reset default colors. Reset means the user's configured startup colors, not hard-coded black/white. Dynamic color state is terminal-core state and affects already-rendered default/indexed cells as terminal semantics require; the SDL renderer is updated through an explicit color-change event rather than independently interpreting escape sequences.

## DECCOLM 80/132-column semantics

Private mode 40 is the xterm permission gate for DECCOLM and defaults off. With it enabled, private mode 3 selects a 132-column logical screen; resetting mode 3 selects 80 columns, bounded by the terminal's configured maximum width. Private mode 95 suppresses the usual screen clear. Without mode 95, DECCOLM erases the visible screen and homes the cursor before resizing; scrollback is not erased. With mode 95, existing content passes through the same logical-line resize/reflow rules as other normal-screen resizes. The core emits an explicit size-change event, and the SDL platform reconciles the renderer, PTY window size, and host window size from the core grid rather than letting the child directly manipulate the window. Mode 3 participates in DECRQM and XTSAVE/XTRESTORE using the observable 80/132 state.

## Reverse video semantics

Private mode 5 (DECSCNM) swaps the dynamic default foreground and default background for rendering. Explicit indexed/RGB cell colors are not rewritten, matching the terminal-color model in which reverse video is a default-presentation mode rather than an editing operation. Cells using SGR inverse still invert their own resolved foreground/background independently. Mode 5 participates in DECRQM and XTSAVE/XTRESTORE, and renderer damage is invalidated across the mode transition.

## Scroll behavior modes

Private mode 1007 enables xterm-style alternate scrolling: when the alternate screen is active and mouse reporting is off, wheel motion is translated into cursor up/down input using the terminal's current normal/application cursor-key encoding. Normal-screen wheel scrolling and explicit mouse reporting take precedence, so applications that enable mouse mode receive wheel events rather than synthetic cursor keys. Private modes 1010 and 1011 implement the rxvt/xterm scroll-to-bottom-on-output and scroll-to-bottom-on-keypress preferences. They affect only the UI viewport, never terminal grid content, and default off so scrollback reading position is stable unless the application or user configuration explicitly enables them.

## Text rendition semantics

SGR rendition state includes bold, faint, italic, underline styles, blink, inverse, conceal, strikeout, protected cells, and overline. SGR 21 selects double underline, SGR 53 enables overline, and SGR 55 disables it; overline is rendered as a one-pixel line at the top of the affected cell using the resolved foreground color.

## Synchronized output semantics

Private mode 2026 implements synchronized output as a presentation boundary rather than a terminal-state lock. While the mode is set, the parser and grid continue to apply output normally, but the SDL UI does not present intermediate frames. Resetting the mode emits a screen-change event, so the next presentation shows the final state. If enable and disable arrive in the same PTY batch, no intermediate frame exists at the UI boundary. This avoids tearing in full-screen applications without freezing input processing or violating the terminal state machine.

## Faint, blink, and cursor-blink control semantics

Faint text is rendered by scaling the resolved foreground intensity to nine sixteenths. Blinking text and blinking DECSCUSR cursor styles use a 500 millisecond visibility phase in the SDL UI; steady DECSCUSR styles do not blink. Private mode 12 is the xterm cursor-blink control and gates blinking DECSCUSR styles without changing the selected shape.

## Alternate-screen switching permission

Private mode 1046 is the xterm alternate-screen switching permission and is enabled by default. Resetting it switches back to the normal screen if needed and causes modes 47, 1047, 1048, and 1049 to be ignored until it is set again.

Private mode 66 (DECNKM) controls the same application-keypad state as DECKPAM/DECKPNM: set selects application keypad mode and reset selects numeric keypad mode.

Private mode 67 (DECBKM) controls backarrow-key encoding. Reset sends DEL (0x7f), while set sends BS (0x08).

ANSI mode 2 (KAM) locks keyboard input to the application while leaving local UI controls active. ANSI mode 20 (LNM) controls newline semantics: when set, LF/VT/FF move to the first column of the next line and Enter encodes CR LF; when reset, LF preserves the current column and Enter encodes CR. Mode lists with multiple parameters are applied per parameter rather than only by the first.

Private mode 1037 controls editing-keypad Delete encoding. Reset sends the VT220 Remove sequence CSI 3~; set sends DEL (0x7f). Terminal modes use a 64-bit mask so modes above bit 31 retain their state rather than truncating to zero.

Private mode 1042 requests urgency attention on BEL, implemented as an SDL window flash until focus. Private mode 1043 raises the window on BEL. These modes affect only window-manager notification behavior; BEL itself remains controlled by the configured bell mode.

Private mode 1041 selects the target for mouse-selection ownership: reset uses the X11/Wayland primary selection, while set uses the clipboard selection. Explicit copy shortcuts still use the clipboard.

XTMARGINS (`CSI > Pm e` / `CSI ? e`) controls carriage-return behavior with left/right margins. The implementation follows xterm's default option mask 7: bit 1 returns to the left margin when the cursor is at or beyond it, bit 2 returns to column one when the cursor is past the right margin, and bit 4 makes horizontal margin checks independent of vertical margins. Explicit zero clears the mask, nonzero parameters are ORed, an omitted parameter restores the default mask, and queries report `CSI > 0 ; options e`.

Private modes 1020-1023 are read-only Unicode width capability reports. This implementation reports UTF-8 mode set, CJK-width override reset, emoji width set, and private-use width set, matching the implementation's utf8proc width behavior. Attempts to set or reset these modes do not mutate terminal state.

DECRQDE reports the single-page displayed extent as rows, columns, and zero origin/page coordinates. DECREQTPARM supports requests 0 and 1 and reports the VT100-compatible no-parity, 8-bit, 38400-baud parameter form documented by xterm.

DECTABSR presentation-state reporting is implemented for DECRQPSR parameter 2. The response is `DCS 2 $ u` followed by one-based tab-stop positions separated by `/` and terminated by ST, covering the active terminal width.

DECRQCRA checksum reporting implements xterm's rectangular checksum algorithm for the single terminal page, including VT100 rendition weights, trailing-blank trimming, negated 16-bit results, and XTCHECKSUM option bits 1-4. Unicode behavior is exact for direct single-cell scalar values; composed grapheme clusters are outside the currently verified checksum semantics.

DECSCPP (`CSI Ps $ |`) selects 80 or 132 columns independently of the DECCOLM permission mode, with omitted/zero selecting 80. If the cursor is beyond the new width it is clamped before resizing, and the column-mode state reflects the selected width.

XTREPORTSGR (`CSI Pt ; Pl ; Pb ; Pr # |`) reports the rendition common to every cell in the rectangle as an SGR response beginning with reset (`CSI 0 ... m`). Supported common attributes include bold, faint, italic, underline, blink, inverse, conceal, strikeout, and double underline, plus common indexed/direct foreground and background colors using xterm's colon subparameter format.

XTPUSHCOLORS/XTPOPCOLORS maintain xterm's bounded ten-entry palette stack. Entries snapshot the full ANSI palette plus dynamic foreground, background, and cursor colors. Parameters 1-10 address slots directly; omitted or zero values push/pop the current stack position. XTREPORTCOLORS reports current and maximum used positions as `CSI ? used ; last # Q`. Stack storage is allocated lazily so terminals that never use the feature do not pay its memory cost.

OSC 133;A shell-integration prompt starts are recorded in a bounded 256-entry prompt-mark list using logical scrollback rows. Ctrl+Shift+Z jumps to the previous prompt and Ctrl+Shift+X to the next prompt. Marks are volatile and approximate after resize/reflow or scrollback eviction; they are navigation state, not persistent session history.

OSC 9 notifications and OSC 777 `notify;title;body` notifications are sanitized into a bounded 255-byte text and shown as a transient local overlay. Control characters are stripped. The overlay is informational only and never executes commands or opens URIs.

Optional persistent scrollback history is configured with `history_file=/path`. The file is opened once before entering the platform sandbox. Newly pushed scrollback rows are appended as sanitized terminal text, joining wrapped physical rows without inserting a newline. It is a bounded best-effort history of rows that leave the visible screen, not a complete shell transcript and not a restorable session snapshot.

The file budget is 64 MiB across windows. Export stops when the next physical row does not fit. Existing data is never truncated to make room. To start a new file, archive the old one while the windows using it are closed. Concurrent windows use a nonblocking write lock; a busy file can cause a batch to be skipped.

The workspace supports up to eight independent terminal tabs. Ctrl+Shift+T creates a tab, Ctrl+Shift+W closes the active tab and terminates its shell, Ctrl+Shift+Left/Right cycles tabs, and Ctrl+Shift+1 through Ctrl+Shift+8 selects a tab directly. Each tab owns an independent terminal core, PTY, scrollback, selection, search, IME state, title, palette, and prompt/navigation state. A bottom tab bar displays the per-tab terminal titles. Tabs share the same window cell geometry; output processing continues in background tabs.

Runtime tab creation uses a small session broker started before sandbox entry. The broker accepts only fixed-size bounded requests to spawn the original configured shell on a new PTY and transfers the master descriptor with SCM_RIGHTS. Broker sockets are close-on-exec so terminal child processes do not inherit the broker capability. PTY input is multiplexed by one pre-sandbox reader thread, avoiding post-sandbox process or thread creation.

Optional workspace persistence is configured with `session_file=/path`. Ctrl+Shift+S saves the tab list, active tab, per-tab titles, and working directories. The file is opened once before sandbox entry and rewritten in place during explicit save. On startup the workspace is restored by respawning shells in their saved working directories; running process state, scrollback contents, and shell memory are not serialized. OSC 7 `file://localhost/path` or `file:///path` shell-integration sequences update the working directory used for new tabs and workspace saves. New tabs inherit the active tab's OSC 7 directory when present, otherwise their creation directory. Percent-encoded path bytes are decoded and control characters are stripped. This is metadata restoration, not a guarantee that a shell or program can reconstruct its internal state.

Grid ligature rendering uses fcft/HarfBuzz text-run shaping for contiguous printable ASCII cells with identical width, attributes, colors, and hyperlink state. Glyph positions remain anchored to terminal grid clusters rather than proportional text advances, preserving cell addressing semantics. The feature is controlled by `ligatures=enabled|disabled`; `font_family=` selects the fontconfig family. Complex-script reordering and full bidirectional terminal layout remain outside the proved subset.

A bounded vi-style keyboard navigation mode is available with Ctrl+Shift+Space. It maintains a logical scrollback cursor independent of the terminal cursor. `h`/`j`/`k`/`l` move it, Home/End move to history boundaries, `v` starts or ends a logical selection, `y` copies the selection through the configured selection target, `/` enters scrollback search, and Escape exits vi mode. While active, ordinary printable input is not sent to the PTY. This is a navigation/selection subset, not a complete vi implementation.

Color scheme reporting implements the modern `CSI ? 996 n` query with `CSI ? 997 ; 1 n` (dark) or `CSI ? 997 ; 2 n` (light) responses. Private mode 2031 enables unsolicited reports when the effective scheme changes. No report is generated merely by enabling the mode. SDL system-theme changes update all sessions; dynamic default-background color changes also update the effective scheme using the same relative-luminance threshold. Unknown system themes are inferred from the configured background.

Configurable key bindings are parsed atomically as `keybind=ctrl+shift+t=new_tab` entries. Supported keys are printable ASCII plus `space`, `insert`, `left`, `right`, `up`, `down`, `pageup`, `pagedown`, and `f11`; supported modifiers are `ctrl`, `shift`, and `alt`. Binding a key to the special action `none` unbinds it: the entry shadows the default bound to the same key and modifiers, and the key then passes through to the terminal. Supported actions are `vi_toggle`, `search_toggle`, `save_workspace`, `new_tab`, `close_tab`, `next_tab`, `previous_tab`, `copy`, `paste`, `theme_toggle`, `contrast_cycle`, `profile_next`, `settings`, `quake_toggle`, `prompt_previous`, `prompt_next`, `url_hints`, `move_tab_left`, `move_tab_right`, `fullscreen_toggle`, `copy_last_command_output`, `export_scrollback`, `scrollback_pager`, `font_zoom_in`, `font_zoom_out`, `font_zoom_reset`, `split_right`, `split_down`, `focus_next_pane`, `focus_pane_left`, `focus_pane_right`, `focus_pane_up`, `focus_pane_down`, `resize_pane_wider`, `resize_pane_narrower`, `resize_pane_taller`, `resize_pane_shorter`, `new_window`, `unicode_input`, `zoom_toggle`, and `none`. `keybind` entries merge with the built-in defaults: a binding overrides the default for the same key and modifiers, and is added otherwise. Direct tab selection with Ctrl+Shift+1..8 and Shift+Insert paste compatibility remain fixed.

Keyboard URL hints are activated by the configurable `url_hints` action (Ctrl+Shift+O by default). The implementation scans the currently visible viewport for unique OSC 8 hyperlinks and assigns at most 26 one-key labels beginning at `a`. Typing a label is an explicit open request and passes only the stored URI to the URL broker; Escape cancels. This is a bounded keyboard-hint subset: no multi-key labels, no non-URL text hinting, and no off-screen scan. It intentionally does not weaken hyperlink scheme validation or use clipboard-write side effects.

The Kitty keyboard protocol is implemented as a bounded progressive-enhancement subset. `CSI > flags u`, `CSI < [n] u`, `CSI = flags ; mode u`, and `CSI ? u` maintain independent eight-entry stacks for the normal and alternate screens. Supported flags are 1 (disambiguate printable/escape keys), 2 (press/repeat/release event types), 4 (alternate shifted/base-layout keys for ASCII keys), 8 (report printable keys as escape codes), and 16 (associated text for ASCII keys); no requested bits are masked off now, but non-ASCII layout/IME text is omitted rather than guessed. Plain Enter remains carriage return, matching the protocol quickstart compatibility rule. Functional-key encoding currently remains the existing xterm-compatible encoding rather than Kitty functional numbers; this is an explicit compatibility boundary, not a claim of complete Kitty protocol support.

Workspace persistence includes bounded plain-text scrollback snapshots in addition to titles, working directories, tab order, and active tab. At most the final 80 logical rows and 4096 UTF-8 bytes per tab are captured. The workspace format stores those bytes as hexadecimal in a fourth optional tab field; control semantics and attributes are intentionally not serialized. Restore replays only plain text into the new terminal before shell output, translating logical newlines to carriage-return/line-feed pairs. This provides visible/restorable session context without trusting saved terminal control sequences or executing saved bytes as input.

Tab reordering uses the configurable `move_tab_left` and `move_tab_right` actions (Ctrl+Shift+PageUp/PageDown by default). Reordering swaps complete terminal-session objects, including PTY hub ownership and per-tab UI state; it does not restart shells or replay output. Direct numeric tab selection therefore always denotes the visible slot order after reordering.

Fullscreen toggling uses the configurable `fullscreen_toggle` action (unmodified F11 by default) and SDL's desktop fullscreen mode. Terminal resize remains event-driven; fullscreen does not alter scrollback or session state.

OSC 133 records bounded command metadata for at most 64 recent commands. `A` begins a record, `B` records input start, `C` records output start, and `D[;status]` records completion. The `copy_last_command_output` action (Ctrl+Shift+G by default) copies the latest completed output row range as plain text through the logical-row copy path. Circular scrollback eviction adjusts prompt and command row references downward and invalidates fields whose rows have been evicted; copies therefore cannot alias evicted content. Resize reflow remains a documented semantic boundary for historical command ranges.

Scrollback search supports match navigation. Editing the query restarts at the newest match; Enter moves to the next older match and Shift+Enter reverses toward newer matches. Search never wraps implicitly, so reaching an end is observable rather than silently jumping to the opposite end.

Mouse selection includes double-click word selection and triple-click row selection. Word characters are the documented bounded set ASCII alphanumerics plus `_-./:@`; Unicode word segmentation is intentionally not inferred from bytes. Double-click completion copies through the same primary-selection path as drag selection. Triple-click selects the current logical row's full cell width while copy trimming trailing blank cells.

Remote control is opt-in through `remote_control=enabled` because it can inject terminal input. When enabled, a Unix-domain socket is created before sandboxing inside a user-owned 0700 control directory and the socket itself is chmod 0600. Command messages cross into the main UI loop through a datagram socketpair, preserving message boundaries after the sandbox is entered. The bounded initial protocol supports new tab, close tab, next/previous tab, and hex-encoded input injection (`T` frames); arbitrary filesystem paths are not accepted as socket names, only a filename inside the secure control directory.

Workspace persistence is automatic on normal terminal shutdown in addition to the explicit save binding. The autosave uses the same bounded plaintext format as manual saves and therefore must not be treated as secret-safe storage; it preserves tab titles, working directories, active tab, and bounded scrollback snapshots, not process state or full cell attributes.

Scrollback search uses smart-case semantics: an all-lowercase ASCII query matches ASCII letters case-insensitively, while any uppercase ASCII letter makes the query case-sensitive. Non-ASCII bytes are compared exactly; Unicode case folding is intentionally not guessed by the UI layer.

Window opacity is an opt-in compositor-level presentation setting (`opacity=0.2` through `opacity=1.0`). It does not alter terminal cell colors or semantic content; it only asks the window system/compositor to blend the whole window. Invalid values are rejected rather than silently clamped.

The scrollback pager dumps scrollback to an internal scratch file in the xdg state directory (opened before sandboxing, so terminal output cannot choose or change the path at runtime) and opens it read-only in the configured pager. Export writes logical lines as plaintext, joining wrapped rows without inserting a newline and ending unwrapped rows with LF; cell colors, attributes, images, and hyperlink metadata are intentionally not represented.

Multiline clipboard paste defaults to explicit confirmation (`paste_multiline=confirm`). While the confirmation is active, pasted bytes are held outside the PTY input stream; `y` submits the exact bounded clipboard text through the normal paste filter/bracketed-paste path, while `n` or Escape discards it. Single-line paste remains immediate. `paste_multiline=allow` is available but weaker because multiline text can execute multiple shell commands. Paste text larger than 1 MiB is rejected rather than queued without bound.

The remote-control input frame supports optional tab targeting: unqualified `T<hex>` targets the active tab for backward compatibility, while `T@<slot>:<hex>` targets a specific live tab slot. `F<slot>` focuses a live tab. Slot numbers are decimal and bounded by the fixed workspace capacity; frames naming inactive or out-of-range slots are discarded. This control plane can inject input into shell sessions and therefore remains disabled unless explicitly configured.

Scrollback pager handoff first writes the bounded plaintext export and then opens the configured pager in a new terminal tab. The export path is single-quote shell quoted exactly; metacharacters in the path cannot alter the command. The pager string itself is trusted local configuration, not terminal-controlled input, and simple shell command separators are rejected. Arbitrary-command execution is not exposed through the remote-control protocol; the broker command path is used only for this user-initiated pager action.

Bell and notification events are tracked independently for each terminal tab. An inactive tab receiving either event is marked with an attention indicator in the tab bar until that tab is activated. Event state is queued per tab rather than dropped, so terminal output produced while another tab is active is not semantically lost.

Remote-control queries use the same owner-only Unix socket but are read-only. `Q` returns a bounded line-oriented snapshot: a version line, tab count and active slot, then one line per tab containing the slot plus hex-encoded title and working directory. Hex encoding prevents terminal-controlled titles from injecting newline or control bytes into scripting output. The snapshot is published from the UI event loop and is therefore eventually consistent rather than a synchronous lock on terminal state.

Kitty keyboard functional keys use the protocol's canonical forms: legacy-compatible navigation/function keys are encoded with their specified letter or tilde terminators, while keys without legacy meaning use Private Use Area numbers terminated by `u`. Enter, Tab, and Backspace remain legacy bytes in disambiguation-only mode as required for crash recovery, but are canonical CSI-u events when report-all-keys mode is enabled. Modifier-key events are emitted only in report-all-keys mode; disambiguation mode does not emit separate modifier-key press events.

Runtime font zoom recreates the font/rendering pipeline at the requested size and recomputes the terminal grid from the unchanged window pixel size. It does not pre-rasterize a fixed set of font sizes. A pre-sandbox font broker owns filesystem access: the sandboxed UI asks it for a font path, receives an already-open descriptor over the pre-established Unix socketpair, and memory-maps that descriptor read-only. FreeType therefore can instantiate primary and fallback fonts at new sizes without relaxing the sandbox or preloading font files into committed memory. The broker accepts only bounded-size regular font files beneath recognized user/system font directories; it is not a general file-reading service.

Split panes use a binary-tree layout within each tab, independent of the tab strip. A split converts the focused leaf into an internal node whose first child retains the existing terminal and whose second child is a newly spawned shell in the same working directory. `split_right` (Ctrl+Shift+D) divides with a vertical divider side by side; `split_down` (Ctrl+Shift+J) divides horizontally top over bottom. Space is shared evenly after reserving exactly one cell row or column for the divider; when a region is too small the split is rejected rather than producing zero-size panes. Closing a pane (Ctrl+Shift+W or remote `C`) contracts its parent so the sibling subtree absorbs the freed space; closing the last pane closes the tab. `focus_next_pane` (Ctrl+Shift+N) cycles leaves in depth-first order. Keyboard input, mouse selection, scrollback, search, vi mode, IME, and prompt/notification state are per-pane; inactive panes continue to receive and render their terminal output but never steal focus. Clicking inside an inactive pane focuses it and intentionally does not also start a selection, so the click cannot mutate the wrong pane's state. Mouse cell coordinates are translated per pane before being reported to applications. Workspace persistence format v2 serializes the complete binary layout tree of every tab (node structure, orientation, ratios, active leaf) plus the working directory and bounded plaintext scrollback of every pane. Restore recreates each pane shell in its saved directory and rebuilds the exact tree; if a pane shell fails to spawn, the remaining tree is still restored and the missing leaf is simply absent. The format is versioned explicitly (`niatemu-session-v2`) and unrecognized content is rejected rather than partially interpreted.

Remote control ordering semantics: focus-changing commands (`C`, `F`, `>`, `<`, `V`, `H`, `P`, `N`) are applied one per UI-loop iteration, and further commands remain queued in the datagram socket until the focus change completes. This prevents a close or split from being applied to a stale active pane when commands arrive in a burst. `V` splits right, `H` splits down, and `P` focuses the next pane; like all control commands they require `remote_control=enabled`.

Directional pane focus (Ctrl+Alt+arrow by default) navigates the binary layout tree spatially: moving toward a split edge selects the outermost leaf of the adjacent subtree. Because the layout model is a tree rather than a pixel map, crossing a full-height or full-width neighbor cannot preserve the cursor's visual row or column; the chosen pane is deterministic but round-tripping is not guaranteed. This is a deliberate bounded semantic, documented rather than silently approximate.

Split ratios are adjustable per internal layout node, defaulting to 50 percent of the available space after the divider cell. Resize actions (Ctrl+Alt+Shift+arrow by default) move the nearest ancestor divider of matching orientation by five percent, clamped to 10–90 percent so no pane can be resized out of existence. Ratio changes recompute every affected pane's cell geometry and PTY window size; they never reorder panes or alter focus.

## Inline images (kitty graphics subset)

The terminal implements a bounded subset of the kitty graphics protocol: APC `G` commands with action `T`/`t` and the **direct transmission medium only** (`t=d`, base64-encoded PNG inline in the escape sequence). Placements anchor to the logical row at the cursor when the command executes and scroll with content exactly like text; an image is removed when its anchor row falls out of scrollback, matching the eviction semantics of prompt marks. Images render only on the normal screen and are composited over the cells they occupy, scaled to their cell span (explicit `c`/`r` keys or the intrinsic pixel size divided by the cell size).

The file-based transmission medium (`t=f`) is deliberately unsupported: the mandatory runtime sandbox prevents the terminal process from opening arbitrary files, and this is treated as a security property rather than a limitation to work around — terminal output can never cause the emulator itself to read the filesystem. Chunked multi-command transmission (`m=1` continuation keys) is implemented: payload fragments are reassembled in a bounded 48 MiB base64 buffer (enough for a 32 MiB PNG) before decoding, which is what makes images larger than a single escape sequence possible without growing the parser string buffer. Deletion commands are implemented for two targets: `a=d,d=i,i=<id>` removes all placements with the given image id and `a=d,d=a` removes every placement. iTerm2 inline images (OSC 1337 `File=inline=1:<base64 png>`) are implemented through the same PNG decode and placement pipeline, bounded by the OSC string capacity. Sixel graphics are implemented with a streaming decoder: DCS sixel data is decoded incrementally as bytes arrive rather than buffered, so image size is not limited by the parser string capacity. The decoder implements color register definition and selection, the repeat introducer, carriage return and newline semantics, and bounds images to 1024x768 pixels with a transient indexed-pixel buffer that is freed after conversion. Raster attributes are parsed but ignored. Animation, z-ordering and unicode placeholders are not yet implemented; unsupported commands are ignored rather than partially interpreted. The PNG decoder is memory-capped at 32 MiB compressed input, 8192 pixels per side and 32 Mi pixels (128 MiB RGBA) per image; placements are bounded to 16 per terminal and the UI keeps at most 16 decoded images totaling 128 MiB. PNG decoding uses stb_image in a separate strict-seccomp helper process (with an in-process fallback only if the helper could not start); the parser and UI still receive only bounded typed state.

## Multiple OS windows

Multiple OS windows are supported through a process-per-window architecture (the model also used by Alacritty): `ctrl+shift+m` asks the pre-sandbox session broker to fork and execute a fresh, fully independent instance of the emulator. This is a deliberate safety-oriented design rather than a missing feature — a crash or decoder fault in one window can never affect another window, and each window gets its own sandbox, broker, sessions and workspace state. The trade-off is explicit: windows do not share tabs or a multiplexer, and because each instance owns its workspace independently, two instances writing the same `session_file` race with each other — per-instance session files are the documented configuration for multi-window use. The new instance is spawned by the broker because the sandboxed renderer process cannot execute programs; terminal output has no path to trigger window creation.

## Serial device transport

Setting `serial_device=/dev/ttyUSB0:115200` in the config replaces the initial shell session with a direct serial connection. The device is opened by the pre-sandbox session broker (the sandboxed terminal process cannot open new devices), configured with `cfmakeraw` plus the requested baud rate, and passed back over the broker socket. Input and output use the identical transport-agnostic read/write path as PTY sessions; there is no local echo, no line discipline emulation, and no child process lifecycle — the session never auto-closes on process exit because there is none. Baud rates outside the supported table fall back to 115200. Shells or applications can still be used over serial by remote endpoints; terminal semantics (escape parsing, scrollback, search) are transport-independent and apply unchanged.

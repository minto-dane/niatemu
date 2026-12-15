#ifndef ISO_PROTOCOL_H
#define ISO_PROTOCOL_H

/* shared-memory protocol between the memory-safe parser process (Fil-C)
   and the ui process. see docs/parser-isolation-threat-model.md.

   layout of the shm segment:
     header (fixed) — seqlock, dimensions, offsets into the variable regions
     cell region    — visible screen cells, row-major, plain data
     string region  — NUL-terminated utf-8 strings (graphemes, hyperlinks,
                      title), referenced by byte offset from region start
   every value inside the segment is either plain data or an offset relative
   to the segment base: no pointers ever cross the boundary. */

#include <stdint.h>

#define ISO_MAGIC 0x4e49534fu /* "NISO" */
#define ISO_MAX_COLUMNS 2048u
#define ISO_MAX_ROWS 512u
/* geometry cap for the shared segment layout: the cell region uses this
   fixed stride regardless of the live dimensions, so resizing never moves
   regions and never requires segment regrowth. the memfd is sparse —
   untouched rows cost no resident memory, so the cap is a layout constant
   rather than a memory commitment */
#define ISO_LAYOUT_COLUMNS 512u
#define ISO_LAYOUT_ROWS 200u
#define ISO_STRING_REGION_BYTES (256u * 1024u)
#define ISO_SCROLLBACK_ROWS 1024u

/* one screen cell in the wire format. intentionally plain: no pointers,
   no padding-dependent layout, fixed width types only */
typedef struct IsoCell {
    uint32_t scalar;        /* codepoint for single-char cells; 0 when the
                               grapheme string table must be consulted */
    uint32_t grapheme_off;  /* byte offset in the string region, or 0 */
    uint32_t hyperlink_off; /* byte offset in the string region, or 0 */
    uint32_t foreground;    /* packed rgba matching TermCell encoding */
    uint32_t background;
    uint16_t attrs;         /* bold/italic/etc bitset, same values as core */
    uint8_t width;          /* 1 or 2 */
    uint8_t continuation;   /* wide-char continuation cell */
} IsoCell;

/* shared layout arithmetic — both sides must agree exactly. layout:
   header | visible cells (ISO_LAYOUT_ROWS rows at ISO_LAYOUT_COLUMNS
   stride) | scrollback ring (ISO_SCROLLBACK_ROWS rows at the same
   stride) | string region | slack */
#define ISO_VISIBLE_BYTES ((size_t)ISO_LAYOUT_COLUMNS * ISO_LAYOUT_ROWS * sizeof(IsoCell))
#define ISO_SCROLLBACK_BYTES ((size_t)ISO_SCROLLBACK_ROWS * ISO_LAYOUT_COLUMNS * sizeof(IsoCell))
#define ISO_VISIBLE_OFF ((uint32_t)sizeof(IsoHeader))
#define ISO_SCROLLBACK_OFF ((uint32_t)(sizeof(IsoHeader) + ISO_VISIBLE_BYTES))
#define ISO_STRINGS_OFF ((uint32_t)(sizeof(IsoHeader) + ISO_VISIBLE_BYTES + ISO_SCROLLBACK_BYTES))
#define ISO_PLACEMENTS_OFF ((uint32_t)(sizeof(IsoHeader) + ISO_VISIBLE_BYTES + ISO_SCROLLBACK_BYTES + ISO_STRING_REGION_BYTES))

typedef struct IsoHeader {
    volatile uint32_t seqlock_lo;  /* even = stable, odd = writer active */
    volatile uint32_t seqlock_hi;
    uint32_t magic;
    uint32_t version;
    uint16_t columns;
    uint16_t rows;
    uint16_t cursor_row;
    uint16_t cursor_column;
    uint8_t cursor_visible;
    uint8_t screen_is_alternate;
    uint32_t scrollback_count;
    uint32_t scrollback_epoch;   /* monotonic push counter — drives history export and eviction tracking in the ui */
    uint32_t scrollback_start;   /* physical ring slot (mod ISO_SCROLLBACK_ROWS) holding logical line 0 (oldest). the parser appends new lines into the ring instead of shifting the whole region every frame; consumers map logical index i to slot (scrollback_start + i) % ISO_SCROLLBACK_ROWS */
    uint32_t frame_counter;    /* increments once per published frame */
    uint32_t cell_region_off;
    uint32_t string_region_off;
    uint32_t string_region_used;
    uint32_t title_off;        /* byte offset in the string region, or 0 */
    uint32_t damage_row_lo;    /* inclusive first dirty row this frame */
    uint32_t damage_row_hi;    /* exclusive end of the dirty range: rows are
                                  [damage_row_lo, damage_row_hi); lo == hi
                                  (both 0) means no visible cell changed.
                                  the parser computes this from the exact
                                  wire bytes it rewrote, so consumers may
                                  reconvert only this range */

    uint64_t modes;            /* TermMode bitset — input encoding and ui
                                  behavior depend on parser-owned modes */
    uint8_t cursor_style;      /* TermCursorStyle as integer */
    uint8_t cursor_blink;
    uint8_t cursor_rgb[3];
    uint8_t default_fg[3];
    uint8_t default_bg[3];
    uint8_t palette[256][3];
    uint8_t color_scheme_dark;
    /* keyboard encoding state replica: the ui encodes keys client-side as
       pure functions of these values. this is sound in the threat model —
       encoding is output generation, not untrusted-input parsing; a
       malicious parser can only mis-encode keystrokes bound for its own
       shell. there is an inherent mode-vs-keystroke race (frame latency),
       the same class ssh/mosh have; documented in the threat model */
    uint32_t kitty_keyboard_flags;
    uint8_t modify_key_modes[8];   /* key categories 0..7 (5 is unused) */
    uint8_t modify_key_ignore[8];
    uint8_t format_key_modes[8];
    uint8_t modify_other_keys;
    uint8_t modify_other_keys_ignore;
    uint8_t format_other_keys;
    /* soft-wrap bitmaps: bit N set means logical row N continues onto the
       next row. visible_wrapped covers the visible rows (indexed by
       visible row), scrollback_wrapped covers scrollback lines 0..1023.
       published with every frame so the ui can join wrapped lines when
       copying — byte-identical to termcore semantics */
    uint32_t last_output_row;       /* most recent completed command output range */
    uint32_t last_finish_row;
    uint8_t last_command_valid;
    uint8_t _cmd_pad[3];
    uint16_t placement_count;       /* valid entries in the placement region */
    uint16_t _placement_pad;
    uint16_t prompt_mark_count;     /* up to 256 — oldest marks dropped beyond */
    uint16_t _prompt_pad;
    uint32_t prompt_marks[256];     /* logical rows, termcore ordering */
    uint32_t working_directory_off; /* interned string, 0 when unknown */
    uint8_t progress_state;   /* termcore progress state, republished each frame */
    uint8_t progress_value;   /* 0..100 */
    uint8_t _progress_pad[6];
    uint8_t visible_wrapped[32];
    uint8_t scrollback_wrapped[128];
    uint8_t _reserved[25];
} IsoHeader;

#define ISO_VERSION 2u /* v2: scrollback region is a ring addressed by header->scrollback_start */

/* control channel opcodes on the socketpair: small fixed-size frames */
#define ISO_MSG_INPUT 1u    /* ui -> parser: bytes for the pty */
#define ISO_MSG_RESIZE 2u   /* ui -> parser: new dimensions */
#define ISO_MSG_WAKEUP 3u   /* parser -> ui: new frame is published */
#define ISO_MSG_SCROLLBACK_REQ 4u /* ui -> parser: request scrollback rows */
#define ISO_MSG_SCROLLBACK_REP 5u /* parser -> ui: scrollback rows follow */
/* semantic input forwarding: key encoding depends on mode state that only
   the parser owns (application cursor keys, kitty keyboard flags, mouse
   modes), and attackers control that state — therefore encoding MUST
   happen parser-side. the ui forwards physical input events and the
   parser encodes them against its own modes before writing to the pty. */
#define ISO_MSG_EVENT_BELL 8u        /* parser -> ui: transient bell */
#define ISO_MSG_EVENT_OSC52 9u       /* parser -> ui: [u8 targets][utf8 payload] */
#define ISO_MSG_EVENT_NOTIFICATION 10u /* parser -> ui: [utf8 payload] */
#define ISO_MSG_EVENT_OVERFLOW 11u   /* parser -> ui: output overflow occurred */
#define ISO_MSG_INITIAL_COLORS 16u  /* ui -> parser: [fg3][bg3][palette16x3] initial theme colors */
#define ISO_MSG_EVENT_STATE 15u      /* parser -> ui: payload u32 mask of payload-less state events
                                       (title/color/size/progress/screen/cursor changed) */
#define ISO_MSG_EVENT_IMAGE 12u      /* parser -> ui: image ready; payload/pixels in memfd (SCM_RIGHTS) */
#define ISO_MSG_SET_SPAN 13u         /* ui -> parser: image span set by the ui */
#define ISO_MSG_REPLAY 14u           /* ui -> parser: bytes for the terminal state machine
                                        directly (session restore) — NEVER the pty */
/* image event payload layout (the fd carries the bulk bytes):
   [u32 image_id][u8 flags bit0=direct bit1=sixel][u8 x3 pad][u32 width][u32 height] */
typedef struct IsoImageEvent {
    uint32_t image_id;
    uint8_t flags;
    uint8_t _pad[3];
    uint32_t width;
    uint32_t height;
} IsoImageEvent;
/* placement region: fixed capacity, republished per frame */
#define ISO_MAX_PLACEMENTS 256u
typedef struct IsoPlacement {
    uint32_t logical_row;
    uint16_t column;
    uint16_t rows_span;
    uint16_t cols_span;
    uint32_t image_id;
    uint8_t span_pending;
    uint8_t _pad[3];
} IsoPlacement;  /* 16 bytes */
#define ISO_PLACEMENTS_BYTES (ISO_MAX_PLACEMENTS * sizeof(IsoPlacement))
#define ISO_MSG_KEY 6u      /* ui -> parser: keysym event, encode parser-side */
#define ISO_MSG_MOUSE 7u    /* ui -> parser: mouse event, encode parser-side */

typedef struct IsoKeyMsg {
    uint32_t keysym;    /* xkb keysym for key events, or unicode scalar for text */
    uint8_t modifiers;  /* termcore modifier mask (shift=1 alt=2 ctrl=4 super=8) */
    uint8_t is_text;    /* nonzero: encode as text input, not a keysym */
    uint8_t pad[2];
} IsoKeyMsg;

typedef struct IsoMouseMsg {
    uint32_t code;
    uint16_t column;
    uint16_t row;
    uint8_t release;
    uint8_t pad[3];
} IsoMouseMsg;

typedef struct IsoResizeMsg {
    uint16_t columns;
    uint16_t rows;
} IsoResizeMsg;

#endif

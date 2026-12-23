/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Felucca UI drawing: the header, the four knob cards, the footer (steps + engine / preset / page)
 * and the frame; the panel between the cards and the footer is ui_graph.c. The layout:
 * flat SURF cards and panels on BG,
 * rounded corners, no rules (MENU > STYLE LINE: no SURF, 1 px rules between the areas instead: draw_gaps), colours from the theme tokens only (gfx.c T_*).
 * Type, by role: M (15 px) what is read: values, titles, messages, every list's rows, the
 * selected item's detail; S (12 px) what describes it: labels, units, key hints (a keycap's word), the footer, map
 * and layer cells, graph annotations, document text; L (28 px) the one big readout of a screen. Where M cannot fit
 * (a card value with its unit wider than the card, a dialog question or a header message too long) it is set in S;
 * free text (names) is ellipsised at its size. */
static void draw_menu(void);
static int name_on(void);                              /* NAME (ui_name.c) */
static uint64_t lock_held(void);                       /* parameter locks: the steps held on STEP (ui_input.c) */
static void name_draw(void);
#include "ui_help.c"                                   /* 1.5: HELP's hints (draw_foot, ui_layer.c draw_layer) */

/* --------------------------------------------------------- drawing --- */
#define COL_W CARD_W                                  /* a card: 57 x 44 at x 3 + 59 c, y 28 */
#define COL_H CARD_H

static int32_t batt_level(void)                         /* thresholds 531 / 561 / 591 on ADC ch3 */
{
    return song.batt_raw >= 591 ? 3 : song.batt_raw >= 561 ? 2 : song.batt_raw >= 531 ? 1 : 0;
}
/* A USB host powers us; there is no separate charger status line.
 * 4 means external power (a steady bolt inside the battery), otherwise its level. */
static int32_t batt_shown(void)
{
    if (usb.config && !usb.suspended)
        return 4;
    return batt_level();
}

/* REC: filled, the selected track armed; outlined, another track armed */
static void draw_rec_mark(int32_t x, uint16_t bg)
{
    if (song.rec)
        cv_icon_mid(x, H_HEAD / 2, 16, (song.rec >> song.sel) & 1u ? ICON_X_REC : ICON_X_REC_O, T_REC, bg);
}

/* the battery: a 16 px Fukiai icon. The stock thresholds give 0..3 bars of 3; the font has 0..4 bars of 4:
 * each level takes the nearest share, 0 -> battery_0 (empty), 1 (1/3) -> battery_1 (1/4), 2 (2/3) ->
 * battery_3 (3/4), 3 (full) -> battery_4 (battery_2 is not used); USB power: battery_charging.
 * Colours as the drawn battery had them: one bar left the accent, empty MID (its outline), else THEME; USB power
 * (1.8): green (T_OK) */
static uint32_t batt_icon(int32_t lvl)
{
    static const uint8_t I[5] = {ICON_X_BAT0, ICON_X_BAT1, ICON_X_BAT3, ICON_X_BAT4, ICON_X_BAT_CHG};
    return I[clamp(lvl, 0, 4)];
}
static void draw_battery(int32_t bx)
{
    int32_t lvl = batt_shown();
    cv_icon_mid(bx, H_HEAD / 2, 24, batt_icon(lvl), lvl == 4 ? T_OK : lvl == 1 ? T_WARN : lvl == 0 ? T_MID : T_THEME, T_BG);   /* 24 px: the glyph is wide and short */
}

/* ---------------------------------------------------- rolling digits --- */
/* A number that changes rolls its changed digits like a slot machine; only the drawing: the value, the gauge,
 * the hot colour and the sound change at once. Up: the old digit leaves upward and the new one comes from below;
 * down: the reverse. ROLL_FRAMES UI frames (ui.frame, ~135 ms) on an integer ease-out (ROLL_EASE: cubic, over
 * half-way in a quarter of the time, no overshoot); the ones digit first, each place one frame later, all ending
 * together on a frame equal to the static render. Clipped to the value strip, which alone is redrawn while it
 * rolls (a card: rows ROLL_Y.., the header: the BPM's columns). Characters other than digits never roll.
 * A change during a roll retargets it: it restarts from the value it was going to. Shown at once (no roll):
 * a change within ROLL_SNAP frames of the last one (a fast turn reads better as plain numbers), another
 * shape (length, sign, a non-digit, a name or an enum, a value set in S), another label or unit, a track /
 * engine / palette change (ui.roll[].sig), ui.force (a page change), a card's first draw; MENU > ANIM OFF (#46). */
#define ROLL_FRAMES 9u
#define ROLL_SNAP 3u                                    /* frames (~45 ms) */
#define ROLL_BPM 4u                                     /* ui.roll[]: the four cards, then the header BPM */
#define ROLL_Y 18                                       /* a card's value strip: rows 18..34, its figures (21..31) in the middle, */
#define ROLL_H 17                                       /* the label (MONO's chip: to row 17) above it, the gauge (38) below */
static const uint8_t ROLL_EASE[17] = {0, 45, 84, 118, 147, 172, 193, 210, 223, 234, 242, 247, 251, 253, 254, 255, 255};

static int roll_digit(char c) { return c >= '0' && c <= '9'; }
/* +1 / -1: b rolls in from a (same length, digits where a has digits, the rest equal and one of + - .),
 * the sign of b - a; 0: b is shown at once */
static int roll_dir(const char *a, const char *b)
{
    uint32_t i;
    int d = 0, neg = 0;
    for (i = 0; a[i] || b[i]; i++) {
        if (i + 1u >= sizeof ui.roll[0].from || roll_digit(a[i]) != roll_digit(b[i]))
            return 0;
        if (!roll_digit(a[i]) && (a[i] != b[i] || (a[i] != '-' && a[i] != '+' && a[i] != '.')))
            return 0;
        neg |= a[i] == '-';
        if (!d && a[i] != b[i])
            d = b[i] > a[i] ? 1 : -1;
    }
    return neg ? -d : d;
}
/* field k now shows b instead of a: roll (a retarget mid-roll), or snap */
static void roll_note(uint32_t k, const char *a, const char *b, int snap)
{
    uint32_t el = (uint8_t)(ui.frame - ui.roll[k].t0);
    int d = roll_dir(a, b);
    ui.roll[k].t0 = (uint8_t)ui.frame;
    ui.roll[k].from[0] = 0;
    if (snap || !d || el < ROLL_SNAP || (ui_prefs & PREF_ANIM_OFF))
        return;
    str_cpy(ui.roll[k].from, a, sizeof ui.roll[k].from);
    ui.roll[k].dir = (int8_t)d;
}
/* s (M) at x, y with field k's roll: each character at its pen in s (the digits are tabular and never kerned,
 * so the old value has the same pens); a rolling digit has moved o of the strip's h rows (ROLL_EASE, one frame
 * later per place from the right), clipped to the strip. The roll's last frame clears it: the static text. */
static int32_t roll_text(uint32_t k, int32_t x, int32_t y, const char *s, uint16_t fg)
{
    const aafont_t *f = &AF_M;
    uint32_t e = (uint8_t)(ui.frame - ui.roll[k].t0) + 1u, i, p = 0;
    const char *a = ui.roll[k].from;
    int32_t cy = k < ROLL_BPM ? ROLL_Y : 0, h = k < ROLL_BPM ? ROLL_H : H_HEAD;
    uint16_t bg = k < ROLL_BPM ? T_SURF : T_BG;
    char t[8], ch[2] = {0, 0};
    if (e >= ROLL_FRAMES)
        ui.roll[k].from[0] = 0;
    if (!a[0])
        return cv_text_on(x, y, f, s, fg, bg);
    str_cpy(t, s, sizeof t);
    for (i = 0; s[i]; i++)
        p += (uint32_t)roll_digit(s[i]);
    cv_cy0 = (int16_t)(cy + cv_oy);                     /* the strip (the static characters lie inside it) */
    cv_cy1 = (int16_t)(cy + cv_oy + h);
    cv_scroll = 1;                                      /* (the lint: rolling digits are cut on purpose) */
    for (i = 0; s[i]; i++) {
        int32_t px, ny = y;
        t[i] = 0;
        px = x + text_w(f, t);                          /* (its pen: no digit kerns) */
        t[i] = s[i];
        p -= (uint32_t)roll_digit(s[i]);
        if (s[i] != a[i]) {                             /* p: the places right of it */
            int32_t o = 0, dir = ui.roll[k].dir;
            if (e > p)                                  /* (e < ROLL_FRAMES: the LUT index stays in 1..16) */
                o = (int32_t)((ROLL_EASE[((e - p) * 32u / (ROLL_FRAMES - p) + 1u) >> 1] * (uint32_t)h + 128u) >> 8);
            ch[0] = a[i];
            cv_text_on(px, y - dir * o, f, ch, fg, bg);
            ny = y + dir * (h - o);
        }
        ch[0] = s[i];
        cv_text_on(px, ny, f, ch, fg, bg);
    }
    cv_cy0 = 0;
    cv_cy1 = (int16_t)cv_h;
    cv_scroll = 0;
    return x + text_w(f, s);
}

/* the header (y 0..24), three calm slots (1.2):
 *   left    the selected track's cushion (ink 4..20), the PROJECT slot letter of its pattern ("1 A", head_slot), the REC
 *           mark attached (filled: it is armed; outlined: another). A message centred hides the letter (its room)
 *   centre  the play state (stop, play, the song's disc), the metronome and the BPM (BPM LOCK ON: a lock right of
 *           it), the group's ink centred on x 120 (head_geo). The metronome swings on the click's beats (seq.c click_beat_now): mirrored
 *           on the bar's 2nd and 4th, the accent's on its 1st; stopped, still and MID
 *   right   the octave, or the song row while a song plays (ending at 208), and the battery (ink 216..236; its bolt
 *           says USB power: no separate USB icon)
 * A message or a layer's label replaces the centre and the octave, centred on x 120, up to
 * 166 px; while the BPM is being changed (a SELECT turn: bpm_t) or in the GLO layer the centre stays and the message
 * goes right of the BPM (over the right slot). Every element's ink centred on row 12 (H_HEAD / 2; ui_test.c
 * test_head_centres): icons by cv_icon_mid, text by its capitals' band (CAP_IN; the odd row left over above it, as
 * everywhere): M (BPM, the song row, the octave, a message: capitals rows 6..16) from y 2, S (OCT, a key hint: rows 7..15)
 * from y 4 */
#define HEAD_SY CAP_IN(S, H_HEAD)
#define HEAD_MY CAP_IN(M, H_HEAD)
#define HEAD_TRK_X 4                                   /* the track cushion's cell */
#define HEAD_REC_X 20                                  /* the REC mark's cell (ink 23..33), after the slot letter if any */
#define HEAD_SLOT_X 23                                 /* the slot letter's pen (ui_draw.c head_slot) */
#define HEAD_BAT_X 214                                 /* the battery's cell */
#define HEAD_GRP_R 208                                 /* the octave / song row ends here */
#define HEAD_MSG_W 166                                 /* a message centred on x 120: 37..203 (after the REC mark) */
#define HEAD_GAP 4                                     /* ink to ink: the metronome -> the BPM -> the lock */
#define HEAD_PLAY_GAP 6                                /* the play state -> the metronome */
/* the header's centre (1.5.6): the play state, the metronome and the BPM (BPM LOCK ON: its lock) as one group, its
 * ink (gx0 .. gx1, past it) centred on x 120 (before: the BPM's alone, the rest hanging off to the left). The play
 * state's slot (px0 .. px1) is as wide as the wider of stop and play, so the group stays put on PLAY / STOP (the
 * narrower ink right-aligned in it, its gap to the metronome kept; a song's disc reaches a few px further left). The
 * digits are placed by as many 0s as the BPM has digits (tabular figures: the same advance), so nothing moves while
 * the tempo changes, only with a digit more or less (or BPM LOCK turned). bx: the pen of the BPM, b: its ink; the
 * metronome's ink (mx0 .. mx1, past it); the BPM's rolling strip (sx0 .. sx1: between the metronome's cell, either
 * way round, and the lock's) */
typedef struct { int32_t bx, b[4], mx0, mx1, sx0, sx1, px0, px1, gx0, gx1; } head_geo_t;
static void head_geo(head_geo_t *g, const char *bpm)
{
    int32_t ib[4], lb[4], pb[4], c = 16, pw, lw = 0;
    uint32_t sz = 16;
    char z[8] = "0000000";
    z[str_len(bpm) < 7u ? str_len(bpm) : 7u] = 0;
    text_ink(&AF_M, z, g->b);
    icon_ink(16, ICON_TEMPO, ib);
    if (icon_cell(&sz, ICON_TEMPO) >= 0)
        c = (int32_t)sz;
    icon_ink(16, ICON_X_STOP, pb);                     /* the play state's slot: the wider of stop and play */
    pw = pb[2] - pb[0];
    icon_ink(16, ICON_X_PLAY, pb);
    if (pb[2] - pb[0] > pw)
        pw = pb[2] - pb[0];
    icon_ink(16, ICON_X_LOCK, lb);
    if (ui_prefs & PREF_BPM_LOCK)
        lw = HEAD_GAP + lb[2] - lb[0];
    g->gx0 = HALF_UP(240 - (pw + HEAD_PLAY_GAP + (ib[2] - ib[0]) + HEAD_GAP + (g->b[2] - g->b[0]) + lw));
    g->px0 = g->gx0;
    g->px1 = g->px0 + pw;
    g->mx0 = g->px1 + HEAD_PLAY_GAP;
    g->mx1 = g->mx0 + (ib[2] - ib[0]);
    g->bx = g->mx1 + HEAD_GAP - g->b[0];
    g->gx1 = g->bx + g->b[2] + lw;
    g->sx0 = g->mx1 + (ib[0] > c - ib[2] ? ib[0] : c - ib[2]);
    g->sx1 = g->bx + g->b[2] + HEAD_GAP - lb[0];
}
/* the metronome with its ink at x0 (beat: click_beat_now; the 2nd and 4th mirrored, the same ink box; the 1st the
 * accent's). Mirrored by cv_flip: the cell's alpha drawn right to left, no second glyph */
static void head_metro(int32_t x0, int32_t beat)
{
    int32_t ib[4], c = 16;
    uint32_t sz = 16;
    icon_ink(16, ICON_TEMPO, ib);
    if (icon_cell(&sz, ICON_TEMPO) >= 0)
        c = (int32_t)sz;
    cv_flip = (uint8_t)(beat > 0 && (beat & 1));
    cv_icon_mid(x0 - (cv_flip ? c - ib[2] : ib[0]), H_HEAD / 2, 16, ICON_TEMPO, beat == 0 ? T_ACCENT : T_MID, T_BG);
    cv_flip = 0;
}
/* the width cv_free_hint(x, .., s, .., maxw) draws (its word, keycap and the ellipsised rest) */
static int32_t head_hint_w(const char *s, int32_t maxw)
{
    uint32_t n, i;
    int32_t id = kc_tag(s, &n), w = 0;
    char b[48];
    for (i = 0; id < 0 && i < 7u && s[i] && s[i] != ' '; i++)
        ;
    if (id < 0 && i && s[i] == ' ' && (id = kc_tag(s + i + 1u, &n)) >= 0) {
        char wd[8] = {0};
        uint32_t j;
        for (j = 0; j < i; j++)
            wd[j] = s[j];
        w = text_w(&AF_S, wd) + KH_GAP;
        s += i + 1u;
    }
    if (id >= 0 && kc_w((uint32_t)id) + KH_GAP < maxw - w) {
        w += kc_w((uint32_t)id) + KH_GAP;
        s += n;
        while (*s == ' ')
            s++;
        if (!*s)
            return w - KH_GAP;
    }
    text_fit(b, sizeof b, s, &AF_S, maxw - w);
    return w + text_w(&AF_S, b);
}
/* a key hint: a keycap first, or after the first word ("[SAVE] HOLD TO UNDO", "HOLD [GLO] QUICK"; cv_free_hint) */
static int head_is_hint(const char *s)
{
    uint32_t n, i;
    if (kc_tag(s, &n) >= 0)
        return 1;
    for (i = 0; i < 7u && s[i] && s[i] != ' '; i++)
        ;
    return i && s[i] == ' ' && kc_tag(s + i + 1u, &n) >= 0;
}
/* a message / a layer's label at x, or centred on x 120 (x < 0), at most maxw px with its
 * icon (ui.c MSG_NOFILE: the accent's) and a locked layer's lock. A message in M (as the panel's titles), a key hint
 * (a layer's label, "[SAVE] HOLD TO UNDO") in S as every keycap's word; a message M cannot hold in maxw (right of the
 * BPM; a long name) in S, ellipsised there if it must be */
static void head_msg(int32_t x, int32_t maxw)
{
    const char *m = ui.msg_t ? ui.msg : layer_head();
    int lock = !ui.msg_t && layer_locked();   /* #83: locked open (a double tap): the lock after its name */
    int icon = m[0] == MSG_NOFILE[0];
    int32_t lw = lock ? 15 : 0, iw = icon ? 16 + KH_GAP : 0;   /* the lock: its cell 6 px on, its ink to 15 */
    int big = !head_is_hint(m + icon) && text_w(&AF_M, m + icon) <= maxw - lw - iw;
    if (x < 0)
        x = 120 - HALF_UP(iw + (big ? text_w(&AF_M, m + icon) : head_hint_w(m + icon, maxw - lw - iw)) + lw);
    if (icon)
        x += cv_icon_mid(x, H_HEAD / 2, 16, ICON_X_NOFILE, T_ACCENT, T_BG) + KH_GAP;
    if (big) {
        GFX_HOOK_ALIGN(0, 0, 0, H_HEAD, AL_V, "header text on its middle");
        x = cv_text(x, HEAD_MY, &AF_M, m + icon, T_TEXT);
    } else {
        x = cv_free_hint(x, HEAD_SY, m + icon, T_TEXT, T_BG, maxw - lw - iw);   /* (may start with a keycap) */
    }
    if (lock)
        cv_icon_mid(x + 6, H_HEAD / 2, 16, ICON_X_LOCK, T_THEME, T_BG);
}
/* the slot letter after the track's cushion (1.2): the PROJECT slot of the pattern the selected track plays or edits.
 * A song playing: its section's slot for the track ("-" silent there); else the slot the working pattern came from
 * (ui.c pat_from: the last PROJECT load or save), with a mark ("A*") once it was edited since (its steps, LEN DIV SWING
 * GATE, QUANTIZE or automation: ui.c pat_from_sig); none at power-on, after a PHRASES pattern or the editor's restore.
 * b: the letter (b[1] '*' or 0); 0 = none */
static int head_slot(char *b)
{
    uint32_t k = song.sel % NTRK, s;
    b[1] = b[2] = 0;
    if (chain.running) {
        s = chain.lane[k];
        b[0] = s < 4u ? (char)('A' + s) : '-';
        return 1;
    }
    if (!pat_from[k] || pat_from[k] > 4u)
        return 0;
    b[0] = (char)('A' + pat_from[k] - 1u);
    if (pat_from_sig(TSEL) != pat_from_h[k])
        b[1] = '*';
    return 1;
}
/* the octave, or the song row while a song plays, its right end at HEAD_GRP_R */
static void head_group(void)
{
    char b[8];
    int32_t x;
    if (chain.running) {
        fmt_int(b, (int32_t)chain.row + 1);
        x = HEAD_GRP_R - (16 + 4 + text_w(&AF_M, b));
        x += cv_icon_mid(x, H_HEAD / 2, 16, ICON_X_SONG, T_MID, T_BG);   /* SONG: the disc */
    } else {
        str_cpy(b, song.octave > 0 ? "+" : "", sizeof b);
        fmt_int(b + str_len(b), song.octave);
        x = HEAD_GRP_R - (text_w(&AF_S, "OCT") + 4 + text_w(&AF_M, b));
        GFX_HOOK_ALIGN(0, 0, 0, H_HEAD, AL_V, "header text on its middle");
        x = cv_text(x, HEAD_SY, &AF_S, "OCT", T_MID);
    }
    GFX_HOOK_ALIGN(0, 0, 0, H_HEAD, AL_V, "header text on its middle");
    cv_text(x + 4, HEAD_MY, &AF_M, b, T_THEME);
}
static void draw_head(void)
{
    static int16_t metro_x = -1;                       /* the metronome's ink as drawn (-1: hidden), its beat */
    static int8_t metro_beat;
    char b[16];
    head_geo_t g;
    int32_t beat = -1;                                 /* the metronome stands still (its swing removed in 1.1.5) */
    uint32_t rec = (song.rec >> song.sel) & 1u ? 2u : song.rec != 0u;   /* 2 the selected track armed, 1 another */
    char sl[3];
    int slot = head_slot(sl);
    uint32_t sig = (uint32_t)song.playing * 3u + rec * 5u + (uint32_t)(song.octave + 8) * 11u + song.sel * 13131u +
                   (ui.msg_t ? str_hash(7u, ui.msg) : ui.layer * 7919u + (uint32_t)layer_locked() * 3u) + (uint32_t)song.g[G_BPM] * 101u + (ui.bpm_t != 0) * 31u +
                   (uint32_t)seq_counting() * 7u + (ui_prefs & PREF_BPM_LOCK) * 4099u +
                   (uint32_t)batt_shown() * 7777u + (chain.running ? (chain.row + 1u) * 104729u : 0u) +
                   (slot ? str_hash(11u, sl) : 0u) + (uint32_t)midi_lit(song.sel) * 15485863u;   /* (1.5.5) */
    int msg = ui.msg_t || ui.layer;
    int centre = !msg || ui.bpm_t || ui.layer == LAYER_GLO;   /* the BPM being changed: it stays, the message right */
    int32_t rx = HEAD_REC_X;
    if (song.g[G_BPM] != ui.roll_bpm) {
        char a[8];
        fmt_int(a, ui.roll_bpm);
        fmt_int(b, song.g[G_BPM]);
        roll_note(ROLL_BPM, a, b, ui.force);
        ui.roll_bpm = song.g[G_BPM];
    } else if (ui.force) {
        ui.roll[ROLL_BPM].from[0] = 0;
    }
    if (!centre)                                       /* (a message over the BPM: no roll there to finish; CLOCK's */
        ui.roll[ROLL_BPM].from[0] = 0;                 /* BPM knob turned while one shows) */
    fmt_int(b, song.g[G_BPM]);
    head_geo(&g, b);
    if (!ui.force && sig == ui.head_sig) {
        if (ui.roll[ROLL_BPM].from[0] && centre) {     /* rolling: the BPM's strip only */
            cv_begin((uint32_t)(g.sx1 - g.sx0), H_HEAD, T_BG);
            roll_text(ROLL_BPM, g.bx - g.sx0, HEAD_MY, b, ui.bpm_t ? T_ACCENT : T_THEME);
            cv_blit((uint32_t)g.sx0, Y_HEAD);
        }
        if (metro_x >= 0 && beat != metro_beat) {      /* a beat: the metronome's cell only (either way round) */
            int32_t cx = g.mx0 - (g.sx0 - g.mx1);
            metro_beat = (int8_t)beat;
            cv_begin((uint32_t)(g.sx0 - cx), H_HEAD, T_BG);
            head_metro(g.mx0 - cx, beat);
            cv_blit((uint32_t)cx, Y_HEAD);
        }
        return;
    }
    ui.head_sig = sig;
    metro_x = -1;
    cv_begin(240, H_HEAD, T_BG);
    cv_icon_mid(HEAD_TRK_X, H_HEAD / 2, 16, trk_icon(song.sel, 1), midi_lit(song.sel) ? T_TEXT : T_ACCENT, T_BG);   /* (1.5.5:
                                                       * a MIDI IN note into it, #208: lit) */
    if (slot && (centre || !msg)) {                    /* the slot letter (not under a message centred: its room) */
        char l[2] = {sl[0], 0};
        GFX_HOOK_ALIGN(0, 0, 0, H_HEAD, AL_V, "header text on its middle");
        rx = cv_text(HEAD_SLOT_X, HEAD_MY, &AF_M, l, sl[0] == '-' ? T_MID : T_THEME);
        if (sl[1])                                     /* edited since: the mark, up by the letter's top */
            rx = cv_text(rx, HEAD_MY, &AF_M, "*", T_MID);
        rx += 1;                                       /* (the REC mark's cell after it, its ink 3 px on) */
    }
    draw_rec_mark(rx, T_BG);
    if (centre) {
        int32_t ib[4], lx = g.bx + g.b[2];             /* lx: the right end of the BPM (and its lock) */
        uint32_t id = song.playing ? (chain.running ? ICON_X_SONG : ICON_X_PLAY) : seq_counting() ? ICON_X_PLAY : ICON_X_STOP;
        icon_ink(16, id, ib);                          /* the play state: the song's disc, play (counting in: the
                                                        * accent's, about to play), stop */
        cv_icon_mid(g.px1 - ib[2], H_HEAD / 2, 16, id, /* (right-aligned in its slot) */
                    song.playing ? T_THEME : seq_counting() ? T_ACCENT : T_MID, T_BG);
        head_metro(g.mx0, beat);
        metro_x = (int16_t)g.mx0;
        metro_beat = (int8_t)beat;
        if (!ui.roll[ROLL_BPM].from[0])
            GFX_HOOK_ALIGN(0, 0, 0, H_HEAD, AL_V, "header text on its middle");
        roll_text(ROLL_BPM, g.bx, HEAD_MY, b, ui.bpm_t ? T_ACCENT : T_THEME);
        if (ui_prefs & PREF_BPM_LOCK) {                /* BPM LOCK ON (#58): the lock right of the BPM */
            icon_ink(16, ICON_X_LOCK, ib);
            cv_icon_mid(lx + HEAD_GAP - ib[0], H_HEAD / 2, 16, ICON_X_LOCK, T_MID, T_BG);
            lx += HEAD_GAP + ib[2] - ib[0];
        }
        if (msg) {                                     /* right of the BPM, over the right slot */
            int32_t x = lx + 9 > 142 ? lx + 9 : 142;
            head_msg(x, 236 - x);
        }
    } else {
        head_msg(-1, HEAD_MSG_W);
    }
    if (!msg && (chain.running || song.octave))
        head_group();
    if (!(msg && centre))
        draw_battery(HEAD_BAT_X);
    cv_blit(0, Y_HEAD);
}
/* LINE: 1 px dividers in the BG gaps between the strips, not around them: under the header, above and
 * below the panel, and between the four columns over rows y .. y + h (the cards; the mixer's strips too) */
#define RULE_X0 CARD_X(0)
#define RULE_W (CARD_X(3) + CARD_W - CARD_X(0))
static void lcd_rule(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    lcd_fill(x, y, w, h, T_RULE);
    GFX_HOOK_RULE(x, y, w, h);
}
/* The gaps are filled around the rules, never over them (#181: a rule filled BG, then drawn again, flashed on every
 * redraw). Rows y0 .. y1 - 1 across the screen; LINE: the rule on its middle row */
static void gap_rows(uint32_t y0, uint32_t y1)
{
    uint32_t r = (y0 + y1) / 2u;
    if (!ux.style) {
        lcd_fill(0, y0, 240, y1 - y0, T_BG);
        return;
    }
    lcd_fill(0, y0, 240, r - y0, T_BG);
    lcd_fill(0, r, RULE_X0, 1, T_BG);
    lcd_rule(RULE_X0, r, RULE_W, 1);
    lcd_fill(RULE_X0 + RULE_W, r, 240u - RULE_X0 - RULE_W, 1, T_BG);
    lcd_fill(0, r + 1u, 240, y1 - r - 1u, T_BG);
}
/* the BG beside the four columns (the cards; MIXER's strips) over rows y .. y + h - 1; LINE: the dividers */
static void draw_gaps(uint32_t y, uint32_t h)
{
    uint32_t i;
    lcd_fill(0, y, (uint32_t)CARD_X(0), h, T_BG);
    for (i = 0; i < 4u; i++) {                          /* right of each column */
        uint32_t x = (uint32_t)(CARD_X(i) + CARD_W), w = i < 3u ? (uint32_t)CARD_X(i + 1u) - x : 240u - x;
        if (ux.style && i < 3u) {
            lcd_rule(x, y, 1, h);
            lcd_fill(x + 1u, y, w - 1u, h, T_BG);
        } else {
            lcd_fill(x, y, w, h, T_BG);
        }
    }
}
/* full redraw: the strips (header, cards, panel, footer) cover the rest; only the BG between them is filled */
static void draw_frame(void)
{
    uint32_t ch = card_h(), gy = graph_y(), gh = graph_h();   /* (MENU > LARGE: tall cards, a strip) */
    gap_rows(H_HEAD, Y_LABEL);
    gap_rows(Y_LABEL + ch, gy);
    gap_rows(gy + gh, Y_FOOT);
    draw_gaps(Y_LABEL, ch);
}

#ifndef CARD_HOOK
#define CARD_HOOK(v, u) ((void)0)                       /* host: a card value set in S (M too wide with its unit) */
#endif
/* MOTION on the cards (#63: values that move on their own): the selected track's motion-driven parameters
 * (motion.c motion_mask: PLAY ON and an event for the id), once per draw_columns; card_mot_next is set just
 * before a draw_column of a track parameter (card_mot_of) and taken by it; card_mot: the cards drawn with it. */
static uint32_t card_mot_mask[(P_COUNT + 31u) / 32u];
static uint8_t card_mot_next, card_mot;
static void card_mot_of(const int16_t *vp)
{
    uintptr_t id = ((uintptr_t)vp - (uintptr_t)TSEL->p) / sizeof *vp;   /* (not the track's: huge) */
    card_mot_next = (uint8_t)(id < P_COUNT && ((card_mot_mask[id / 32u] >> (id % 32u)) & 1u));
}

/* #251, MENU > LARGE: a tall card sets its value in one face over everything its knob can show (L where every value
 * fits L, else M, else S), so turning it never changes the value's size. card_span (what the knob shows: fn's text
 * of each value lo..hi) is set just before a draw_column (card_span_of / card_span_by) and taken by it; none: the
 * value's own face. The face is worked out when what the card is of changes (span_face's key), not every frame. */
typedef struct card_span {
    void (*fn)(const struct card_span *sp, int32_t v, char *val);   /* value v as the card shows it (val: 16) */
    const void *p;                                       /* fn's: a param_desc_t, a name list .. */
    int32_t lo, hi, ctx;
} card_span_t;
static card_span_t card_span;
static void span_param(const card_span_t *sp, int32_t v, char *val)
{
    const char *u;
    uint8_t named = fmt_named;                           /* (param_format sets it: the card's own, kept) */
    param_format((const param_desc_t *)sp->p, v, val, &u);
    fmt_named = named;
}
static void span_names(const card_span_t *sp, int32_t v, char *val)
{
    str_cpy(val, ((const char *const *)sp->p)[v], 16);
}
static void span_mod_dst(const card_span_t *sp, int32_t v, char *val)   /* MOD's DST: the track's (its engine's) names */
{
    str_cpy(val, mod_dst_name((const track_t *)sp->p, v), 16);
}
static void span_fop(const card_span_t *sp, int32_t v, char *val)       /* FM6's operator pages: card ctx's byte = v */
{
    const char *l, *u;
    int32_t r;
    uint32_t ic;
    (void)fop_card_at((uint32_t)sp->ctx, v, &l, val, &u, &r, &ic);
}
static void card_span_by(void (*fn)(const card_span_t *, int32_t, char *), const void *p, int32_t lo, int32_t hi, int32_t ctx)
{
    card_span.fn = fn;
    card_span.p = p;
    card_span.lo = lo;
    card_span.hi = hi;
    card_span.ctx = ctx;
}
static void card_span_of(const param_desc_t *d)          /* a parameter: its whole range */
{
    card_span_by(span_param, d, d->min, d->max, (int32_t)d->fmt);
}
/* the face of a tall card's value s (0 L, 1 M, 2 S): L where the sparse L face has its glyphs and it fits with 3 px
 * either side, M where it fits with 2 (52 px: "THUMB"), else S (cut by cv_text_fit when even S is too wide) */
static uint32_t tall_face(const char *s)
{
    return large_face_has(s) && ink_w(&AF_L, s) <= COL_W - 6 ? 0u : ink_w(&AF_M, s) <= COL_W - 4 ? 1u : 2u;
}
static uint32_t span_face(uint32_t c, const card_span_t *sp, const char *label)
{
    static uint32_t key[4], face[4] = {3u, 3u, 3u, 3u};   /* (3: none yet) */
    uint32_t k = str_hash((uint32_t)(uintptr_t)sp->fn * 31u + (uint32_t)(uintptr_t)sp->p * 7u + (uint32_t)sp->lo * 131u +
                          (uint32_t)sp->hi * 8191u + (uint32_t)sp->ctx * 524287u + song.sel + TSEL->eng_req * 4u, label);
    int32_t v;
    char t[16];
    c &= 3u;
    if (k == key[c] && face[c] <= 2u)
        return face[c];
    key[c] = k;
    face[c] = 0;
    for (v = sp->lo; v <= sp->hi && face[c] < 2u; v++) {   /* (a few hundred values at most, once) */
        uint32_t f;
        sp->fn(sp, v, t);
        if ((f = tall_face(t)) > face[c])
            face[c] = f;
    }
    return face[c];
}

/* MENU > LARGE, a tall card (ui.c LK_TALL; 57 x LG_CARD_H): which knob it is (a "K1" pill in M, the keycap's colours,
 * the accent while it turns, DIM when the knob does nothing here) and the icon at the right of it; the label in M
 * centred (S when M is too wide); the value centred in L, its figures twice the height of M (M, then S, when L is too
 * wide or the sparse L face lacks a glyph: gen_aa_font.py L_CHARS; #251: for any value the knob shows, sp: one face
 * for all of them, span_face); the unit (S) centred under it; the gauge. The value snaps (no rolling digits). MONO,
 * the knob just turned: the label inverted as on the small cards. */
#ifndef LARGE_HOOK
#define LARGE_HOOK(s, why) ((void)0)                    /* host: a tall card's value and its face (0 L, 1 M: a glyph not
                                                         * in L, 2 M: L too wide, 3 S) */
#endif
#define LG_MY 4                                         /* the K pill: rows 4..21 */
#define LG_MH 18
#define LG_LY 24                                        /* the label's line: M capitals rows 28..38 */
#define LG_VB 49                                        /* the value's band: L capitals rows 49..69 */
#define LG_UY 73                                        /* the unit's line (S capitals rows 76..84) */
#define LG_GY 92                                        /* the gauge, 3 px */
static void draw_column_tall(uint32_t c, const char *label, const char *val, const char *unit, uint16_t vc, int32_t ratio,
                             uint32_t icon, int hot, int mot, int32_t kid, const card_span_t *sp)
{
    uint16_t lc = hot ? T_ACCENT : mot ? T_THEME : T_MID;
    const aafont_t *lf = &AF_M, *vf = &AF_L;
    int32_t ly = LG_LY, vy, lw = 0, mw;
    char k[3] = {'K', (char)('1' + c), 0};
    uint32_t ic = mot ? ICON_X_MOTION : icon, isz = 16u;
    cv_begin(COL_W, LG_CARD_H, T_BG);
    cv_rrect(0, 0, COL_W, LG_CARD_H, 4, T_SURF, T_BG);
    {   /* the knob: "K1" .. "K4" on a pill */
        uint16_t fill = hot ? T_ACCENT : label[0] || val[0] ? T_KEY : T_DIM;
        mw = ink_w(&AF_M, k) + 10;
        cv_rrect(5, LG_MY, mw, LG_MH, 5, fill, T_SURF);
        GFX_HOOK_ALIGN(5, LG_MY, 5 + mw, LG_MY + LG_MH, AL_HV, "large card knob pill");
        cv_text_in(5, LG_MY + CAP_IN(M, LG_MH), mw, &AF_M, k, T_INK, fill);
    }
    if (!label[0] && !val[0]) {                         /* a knob that does nothing on this page */
        cv_blit((uint32_t)CARD_X(c), Y_LABEL);
        return;
    }
    if (FELUCCA_ICONS && ic != ICON_NONE && label[0] && (ic - ICON_TRK < NTRK || icon_cell(&isz, ic) >= 0)) {
        GFX_HOOK_ALIGN(0, LG_MY, 0, LG_MY + LG_MH, AL_V, "large card icon on its pill's line");
        cv_icon_in(COL_W - 5 - 16, LG_MY, 16, LG_MH, 16, ic, mot ? (hot ? T_ACCENT : T_THEME) : lc, T_SURF);
    }
    if (label[0]) {
        if ((lw = ink_w(lf, label)) > COL_W - 6) {      /* M too wide: S, on the same capitals' middle */
            lf = &AF_S;
            ly = LG_LY + AF_M_CAP_Y + HALF_UP(AF_M_CAP_H - AF_S_CAP_H) - AF_S_CAP_Y;
            lw = ink_w(lf, label);
        }
        if (hot && T_ACCENT == T_MID) {                 /* MONO: the label inverted, the chip 2 px round its ink */
            int32_t cy = ly + (lf == &AF_M ? AF_M_CAP_Y : AF_S_CAP_Y), chh = lf == &AF_M ? AF_M_CAP_H : AF_S_CAP_H;
            int32_t x0 = HALF_UP(COL_W - lw) - 2;
            cv_rrect(x0, cy - 3, lw + 4, chh + 6, 3, T_ACCENT, T_SURF);
            GFX_HOOK_ALIGN(x0, cy - 3, x0 + lw + 4, cy + chh + 3, AL_HV, "large card label chip (MONO hot)");
            cv_text_in(0, ly, COL_W, lf, label, T_INK, T_ACCENT);
        } else {
            GFX_HOOK_ALIGN(0, 0, COL_W, 0, AL_H, "large card label centred");
            cv_text_in(0, ly, COL_W, lf, label, lc, T_SURF);
        }
    }
    if (kid >= 0) {                                     /* "[OCT+]": the keycap, centred */
        GFX_HOOK_ALIGN(0, LG_VB, COL_W, LG_VB + AF_L_CAP_H, AL_HV, "large card keycap centred");
        cv_keycap(HALF_UP(COL_W - kc_w((uint32_t)kid)), LG_VB + HALF_UP(AF_L_CAP_H - KC_H), (uint32_t)kid,
                  vc == T_ACCENT || vc == T_DIM ? vc : T_KEY, T_INK, T_SURF);
    } else if (val[0]) {
        uint32_t f = tall_face(val), fs = sp->fn ? span_face(c, sp, label) : 0u;
        int why;
        if (fs > f)
            f = fs;                                     /* (the value's own where it needs a smaller one) */
        vf = f == 0u ? &AF_L : f == 1u ? &AF_M : &AF_S;
        why = f == 2u ? 3 : f == 1u ? (!large_face_has(val) ? 1 : 2) : 0;
        LARGE_HOOK(val, why);
        vy = vf == &AF_L ? LG_VB - AF_L_CAP_Y : vf == &AF_M ? LG_VB + HALF_UP(AF_L_CAP_H - AF_M_CAP_H) - AF_M_CAP_Y
                                                          : LG_VB + HALF_UP(AF_L_CAP_H - AF_S_CAP_H) - AF_S_CAP_Y;
        if (vf == &AF_S && ink_w(vf, val) > COL_W - 4) {   /* (a value always fits: the lint reports one cut) */
            cv_text_fit(2, vy, vf, val, vc, T_SURF, COL_W - 4);
        } else {
            GFX_HOOK_ALIGN(0, LG_VB, COL_W, LG_VB + AF_L_CAP_H, AL_HV, "large card value centred");
            cv_text_in(0, vy, COL_W, vf, val, vc, T_SURF);
        }
    }
    if (unit[0]) {
        GFX_HOOK_ALIGN(0, 0, COL_W, 0, AL_H, "large card unit centred");
        cv_text_in(0, LG_UY, COL_W, &AF_S, unit, T_MID, T_SURF);
    }
    if (ratio >= 0) {
        int32_t gw = COL_W - 10, fx = ratio * gw / 1000;
        cv_rrect(5, LG_GY, gw, 3, 1, ux.style ? T_LINE : T_BG, T_SURF);
        cv_rrect(5, LG_GY, fx < 3 ? 3 : fx, 3, 1, hot ? T_ACCENT : vc == T_DIM ? T_DIM : T_THEME, T_BG);
    }
    cv_blit((uint32_t)CARD_X(c), Y_LABEL);
}

/* one card = one knob: [icon] LABEL / value unit / gauge on a SURF card, redrawn only when it changed.
 * The value is M, or S when M is too wide (engine names, long ENUMs); the unit S after it. The gauge is
 * a 3 px rounded bar: BG track, THEME fill. The knob just turned (hot): icon, label, value and gauge in
 * the accent. ratio: 0..1000 for the gauge, -1 = no gauge. icon: ICON_* (icons.c), ICON_AUTO = by label;
 * a label too long to share the card with its icon goes without it. A parameter MOTION drives (card_mot_next):
 * the motion icon in place of its own, in the theme colour; a long label moves it left, up to the card's edge;
 * a label with no room for it at all (or FELUCCA_ICONS=0): the label in the theme colour.
 * vc: the value's colour (T_THEME, T_DIM inactive, T_ACCENT the knob just turned) */
static void draw_column(uint32_t c, const char *label, const char *val, const char *unit, uint16_t vc,
                        int32_t ratio, uint32_t icon)
{
    char key[48];
    int hot = c == ui.hot_col && ui.hot_t, named = fmt_named, mot = card_mot_next && label[0], strip, snap;
    uint32_t kind = large_kind();                       /* MENU > LARGE: tall (draw_column_tall), or the label in M */
    uint8_t sig;
    uint16_t lc = hot ? T_ACCENT : T_MID;
    int32_t x, lx = 5, uw, room = COL_W - 8;
    const aafont_t *vf = &AF_M;
    uint32_t n, kn;
    int32_t kid = kc_tag(val, &kn);
    card_span_t sp = card_span;                         /* (#251: what the knob shows, this card only) */
    card_span.fn = 0;
    fmt_named = 0;                                      /* (params.c: a name, for this card only) */
    card_mot_next = 0;                                  /* (the same: MOTION, this card only) */
    card_mot = (uint8_t)((card_mot & ~(1u << c)) | (uint32_t)mot << c);
    if (str_eq(unit, label))
        unit = "";                                      /* "BPM 124 BPM", "USB OFF USB": the label says it */
    if (icon == ICON_AUTO)
        icon = icon_for_label(label);
    str_cpy(key, label, 12);                            /* cache key: texts + colour + gauge */
    str_cpy(key + str_len(key), "|", 2);
    str_cpy(key + str_len(key), val, 14);
    str_cpy(key + str_len(key), "|", 2);
    str_cpy(key + str_len(key), unit, 8);
    n = str_len(key);
    /* every RGB565 bit: status colours can change with identical text */
    key[n] = (char)('A' + (vc & 15u));
    key[n + 1] = (char)('A' + ((vc >> 4) & 15u));
    key[n + 2] = (char)('A' + ((vc >> 8) & 15u));
    key[n + 3] = (char)('A' + (vc >> 12));
    key[n + 4] = (char)(' ' + (ratio < 0 ? 0 : 1 + ratio * (COL_W - 10) / 1000));   /* the gauge's own pixel (as
                                                        * drawn: gw; ratio / 20 missed a pixel inside a step, #63 soak) */
    key[n + 5] = (char)(icon == ICON_NONE ? '~' : '!' + icon % 90u);
    key[n + 6] = (char)('0' + hot + 2 * mot + 4 * (int)kind);
    key[n + 7] = 0;
    uw = unit[0] ? text_w(&AF_S, unit) + 3 : 0;
    if (text_w(vf, val) + uw > room) {
        vf = &AF_S;
        CARD_HOOK(val, unit);                           /* (host: the values set in S) */
    }
    sig = (uint8_t)str_hash(str_hash(song.sel + TSEL->eng_req * 4u + ux.gen * 64u, label), unit);
    snap = ui.force || sig != ui.roll[c].sig;           /* what the value is of: label, unit, track, engine, palette */
    if (kind == LK_TALL)
        ui.roll[c].from[0] = 0;                         /* (a tall card: no rolling digits) */
    strip = !snap && str_eq(key, ui.col[c]);
    if (strip && !ui.roll[c].from[0])
        return;
    if (strip) {                                        /* rolling: the value strip only */
        cv_begin(COL_W, ROLL_H, T_SURF);
        cv_oy = -ROLL_Y;
    } else {
        char ov[16];                                    /* the value drawn before (in the cache key) */
        const char *k = ui.col[c];
        uint32_t i = 0;
        while (*k && *k != '|')
            k++;
        while (*k && k[1] && k[1] != '|' && i + 1u < sizeof ov)
            ov[i++] = *++k;
        ov[i] = 0;
        ui.roll[c].sig = sig;
        if (!str_eq(ov, val))
            roll_note(c, ov, val, snap || named || vf != &AF_M || kid >= 0 || kind == LK_TALL);
        else if (snap)
            ui.roll[c].from[0] = 0;
        str_cpy(ui.col[c], key, sizeof ui.col[c]);
        if (kind == LK_TALL) {
            draw_column_tall(c, label, val, unit, vc, ratio, icon, hot, mot, kid, &sp);
            return;
        }
        cv_begin(COL_W, COL_H, T_BG);
        cv_rrect(0, 0, COL_W, COL_H, 4, T_SURF, T_BG);
    }
    if (label[0] || val[0]) {
        if (!strip && label[0]) {
            /* MENU > LARGE on a list / graph page or a layer (LK_LABEL): the label in M where it fits the card (its
             * capitals rows 5..15, the icon on them when it fits too), else in S as without LARGE */
            const aafont_t *lf = kind == LK_LABEL && 5 + text_w(&AF_M, label) <= COL_W - 2 ? &AF_M : &AF_S;
            int32_t lw = text_w(lf, label), ix = 5, ly = lf == &AF_M ? 1 : 3;
            int32_t cy = ly + (lf == &AF_M ? AF_M_CAP_Y : AF_S_CAP_Y), chh = lf == &AF_M ? AF_M_CAP_H : AF_S_CAP_H;
            uint32_t ic = mot ? ICON_X_MOTION : icon;
            if (mot && ix + ICON_CELL + ICON_GAP + lw > COL_W - 2)
                ix = COL_W - 2 - lw - ICON_GAP - ICON_CELL;   /* a long label: MOTION's icon moves left */
            if (FELUCCA_ICONS && ic != ICON_NONE && ix >= 1 && ix + ICON_CELL + ICON_GAP + lw <= COL_W - 2) {
                GFX_HOOK_ALIGN(ix, cy, ix, cy + chh, AL_V, "card icon on its label's line");
                lx = ix + cv_icon_in(ix, cy, 0, chh, ICON_CELL, ic,   /* its ink on the label's line */
                                     mot ? (hot ? T_ACCENT : T_THEME) : lc, T_SURF) + ICON_GAP;
            }
            else if (mot)                               /* the label from x 19 (5 + 12 + 2) */
                lc = hot ? T_ACCENT : T_THEME;          /* no room for MOTION's icon: the label says it */
            if (hot && T_ACCENT == T_MID) {             /* MONO: no colour tells the hot knob: its label inverted, */
                int32_t b[4], w;                        /* the chip 2 px round its ink (M: 3 above, 2 below) */
                text_ink(lf, label, b);
                w = b[2] - b[0] + 4;
                if (w > COL_W + 1 - lx - b[0]) w = COL_W + 1 - lx - b[0];
                cv_rrect(lx + b[0] - 2, cy - 3, w, lf == &AF_M ? chh + 5 : 15, 3, T_ACCENT, T_SURF);
                GFX_HOOK_ALIGN(lx + b[0] - 2, cy - 3, lx + b[0] - 2 + w, lf == &AF_M ? cy + chh + 2 : 18, AL_HV,
                               "card label chip (MONO hot)");
                cv_text_fit(lx, ly, lf, label, T_INK, T_ACCENT, COL_W - 2 - lx);
            } else
                cv_text_fit(lx, ly, lf, label, lc, T_SURF, COL_W - 2 - lx);
        }
        if (kid >= 0)                                   /* "[OCT+]": the keycap (accent: it would act; DIM: it would not) */
            x = cv_keycap(5, 20, (uint32_t)kid, vc == T_ACCENT || vc == T_DIM ? vc : T_KEY, T_INK, T_SURF);
        else if (vf == &AF_M) {
            if (!ui.roll[c].from[0] && val[0])
                GFX_HOOK_ALIGN(0, ROLL_Y, COL_W, ROLL_Y + ROLL_H, AL_V, "card value in its roll window");
            x = roll_text(c, 5, 17, val, vc);
        } else
            x = cv_text_fit(5, 20, vf, val, vc, T_SURF, room - uw);
        if (unit[0]) {
            GFX_HOOK_ALIGN(0, 0, 0, vf == &AF_M ? 17 + AF_M.asc : 20 + AF_S.asc, AL_B, "card unit on its value's baseline");
            cv_text_on(x + 3, 20, &AF_S, unit, T_MID, T_SURF);     /* on the value's baseline (S) */
        }
        if (!strip && ratio >= 0) {
            int32_t gw = COL_W - 10, fx = ratio * gw / 1000;
            cv_rrect(5, 38, gw, 3, 1, ux.style ? T_LINE : T_BG, T_SURF);   /* (LINE: no card to cut it from) */
            cv_rrect(5, 38, fx < 3 ? 3 : fx, 3, 1, hot ? T_ACCENT : vc == T_DIM ? T_DIM : T_THEME, T_BG);
        }
    }
    cv_oy = 0;
    cv_blit((uint32_t)CARD_X(c), Y_LABEL + (strip ? ROLL_Y : 0));
}

/* an action's column (act_cols): picked, the OCT+ keycap (accent while it would do something); else "--" */
static void draw_act_column(uint32_t c, const char *label, uint16_t vc, uint32_t icon)   /* icon: ICON_AUTO = by label */
{
    int picked = act_col() == c + 1u;
    draw_column(c, label, picked ? "[OCT+]" : "--", "", picked ? (act_ready() ? T_ACCENT : T_DIM) : vc, -1, icon);
}

/* action pages: the footer's first row says what OCT+ and OCT- do ("OCT+ LOAD   OCT- BACK") */
static void foot_hint(char *a, char *b)
{
    uint32_t c = act_col();
    str_cpy(a, "OCT+ ", 8);
    str_cpy(a + 5, c ? act_name(c - 1u) : "--", 8);
    str_cpy(b, ui.act && cur_page()->graph != GR_PATS ? "OCT- CANCEL" : "OCT- BACK", 16);
}

/* SAVE > USER / PROJECT: EDIT renames the selected slot (ui_name.c); SEQ > AUTOMATION: EDIT deletes the row's
 * record (ui_events.c); 0 = not such a page, 1 an empty slot (PLAY, QUANTIZE, + ADD), 2 used */
static uint32_t foot_rename(void)
{
    uint32_t g = ui.home ? GR_NONE : cur_page()->graph;
    if (g == GR_EVENTS) {
        uint16_t rw[EV_ROWS];
        uint32_t k = ev_cur(rw, 0) >> 8;
        return k == EVK_TOP || k == EVK_QNT || k == EVK_ADD ? 1u : 2u;
    }
    if (g == GR_USER)
        return 1u + (uint32_t)up_used(ui.uslot);
    if (g == GR_SLOTS)
        return 1u + (uint32_t)graph_project_used((uint32_t)song.g[G_SLOT] - 1u);
    return 0;
}

/* the sound's name on the track: a user preset or the engine's preset (b holds 16). FM6 (#309): on a bank slot
 * (B1..B32) the name of the bank voice it plays; on OWN the patch's own name when it is not the name of the factory
 * patch of the track's preset (an edited factory patch keeps the preset's name) */
static void sound_name(const track_t *t, char *b)
{
    const engine_t *e = ENGINES[t->eng_req % NENGINES];
    b[0] = 0;
    if (user_of(t) < UP_SLOTS) {
        up_name(user_of(t), b);
        return;
    }
    if (t->eng_req == ENGI_FM6) {
        uint32_t tr = (uint32_t)(t - trk) % NTRK, k;
        int32_t s = fm6_slot[tr];
        const uint8_t *nm = fm6_patch[tr] + FP_NAME;
        if (fm6_bank_slot(s) >= 0 ||
            (s == (int32_t)FM6_OWN && memcmp(nm, FM6_FACTORY[t->preset % FM6_NFACTORY] + 118, 10))) {
            for (k = 0; k < 10u; k++)                    /* upper case, as a user preset's (up_name) */
                b[k] = (char)(nm[k] >= 'a' && nm[k] <= 'z' ? nm[k] - 32u : nm[k]);
            for (b[10] = 0; k && b[k - 1] == ' '; k--)
                b[k - 1] = 0;
            if (b[0])
                return;
        }
    }
    if (e->npresets)
        str_cpy(b, e->presets[t->preset % e->npresets].name, 16);
}

static void draw_foot(void)
{
    char s[48], pn[16], ti[20], ln[24];
    const track_t *t = TSEL;
    uint32_t sig;
    const page_t *pg = cur_page();
    const engine_t *e = ENGINES[TSEL->eng_req % NENGINES];
    const char *ename = e->name, *help;
    int32_t x;
    sound_name(t, pn);
    if (ui.home)
        str_cpy(ti, "HOME", sizeof ti);
    else                                               /* page title + number in its family: "ENV DEST 2/2" */
        page_title(ti);
    if (!ui.home && pg->graph == GR_ROLL && !drum_track(t) && ((song.rec >> song.sel) & 1u)) {
        if ((step_record_mask >> song.sel) & 1u) str_cpy(ti, "STEP REC", sizeof ti);
        else if (song.playing) str_cpy(ti, "LIVE REC", sizeof ti);
    }
    str_cpy(s, ename, sizeof s);
    s[str_len(s) + 1u] = 0;
    s[str_len(s)] = (char)('1' + song.sel);
    str_cpy(s + str_len(s), pn, 16);
    str_cpy(s + str_len(s), ti, sizeof ti);
    {   /* step markers: the playhead only when it is in the shown bank, the cursor only in SEQ */
        uint32_t ph = song.playing && t->seq_idx / 16u == ui.bank ? t->seq_idx : 0xFFu;
        sig = str_hash(0x9E3779B9u, s) + ph * 97u + (song.seq_mode ? ui.cursor : 0xFFu) * 3001u + steps_hash(t) +
              (ui.home ? 0u : page_icon(pg)) * 7121u +
              ui.bank * 7u + (uint32_t)t->p[P_SLEN] * 13u;
    }
    if (act_cols()) {                                  /* the hint, and whether OCT+ would act */
        char ha[16], hb[16];
        foot_hint(ha, hb);
        sig += str_hash(str_hash(act_ready() ? 7u : 3u, ha), hb) + foot_rename() * 7717u;
    }
    if (grid_on())
        sig += 0x51EDu + (uint32_t)black_held(GK_ACC) * 977u;
    help = ui.help_t && !ui.ml.on ? help_page() : 0;   /* 1.5, HELP ON: the page's hint for ~2 s after it was entered
                                                       * (not while MIDI LEARN shows its line) */
    if (help)
        sig = str_hash(sig + 0x4E1Bu, help);
    if (ui.ml.on && !act_cols()) {                        /* MIDI LEARN (midi_learn.c): what is picked, its CC */
        ml_line(ln);
        sig += str_hash(0x1EA2u, ln);
    }
    if (!ui.force && sig == ui.foot_sig)
        return;
    ui.foot_sig = sig;
    cv_begin(240, H_FOOT, T_BG);
    if (help) {                                       /* row 1: the hint in place of the steps or the OCT+ / OCT- hint */
        help_row(help, 2);
    } else if (act_cols()) {                          /* row 1: the OCT+ / OCT- hint in place of the steps */
        char ha[16], hb[16];
        khint_t kh[3];
        uint32_t rn = foot_rename();
        foot_hint(ha, hb);                            /* "OCT+ LOAD", "OCT- BACK": keycaps and their words */
        kh[0] = (khint_t){KC_OCTUP, ha + 5};
        kh[1] = (khint_t){KC_OCTDN, hb + 5};
        if (rn) {                                     /* USER / PROJECT: "EDIT NAME" between them */
            kh[2] = kh[1];
            kh[1] = (khint_t){KC_EDIT, cur_page()->graph == GR_EVENTS ? "DELETE" : "NAME"};
            cv_key_row(8, 232, 2, kh, 3, (act_ready() ? 1u : 0u) | (rn == 2u ? 2u : 0u) | 4u, T_BG);
        } else {
            cv_key_row(8, 232, 2, kh, 2, act_ready() ? 3u : 2u, T_BG);
        }
    } else if (ui.ml.on) {                               /* row 1: MIDI LEARN's line, OCT+ DONE at the right */
        khint_t kh = {KC_OCTUP, "DONE"};
        int32_t kw = kh_w(KC_OCTUP, "DONE");
        cv_free_text(8, 2, &AF_S, ln, T_ACCENT, T_BG, 232 - kw - 8 - 8);
        cv_key_row(232 - kw, 232, 2, &kh, 1, 1u, T_BG);
    } else if (grid_on() && !detail_on()) {          /* row 1: the page, and what the keys do (DETAIL: the steps) */
        char b[16];
        uint32_t len = (uint32_t)t->p[P_SLEN];
        str_cpy(b, "PAGE ", sizeof b);
        fmt_int(b + 5, (int32_t)ui.bank + 1);
        str_cpy(b + str_len(b), "/", 4);
        fmt_int(b + str_len(b), (int32_t)((len + 15u) / 16u));
        cv_text(8, 2, &AF_S, b, T_THEME);
        if (black_held(GK_ACC))
            cv_text_r(232, 2, &AF_S, "ACCENT", T_ACCENT, T_BG);
        else
            cv_key_hint(232 - kh_w(KC_KEYS, "STEPS"), 2, KC_KEYS, "STEPS", 1, T_BG);   /* the keys are the steps */
    } else {
        uint32_t i;
        if ((ui.bank + 1u) * 16u <= (uint32_t)t->p[P_SLEN])
            GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_CELLS | AL_N(16), "footer step bars centred");
        for (i = 0; i < 16u; i++) {                   /* row 1: the cursor's bank, 16 bars in 4 groups */
            uint32_t si = ui.bank * 16u + i;
            int32_t sx = bar_x(i);                    /* (centred: x 12 .. 228) */
            const step_t *st = &seq_steps(t)[si];
            if (si >= (uint32_t)t->p[P_SLEN])
                continue;
            if (step_on(st))                          /* a note: a bar (accented: the accent) */
                cv_rrect(sx, 1, 9, 11, 2, (st->flags & SF_ACCENT) ? T_ACCENT : T_THEME, T_BG);
            else                                      /* empty: a stub (a tie: brighter) */
                cv_rrect(sx, 9, 9, 3, 1, st->time == ST_TIE ? T_MID : T_RAISE, T_BG);
            if (song.seq_mode && si == ui.cursor)
                cv_rect(sx, 14, 9, 2, T_ACCENT);        /* the step edited */
            else if (song.playing && si == t->seq_idx)
                cv_rect(sx, 14, 9, 2, T_TEXT);          /* the step sounding */
        }
    }
    {   /* row 2: engine icon + name, sound, page title at the right with its icon before it (MIXER, PHRASES, SONG,
         * AUTOMATION); icons: their ink on the names' capitals */
        uint32_t pi = ui.home ? ICON_NONE : page_icon(pg), ei = FELUCCA_ICONS ? engine_icon(ename) : ICON_NONE;
        int32_t r = 232, tx, ex, need = text_w(&AF_S, pn), ew = text_w(&AF_S, ename);
        ex = 8 + (FELUCCA_ICONS ? 12 + 5 : 0) + (ew < 80 ? ew : 80);   /* (where the engine's name ends) */
        tx = r - text_w(&AF_S, ti) - (pi != ICON_NONE ? 16 : 0);
        if (!ui.home && pg->graph == GR_EVENTS && tx - 12 - (ex + 10) < need) {
            str_cpy(ti + 4, ti + 10, sizeof ti - 4);    /* #93: "AUTOMATION 6/6" -> "AUTO 6/6" where the sound's name */
            tx = r - text_w(&AF_S, ti) - (pi != ICON_NONE ? 16 : 0);   /* would be cut (MENU > LARGE) */
        }
        x = 8;
        if (FELUCCA_ICONS) {
            if (ei != ICON_NONE)
                GFX_HOOK_ALIGN(0, 19 + AF_S_CAP_Y, 0, 19 + AF_S_CAP_Y + AF_S_CAP_H, AL_V,
                               "footer icons on the names' line");
            x += cv_icon_in(x, 19 + AF_S_CAP_Y, 0, AF_S_CAP_H, 12, ei, T_MID, T_BG) + 5;
        }
        x = cv_text_fit(x, 19, &AF_S, ename, T_THEME, T_BG, 80);
        cv_free_text(x + 10, 19, &AF_S, pn, T_TEXT, T_BG, tx - 12 - (x + 10));
        if (pi != ICON_NONE) {
            GFX_HOOK_ALIGN(0, 19 + AF_S_CAP_Y, 0, 19 + AF_S_CAP_Y + AF_S_CAP_H, AL_V,
                           "footer icons on the names' line");
            cv_icon_in(tx, 19 + AF_S_CAP_Y, 0, AF_S_CAP_H, 12, pi, T_MID, T_BG);
        }
        cv_text_r(r, 19, &AF_S, ti, T_MID, T_BG);
    }
    cv_blit(0, Y_FOOT);
}
/* the EDIT layer's cards (ui_layer.c): ENG (the engine), No. (its sounds: KNOB 2's list), FAV, an empty card */
static void engine_columns(void)
{
    uint32_t total, cur = eng_list_pos(&total), e = TSEL->eng_req % NENGINES;
    char val[8], u[8];
    fmt_int(val, (int32_t)cur + 1);
    str_cpy(u, "/", 8);
    fmt_int(u + 1, (int32_t)total);
    draw_column(0, "ENG", ENGINES[e]->name, "", VAL(0u), (int32_t)eng_rank(e) * 1000 / (NENG_SHOWN > 1 ? NENG_SHOWN - 1 : 1),
                engine_icon(ENGINES[e]->name));
    draw_column(1, "No.", val, u, VAL(1u), total > 1u ? (int32_t)(cur * 1000u / (total - 1u)) : 0, ICON_NONE);
    draw_column(2, "FAV", preset_favorite() ? "ON" : "OFF", "", VAL(2u), -1, ICON_X_STAR);
    draw_column(3, "", "", "", T_THEME, -1, ICON_NONE);
}
static void draw_columns(void)
{
    uint32_t c;
    char val[12];
    const char *unit;
    (void)motion_mask(song.sel, card_mot_mask);       /* (PLAY OFF: no scan) */
    if (ui.home) {
        for (c = 0; c < 4u; c++) {
            int16_t *vp;
            const param_desc_t *d = home_param(c, &vp);
            param_format(d, *vp, val, &unit);
            card_mot_of(vp);
            card_span_of(d);
            if (home_levels())                         /* 1.5: T1..T4 LEVEL, the track's cushion, muted: DIM */
                draw_column(c, "LEVEL", val, unit, trk[c].p[P_MUTE] ? T_DIM : VAL(c), RATIO(d, *vp), trk_icon(c, 1));
            else
                draw_column(c, d->label, val, unit, VAL(c), RATIO(d, enum_rank(d, *vp)), param_icon(d, *vp));
        }
        return;
    }
    if (cur_page()->graph == GR_SONG) {             /* SECTION, TRACK, its PAT (A..D, -), REPS (the section's) */
        uint32_t row = ui.song_row < CHAIN_ROWS ? ui.song_row : CHAIN_ROWS - 1u, k = ui.song_trk % NTRK, sl;
        int used = row < chain_config.count;
        fmt_int(val, (int32_t)row + 1);
        draw_column(0, "SEC", val, "", VAL(0u), -1, ICON_X_SONG);
        val[0] = 'T';
        val[1] = (char)('1' + k);
        val[2] = 0;
        draw_column(1, "TRACK", val, "", VAL(1u), -1, trk_icon(k, 1));
        sl = used ? chain_config.row[row].slot[k] : CHAIN_SILENT;
        if (used) { val[0] = sl < 4u ? (char)('A' + sl) : '-'; val[1] = 0; }
        else str_cpy(val, "--", sizeof val);
        draw_column(2, "PAT", val, "", used ? VAL(2u) : T_DIM, -1, ICON_X_PATTERN);
        if (used) fmt_int(val, chain_config.row[row].repeat);
        else str_cpy(val, "--", sizeof val);
        draw_column(3, "REPS", val, "", used ? VAL(3u) : T_DIM, -1, ICON_AUTO);
        return;
    }
    if (cur_page()->graph == GR_EVENTS) {              /* AUTOMATION (ui_events.c): ROW STEP PARAM VALUE */
        const track_t *t = TSEL;
        uint16_t rw[EV_ROWS];
        uint32_t n, c = ev_cur(rw, &n), r = ev_row(n), k = c >> 8, step, id;
        int16_t v;
        char nm[12];
        const param_desc_t *d;
        if (k == EVK_TOP) {                            /* PLAY: the counts, PLAY ON / OFF (OCT+: CLEAR) */
            draw_column(0, "ROW", "ALL", "", VAL(0u), -1, ICON_AUTO);
            fmt_int(val, (int32_t)(motion_count(t) - motion_lock_count(t)));
            draw_column(1, "EVENT", val, "", T_MID, -1, ICON_NONE);
            fmt_int(val, (int32_t)motion_lock_count(t));   /* parameter locks (SEQ > STEP: a step held, a knob) */
            draw_column(2, "LOCK", val, "", T_MID, -1, ICON_NONE);
            draw_column(3, "PLAY", motion_enabled(t) ? "ON" : "OFF", "", VAL(3u), -1, motion_icon());
            return;
        }
        if (k == EVK_QNT) {                            /* QUANTIZE (1.2): the steps with a NUDGE, QNTZ ON / OFF */
            draw_column(0, "ROW", "ALL", "", VAL(0u), -1, ICON_AUTO);
            fmt_int(val, (int32_t)ev_nudged(t));
            draw_column(1, "NUDGED", val, "", T_MID, -1, ICON_NONE);
            draw_column(2, "", "", "", T_THEME, -1, ICON_NONE);
            draw_column(3, "QNTZ", t->p[P_SQNT] ? "ON" : "OFF", "", VAL(3u), -1, ICON_QUANTIZE);
            return;
        }
        if (k == EVK_ADD) {
            ev_fix();
            str_cpy(val, "ADD", sizeof val);
        } else {                                       /* "3/7": the rows between QUANTIZE and + ADD */
            fmt_int(val, (int32_t)r - 1);
            str_cpy(val + str_len(val), "/", 4);
            fmt_int(val + str_len(val), (int32_t)n - 3);
        }
        step = ev_step_of(c);
        id = k == EVK_REC ? MOTION_ID(&motion.event[c & 0xFFu]) : k == EVK_ADD ? ui.ev_id :
             k == EVK_CHANCE ? EV_CHANCE : k == EVK_RATCH ? EV_RATCH : k == EVK_VEL ? EV_VEL : EV_NUDGE;
        draw_column(0, "ROW", val, "", VAL(0u), -1, ICON_AUTO);
        fmt_int(val, (int32_t)step + 1);
        draw_column(1, "STEP", val, "", k != EVK_ADD || step < (uint32_t)t->p[P_SLEN] ? VAL(1u) : T_DIM, -1, ICON_AUTO);
        if (!ev_id_ok(t, id)) {
            draw_column(2, "PARAM", "--", "", T_DIM, -1, ICON_AUTO);
            draw_column(3, "VALUE", "--", "", T_DIM, -1, ICON_AUTO);
            return;
        }
        ev_name(t, id, nm);
        draw_column(2, "PARAM", nm, "", k == EVK_REC || k == EVK_ADD ? VAL(2u) : T_MID, -1, ICON_AUTO);
        if (id == EV_NUDGE) {                          /* a step's NUDGE (1.2): "+3 /16", DIM where it does not play */
            const step_t *cs = &t->step[step % NSTEP];
            int32_t sv = k == EVK_ADD ? ev_sadd(EVK_NUDGE) : step_nudge(cs);
            ev_nudge_fmt(val, sv);
            draw_column(3, "VALUE", val, "/16", k != EVK_ADD && ev_nudge_plays(t, cs) ? VAL(3u) : T_DIM, (sv + 8) * 66,
                        ICON_AUTO);
            return;
        }
        if (id == EV_VEL) {                            /* a step's VEL (1.5): 1..127, DIM where it does not play; */
            const step_t *cs = &t->step[step % NSTEP];  /* + ADD: the rows shown or not */
            int32_t sv = ev_sval(cs, EVK_VEL);
            if (k == EVK_ADD) {
                draw_column(3, "ROWS", ui.ev_vel ? "SHOWN" : "HIDDEN", "", T_DIM, -1, ICON_AUTO);
                return;
            }
            fmt_int(val, sv);
            draw_column(3, "VALUE", val, "", ev_vel_plays(cs) ? VAL(3u) : T_DIM, sv * 1000 / 127, ICON_LEVEL);
            return;
        }
        if (id == EV_CHANCE || id == EV_RATCH) {       /* a step's CHANCE (the die) / RATCH; + ADD: what it adds */
            const step_t *cs = &t->step[step % NSTEP];
            uint32_t sk = ev_skind(id), sv = (uint32_t)(k == EVK_ADD ? ev_sadd(sk) : ev_sval(cs, sk));
            int plays = sk == EVK_CHANCE || (cs->time == ST_NOTE && (cs->n || cs->hit));   /* (RATCH does nothing on a
                                                                                            * REST, a TIE, empty: DIM) */
            const char *u = "";
            if (sk == EVK_CHANCE) {                    /* (1.5.5: a condition, "1:4") */
                u = ev_chance_fmt(val, (int32_t)sv);
            } else {
                val[0] = 'x';                          /* x1 .. x4 */
                val[1] = (char)('0' + sv);
                val[2] = 0;
            }
            draw_column(3, sk == EVK_CHANCE && sv > 100u ? "COND" : "VALUE", val, u, k != EVK_ADD && plays ? VAL(3u) : T_DIM,
                        sk == EVK_CHANCE ? (sv > 100u ? (int32_t)(sv - 100u) * 1000 / (int32_t)NCOND : (int32_t)sv * 10) :
                        ((int32_t)sv - 1) * 333, sk == EVK_CHANCE ? ICON_PROB : ICON_X_REPEAT);
            return;
        }
        v = k == EVK_REC ? motion.event[c & 0xFFu].value : motion_base_value(t, id);
        d = track_desc(t, id);
        param_format(d, v, val, &unit);
        draw_column(3, k == EVK_ADD ? "VALUE" : (motion.event[c & 0xFFu].param & MOTION_LOCK) ? "LOCK" : "AUTO", val, unit,
                    k != EVK_ADD ? VAL(3u) : T_DIM, RATIO(d, enum_rank(d, v)), param_icon(d, v));
        return;
    }
    if (cur_page()->graph == GR_TOOLS) {
        static const char *const labels[] = {"PAT", "SOUND", "SEC", "SONG"};
        static const uint8_t icons[] = {ICON_AUTO, ICON_AUTO, ICON_X_SONG, ICON_X_SONG};   /* ROW, SONG: the song's */
        for (c = 0; c < 4u; c++)                       /* (1.5.5: KNOB 2 on past INIT, CLEAN) */
            draw_act_column(c, c == 1u && ui.tl_clean && act_col() == 2u ? "CLEAN" : labels[c], VAL(c), icons[c]);
        return;
    }
    if (cur_page()->scope == SC_TRK) {                 /* LEVEL PAN REV MUTE of the selected track */
        const track_t *t = TSEL;
        uint32_t lvl = trk_level(song.sel);
        param_format(&TP[P_LEVEL], (int32_t)lvl, val, &unit);   /* (0: OFF) */
        card_mot_of(&TSEL->p[P_LEVEL]);
        card_span_of(&TP[P_LEVEL]);
        draw_column(0, "LEVEL", val, unit, lvl && !t->p[P_MUTE] ? VAL(0u) : T_DIM, (int32_t)lvl * 1000 / 127, ICON_AUTO);
        param_format(&TP[P_PAN], t->p[P_PAN], val, &unit);
        card_mot_of(&TSEL->p[P_PAN]);
        card_span_of(&TP[P_PAN]);
        draw_column(1, "PAN", val, unit, VAL(1u), RATIO(&TP[P_PAN], t->p[P_PAN]), param_icon(&TP[P_PAN], t->p[P_PAN]));
        param_format(&TP[P_REV], t->p[P_REV], val, &unit);
        card_mot_of(&TSEL->p[P_REV]);
        card_span_of(&TP[P_REV]);
        draw_column(2, "REV", val, unit, VAL(2u), RATIO(&TP[P_REV], t->p[P_REV]), ICON_AUTO);
        draw_column(3, "MUTE", t->p[P_MUTE] ? "ON" : "OFF", "", t->p[P_MUTE] ? T_ACCENT : VAL(3u), -1, ICON_AUTO);
        return;
    }
    if (cur_page()->graph == GR_BROWSE) {
        uint32_t total, cur = preset_pos(&total);
        char u[8];
        if (cur < total) fmt_int(val, (int32_t)cur + 1);
        else str_cpy(val, "--", 8);
        str_cpy(u, "/", 8);
        fmt_int(u + 1, (int32_t)total);
        draw_column(0, "No.", val, u, VAL(0u), -1, ICON_NONE);
        draw_column(1, "ENG", ENGINES[TSEL->eng_req]->name, "", VAL(1u), -1, engine_icon(ENGINES[TSEL->eng_req]->name));
        draw_column(2, "FAV", preset_favorite() ? "ON" : "OFF", "", VAL(2u), -1, ICON_X_STAR);
        draw_column(3, "LIST", list_name(list_mode()), "", VAL(3u), -1, ICON_X_FOLDER);
        return;
    }
    if (cur_page()->graph == GR_PATS) {                  /* PAT, then LOAD (a GO button) */
        uint32_t n = pat_count(), k = pat_pick();
        char tag[4], nm[13];
        pat_label(k, tag, nm);
        draw_column(0, "PAT", tag, "", VAL(0u), (int32_t)k * 1000 / (int32_t)(n > 1u ? n - 1u : 1u), ICON_X_PATTERN);
        draw_act_column(1, "LOAD", T_THEME, ICON_AUTO);
        draw_column(2, "", "", "", T_THEME, -1, ICON_AUTO);
        draw_column(3, "", "", "", T_THEME, -1, ICON_AUTO);
        return;
    }
    if (cur_page()->graph == GR_USER) {                  /* SLOT, then three GO buttons */
        int used = up_used(ui.uslot);
        up_slot_label(val, ui.uslot);
        draw_column(0, "SLOT", val, "", VAL(0u), (int32_t)ui.uslot * 1000 / (int32_t)(UP_SLOTS - 1u), ICON_AUTO);
        draw_act_column(1, "LOAD", used ? T_THEME : T_DIM, ICON_AUTO);
        draw_act_column(2, "ERASE", used ? T_THEME : T_DIM, ICON_AUTO);
        draw_act_column(3, "SAVE", T_THEME, ICON_AUTO);
        return;
    }
#if FELUCCA_SLICE
    if (cur_page()->graph == GR_SLICES) {                /* SLICE POS, then SPLIT JOIN (ui_slice.c) */
        uint32_t n = slice_count(), j = slice_sel(), src, div, ok = slice_src(&src, &div) && src;
        char u[8];
        if (j < n) {
            fmt_int(val, (int32_t)j + 1);
            str_cpy(u, "/", 8);
            fmt_int(u + 1, (int32_t)n);
        } else {
            str_cpy(val, n ? "END" : "--", sizeof val);
            u[0] = 0;
        }
        draw_column(0, "SLICE", val, u, VAL(0u), -1, ICON_SLICE);
        slice_time(val, slice_mark(j));
        draw_column(1, "POS", val, "S", ok ? VAL(1u) : T_DIM, -1, ICON_AUTO);
        draw_act_column(2, "SPLIT", ok ? T_THEME : T_DIM, ICON_AUTO);
        draw_act_column(3, "JOIN", ok ? T_THEME : T_DIM, ICON_AUTO);
        return;
    }
#endif
    if (fop_page(cur_page()->graph)) {                   /* FM6: OP, then three of its bytes (ui_fm6op.c) */
        for (c = 0; c < 4u; c++) {
            const char *lb, *u;
            int32_t r;
            uint32_t ic;
            int on;
            if (!fop_ok()) {                             /* (the engine changed before ui_draw left the page) */
                draw_column(c, "", "", "", T_THEME, -1, ICON_NONE);
                continue;
            }
            on = fop_card(c, &lb, val, &u, &r, &ic);
            if (fop_field(c) != FO_OP && fop_field(c) != FO_STG)   /* (OP, STAGE: 1..6, 1..4) */
                card_span_by(span_fop, 0, 0, (int32_t)fm6_max(fop_byte(fop_field(c))), (int32_t)c);
            draw_column(c, lb, val, u, on ? VAL(c) : T_DIM, r, ic);
        }
        return;
    }
    if (cur_page()->graph == GR_MOD) {                   /* SLOT, then that slot's SRC DST AMT */
        const track_t *t = TSEL;
        uint32_t id = P_M1SRC + 3u * mod_ui_slot;
        int32_t s = t->p[id], d = t->p[id + 1u], a = t->p[id + 2u];
        fmt_int(val, (int32_t)mod_ui_slot + 1);
        draw_column(0, "SLOT", val, "/4", VAL(0u), (int32_t)mod_ui_slot * 1000 / 3, mod_src_icon(MS_OFF));   /* (the mod icon) */
        card_span_by(span_names, N_MSRC, 0, MS_N - 1, 0);
        draw_column(1, "SRC", N_MSRC[clamp(s, 0, MS_N - 1)], "", s ? VAL(1u) : T_DIM, -1, mod_src_icon(s));
        card_span_by(span_mod_dst, t, 0, MD_N - 1, 0);
        draw_column(2, "DST", mod_dst_name(t, d), "", d ? VAL(2u) : T_DIM, -1, mod_dst_icon(t, d));
        param_format(&TP[id + 2u], a, val, &unit);
        card_span_of(&TP[id + 2u]);
        draw_column(3, "AMT", val, unit, a ? VAL(3u) : T_DIM, RATIO(&TP[id + 2u], a), mod_src_icon(MS_OFF));
        return;
    }
    if (detail_on()) {                                  /* DETAIL (1.5.1, #199): the cursor step's CHANCE RATCH NUDGE VEL;
                                                         * DIM where they do not play (ui_input.c sd_turn) */
        static const char *const SD_LABEL[4] = {"CHANCE", "RATCH", "NUDGE", "VEL"};
        const step_t *st = &seq_steps(TSEL)[ui.cursor];
        for (c = 0; c < 4u; c++) {
            uint32_t k = SD_KIND[c];
            int32_t v = ev_sval(st, k), r;
            int on = sd_takes(st, k);
            const char *u = "";
            if (k == EVK_CHANCE) {                     /* (1.5.5: a condition, "1:4" "FILL", its card COND) */
                u = ev_chance_fmt(val, v);
                r = v > 100 ? (v - 100) * 1000 / (int32_t)NCOND : v * 10;
            } else if (k == EVK_RATCH) {
                val[0] = 'x';
                fmt_int(val + 1, v);
                r = (v - 1) * 1000 / 3;
            } else if (k == EVK_NUDGE) {
                ev_nudge_fmt(val, v);
                u = v ? "/16" : "";
                r = (v + 8) * 1000 / 15;
                on &= ev_nudge_plays(TSEL, st);
            } else {
                fmt_int(val, v);
                u = st->flags & SF_ACCENT ? "ACC" : "";
                r = v * 1000 / 127;
                on &= !(st->flags & SF_ACCENT);
            }
            draw_column(c, k == EVK_CHANCE && v > 100 ? "COND" : SD_LABEL[c], val, u, on ? VAL(c) : T_DIM, r, ICON_AUTO);
        }
        return;
    }
    if (cur_page()->graph == GR_ROLL && lock_held()) {   /* a step held: what KNOB 1..4 lock (ui_input.c lock_turn) */
        uint64_t held = lock_held();
        uint32_t st = 0;
        while (!((held >> st) & 1u))
            st++;                                       /* (the first step held: its values) */
        for (c = 0; c < 4u; c++) {
            uint32_t id = lock_id(c);
            const param_desc_t *d;
            int16_t v;
            int on;
            if (id == 0xFFu) {
                draw_column(c, "", "", "", T_THEME, -1, ICON_AUTO);
                continue;
            }
            d = track_desc(TSEL, id);
            on = motion_lock_get(TSEL, st, id, &v);
            if (!on)
                v = motion_base_value(TSEL, id);      /* not locked: the sound's own, DIM */
            param_format(d, v, val, &unit);
            draw_column(c, d->label, val, unit, on ? VAL(c) : T_DIM, RATIO(d, enum_rank(d, v)), param_icon(d, v));
        }
        return;
    }
    if (cur_page()->scope == SC_STEP && drum_track(TSEL)) {   /* the grid: STEP LANE HIT ACC */
        const step_t *st = &seq_steps(TSEL)[ui.cursor];
        uint32_t b = 1u << ui.lane, on = (step_lanes(st) & b) != 0u, ac = (step_accents(st) & b) != 0u;
        char sn[8], sl[8];
        fmt_int(sn, (int32_t)ui.cursor + 1);
        str_cpy(sl, "/", 8);
        fmt_int(sl + 1, TSEL->p[P_SLEN]);
        draw_column(0, "STEP", sn, sl, VAL(0u), -1, ICON_AUTO);
        draw_column(1, "LANE", drum_lane_name(TSEL, ui.lane), "", VAL(1u), -1, ICON_AUTO);
        draw_column(2, "HIT", on ? "ON" : "--", "", on ? VAL(2u) : T_DIM, -1, ICON_AUTO);
        draw_column(3, "ACC", ac ? "ON" : "--", "", ac ? VAL(3u) : T_DIM, -1, ICON_AUTO);
        return;
    }
    if (cur_page()->scope == SC_STEP) {
        static const char *const TIME_N[3] = {"NOTE", "TIE", "REST"};
        const step_t *st = &seq_steps(TSEL)[ui.cursor];
        char u[8];
        uint32_t cnt = st->n, first = st->note[0], l;
        for (l = NLANE; l-- > 0;)                         /* (lane hits count as their notes) */
            if ((st->hit >> l) & 1u) {
                cnt++;
                if (!st->n)
                    first = DRUM_LANE_NOTE[l];
            }
        if (cnt) {
            note_name(val, first);
            u[0] = 0;
            if (cnt > 1) {
                str_cpy(u, "+", 8);
                fmt_int(u + 1, (int32_t)cnt - 1);
            }
        } else {
            str_cpy(val, "--", 12);
            u[0] = 0;
        }
        {
            static const char *const FLAG_N[4] = {"-", "ACC", "SLD", "A+S"};
            char sn[8], sl[8];
            fmt_int(sn, (int32_t)ui.cursor + 1);
            str_cpy(sl, "/", 8);
            fmt_int(sl + 1, TSEL->p[P_SLEN]);
            draw_column(0, "STEP", sn, sl, VAL(0u), -1, ICON_AUTO);
            draw_column(1, "NOTE", val, u, step_on(st) ? VAL(1u) : T_DIM, -1, ICON_AUTO);
            if (step_on(st)) {                            /* a note: its LEN (1.5, KNOB 3: the TIEs after it) */
                fmt_int(sn, (int32_t)note_len(TSEL, ui.cursor));
                draw_column(2, "LEN", sn, "", VAL(2u), -1, ICON_AUTO);
            } else {
                draw_column(2, "TIME", TIME_N[st->time % 3u], "", VAL(2u), -1, ICON_AUTO);
            }
            draw_column(3, "FLAG", FLAG_N[(st->flags & SF_ACCENT ? 1u : 0u) | (st->flags & SF_SLIDE ? 2u : 0u)], "",
                        VAL(3u), -1, ICON_AUTO);
        }
        return;
    }
    for (c = 0; c < 4u; c++) {
        int16_t *vp;
        const param_desc_t *d = page_desc(cur_page(), c, &vp);
        if (cur_page()->graph == GR_SLOTS && c == 1u) {   /* PROJECT: ERASE (1.5.5, #199) */
            draw_act_column(1, "ERASE", graph_project_used((uint32_t)song.g[G_SLOT] - 1u) ? T_THEME : T_DIM, ICON_AUTO);
            continue;
        }
        if (!d || !d->label || d->label[0] == '-') {
            draw_column(c, "", "", "", T_THEME, -1, ICON_AUTO);
            continue;
        }
        if ((act_cols() >> c) & 1u) {
            draw_act_column(c, d->label, T_THEME, ICON_AUTO);
            continue;
        }
        param_format(d, *vp, val, &unit);
        card_mot_of(vp);                                /* (a global: never) */
        card_span_of(d);
        if (vp == &TSEL->p[P_ATDST]) {                  /* AFTERTOUCH's DEST: as MOD's (the engine's names) */
            card_span_by(span_mod_dst, TSEL, 0, MD_N - 1, 0);
            draw_column(c, d->label, mod_dst_name(TSEL, *vp), "", *vp ? VAL(c) : T_DIM, -1, mod_dst_icon(TSEL, *vp));
            continue;
        }
        if (vp == &TSEL->p[P_LRATE] && TSEL->p[P_LSYNC]) {   /* LFO 2 SYNC on: RATE does nothing, DIM (1.2) */
            draw_column(c, d->label, val, unit, T_DIM, RATIO(d, *vp), param_icon(d, *vp));
            continue;
        }
        draw_column(c, d->label, val, unit, VAL(c), d->fmt == F_ENUM && d->max < 2 ? -1 : RATIO(d, enum_rank(d, *vp)),
                    param_icon(d, *vp));
    }
}
/* AUDILUNE v1.0 power-on splash: renders the actual RGB565 asset at crisp 1:1 native pixels with
 * clean anti-aliased AUDILUNE + V1.0 lettering underneath, centered on the 240x240 screen. */
#include "splash_logo.h"
static void draw_splash(void)
{
    const uint16_t bg = 0x0000u, white = 0xFFFFu, sub = 0xB5B6u;
    uint32_t sw = SPLASH_W, sh = SPLASH_H;
    uint32_t total_h, y0, x0, x, y;
    int32_t ty, vy;
    if (sw > 232u) {
        sh = (sh * 232u) / sw;
        sw = 232u;
    }
    if (sh > 168u) {
        sw = (sw * 168u) / sh;
        sh = 168u;
    }
    total_h = sh + 8u + 24u + 6u + 18u;
    y0 = total_h < 240u ? (240u - total_h) / 2u : 4u;
    x0 = (240u - sw) / 2u;
    lcd_fill(0, 0, 240, 240, bg);
    for (y = 0; y < sh; y++) {
        uint32_t sy = (y * SPLASH_H) / sh;
        cv_begin(sw, 1, bg);
        for (x = 0; x < sw; x++) {
            uint32_t sx = (x * SPLASH_W) / sw;
            uint16_t px = SPLASH_IMG[sy * SPLASH_W + sx];
            if (px != bg)
                cv_rect((int32_t)x, 0, 1, 1, px);
        }
        cv_blit(x0, y0 + y);
    }
    ty = (int32_t)(y0 + sh + 8u);
    vy = ty + 30;
    draw_text_line(0, ty, 240, &AF_L, "AUDILUNE", white, bg, 1);
    draw_text_line(0, vy, 240, &AF_M, "V1.0", sub, bg, 1);
    lcd_sync();
}


/* UPDATE MODE countdown (main.c: OCT- + OCT+ held): over everything, the menu and the dialogs too */

static void draw_uboot(void)


{

    static uint8_t shown;
    char d[4] = {(char)('0' + ui.uboot % 10u), 0, 0, 0};
    if (!ui.force && shown == ui.uboot)
        return;
    shown = ui.uboot;
    lcd_fill(0, H_HEAD, 240, 240 - H_HEAD, T_BG);
    ui.head_sig = ~0u;
    draw_text_box(0, 76, 240, &AF_M, "UPDATE MODE IN", T_TEXT, 1);
    draw_text_box(0, 102, 240, &AF_L, d, T_THEME, 1);
    {   /* the two keycaps held, and what letting go does */
        int32_t w = kc_w(KC_OCTDN) + 3 + kh_ink(KC_OCTUP, "LET GO TO CANCEL"), x = HALF_UP(240 - w);
        cv_begin(240, KC_H + 2, T_BG);
        GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_N(3), "update-mode keys centred");
        x = cv_keycap(x, 1, KC_OCTDN, T_KEY, T_INK, T_BG) + 3;
        cv_key_hint(x, 1, KC_OCTUP, "LET GO TO CANCEL", 1, T_BG);
        cv_blit(0, 149);
        lcd_sync();
    }
    ui.force = 0;
}

/* the count-in (seq.c, MENU > COUNT-IN; 1.1, Discussion #131): over the page until the sequencer starts. Its bar's four
 * beats counted down, 4 3 2 1, in four cells (the beat now filled THEME, those gone dim), with 2 BARS which bar it is;
 * PLAY stops it. Drawn again on each beat (seq.c's state; the header stays live) */
#define CI_Y 88                                       /* the cells: 4 x 48 px, 8 px apart, 72 tall */
#define CI_H 72
static void draw_countin(void)
{
    static uint32_t shown;
    uint32_t total = cin_total, e = total - cin_left, j, sig = total * 64u + e + 1u;
    char sub[16];
    if (!ui.force && shown == sig)
        return;
    shown = sig;
    lcd_fill(0, H_HEAD, 240, 240 - H_HEAD, T_BG);
    ui.head_sig = ~0u;
    draw_text_box(0, 44, 240, &AF_M, "COUNT-IN", T_TEXT, 1);
    if (total > 4u) {
        str_cpy(sub, "BAR 1 OF 2", sizeof sub);
        sub[4] = (char)('1' + e / 4u % 9u);
        sub[9] = (char)('0' + total / 4u % 10u);
    } else
        str_cpy(sub, "1 BAR", sizeof sub);
    draw_text_box(0, 66, 240, &AF_S, sub, T_MID, 1);
    cv_begin(216, CI_H, T_BG);
    for (j = 0; j < 4u; j++) {
        int32_t x = (int32_t)j * 56;
        char d[2] = {(char)('4' - j), 0};
        int now = j == e % 4u, gone = j < e % 4u;
        uint16_t fill = now ? T_THEME : T_SURF;
        if (ux.style && !now) {                       /* LINE: no SURF card, a 1 px rule round it */
            cv_rrect(x, 0, 48, CI_H, 8, T_RULE, T_BG);
            cv_rrect(x + 1, 1, 46, CI_H - 2, 7, T_BG, T_RULE);
        } else
            cv_rrect(x, 0, 48, CI_H, 8, fill, T_BG);
        GFX_HOOK_ALIGN(x, 0, x + 48, CI_H, AL_HV, "count-in beat centred in its cell");
        cv_text_in(x, CAP_IN(L, CI_H), 48, &AF_L, d, now ? T_INK : gone ? T_DIM : T_TEXT, fill);
    }
    cv_blit(12, CI_Y);
    draw_text_box(0, CI_Y + CI_H + 14, 240, &AF_S, "RECORDING STARTS AFTER 1", T_MID, 1);
    {   /* PLAY stops it */
        int32_t x = HALF_UP(240 - kh_ink(KC_PLAY, "STOP"));
        cv_begin(240, KC_H + 2, T_BG);
        GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_N(2), "count-in key centred");
        cv_key_hint(x, 1, KC_PLAY, "STOP", 1, T_BG);
        cv_blit(0, 206);
        lcd_sync();
    }
    ui.force = 0;
}

/* the OCT- / OCT+ dialog: what it does (ui.confirm, ui.confirm_trk) on two lines, on a surface */
#define DLG_X 16
#define DLG_Y 62
#define DLG_W 208
#define DLG_H 116
static void confirm_text(char *a, char *b)
{
    uint32_t k = ui.confirm_trk;
    b[0] = 0;
    switch (ui.confirm) {
    case CF_CLEAR_TRK:
        str_cpy(a, "CLEAR TRACK 1?", 24);
        a[12] = (char)('1' + k % NTRK);
        str_cpy(b, "STEPS AND AUTOMATION", 24);      /* (1.8: the automation goes too) */
        break;
    case CF_OVR_PROJ:
        str_cpy(a, "OVERWRITE PROJECT A?", 24);
        a[18] = (char)('A' + (k & 3u));
        if (!project_name(k & 3u, b) || !b[0])          /* the project's name, else what SONG plays from it */
            str_cpy(b, "SONG PATTERN CHANGES", 24);
        break;
    case CF_DEL_ROW:                                 /* 1.8: its number, the slots it plays, its repeats */
        str_cpy(a, "DELETE SECTION ", 24);
        fmt_int(a + str_len(a), (int32_t)k + 1);
        str_cpy(a + str_len(a), "?", 2);
        if (k < chain_config.count) {
            const chain_row_t *r = &chain_config.row[k];
            uint32_t j;
            for (j = 0; j < NTRK; j++) {
                b[2 * j] = r->slot[j] < CHAIN_SILENT ? (char)('A' + r->slot[j]) : '-';
                b[2 * j + 1] = ' ';
            }
            b[2 * NTRK] = 'X';
            fmt_int(b + 2 * NTRK + 1, r->repeat);
        }
        break;
    case CF_CLEAR_SONG:
        str_cpy(a, "CLEAR SONG ORDER?", 24);
        break;
    case CF_INIT_SOUND:
        str_cpy(a, "INITIALIZE T1 SOUND?", 24);       /* (1.8: the track) */
        a[12] = (char)('1' + k % NTRK);
        break;
    case CF_CLEAN_SOUND:                             /* 1.5.5 (#190): the basic sound, nothing added */
        str_cpy(a, "CLEAN INIT T1 SOUND?", 24);
        a[12] = (char)('1' + k % NTRK);
        str_cpy(b, "NO FX, NO MOD", 24);
        break;
    case CF_LEARN_CLEAR:                             /* 1.8: MENU > MIDI > LEARN CLEAR */
        str_cpy(a, "CLEAR MIDI LEARN?", 24);
        fmt_int(b, (int32_t)ml_count());
        str_cpy(b + str_len(b), " CC GO", 8);
        break;
    case CF_LOAD_PROJ:                               /* 1.8: over changes not saved */
        str_cpy(a, "LOAD PROJECT A?", 24);
        a[13] = (char)('A' + (k & 3u));
        str_cpy(b, "CHANGES NOT SAVED GO", 24);
        break;
    case CF_CLEAR_ALL:                               /* 1.8 (#266): MENU > SYSTEM */
        str_cpy(a, "CLEAR ALL?", 24);
        str_cpy(b, "SAVED PROJECTS STAY", 24);
        break;
    case CF_CLEAR_MOTION:
        str_cpy(a, "CLEAR T1 AUTOMATION?", 24); a[7] = (char)('1' + k % NTRK);
        break;
    case CF_OVR_USER:
        str_cpy(a, "OVERWRITE ", 24);
        up_slot_label(a + str_len(a), k);
        str_cpy(a + str_len(a), "?", 2);
        up_name(k, b);                               /* the sound stored there */
        break;
    case CF_ERASE_PROJ:                              /* 1.5.5 (#199): the project's name under it */
        str_cpy(a, "ERASE PROJECT A?", 24);
        a[14] = (char)('A' + (k & 3u));
        (void)project_name(k & 3u, b);
        break;
    case CF_ERASE_USER:
        str_cpy(a, "ERASE ", 24);
        up_slot_label(a + str_len(a), k);
        str_cpy(a + str_len(a), "?", 2);
        up_name(k, b);
        break;
    case CF_LOAD_PAT: {
        char tag[4];
        str_cpy(a, "REPLACE T1 SEQUENCE?", 24);
        a[9] = (char)('1' + k % NTRK);
        pat_label(pat_pick(), tag, b);               /* with the pattern picked */
        break;
    }
    default:
        str_cpy(a, "CLEAR T1 SEQUENCE?", 24);     /* the header (T1..T4) is hidden */
        a[7] = (char)('1' + k % NTRK);
        str_cpy(b, "STEPS AND AUTOMATION", 24);      /* (1.8: the automation goes too) */
        break;
    }
}
static void draw_confirm(void)
{
    char a[24], b[24];
    const aafont_t *tf = &AF_M;
    confirm_text(a, b);
    lcd_fill(0, H_HEAD, 240, 240 - H_HEAD, T_BG);
    ui.head_sig = ~0u;
    cv_begin(DLG_W, DLG_H, T_BG);                     /* a SURF card: warning, the question, the detail, two buttons */
    if (ux.style)                                     /* LINE: no card, a 1 px rule round it */
        cv_rrect(0, 0, DLG_W, DLG_H, 8, T_RULE, T_BG);
    cv_rrect(!!ux.style, !!ux.style, DLG_W - 2 * !!ux.style, DLG_H - 2 * !!ux.style, 8 - !!ux.style, T_SURF,
             ux.style ? T_RULE : T_BG);
    GFX_HOOK_ALIGN(0, 0, DLG_W, 0, AL_H, "dialog icon centred");
    cv_icon_in(0, 12, DLG_W, 0, 16, ui.confirm == CF_CLEAR_MOTION ? ICON_X_MOTION_DEL : ICON_X_WARN, T_ACCENT, T_SURF);
    if (text_w(tf, a) > DLG_W - 16)
        tf = &AF_S;
    GFX_HOOK_ALIGN(0, 0, DLG_W, 0, AL_H, "dialog question centred");
    cv_text_in(0, 34, DLG_W, tf, a, T_TEXT, T_SURF);
    if (b[0]) {
        char f[32];
        text_fit(f, sizeof f, b, &AF_M, DLG_W - 16);    /* a name: free text (M: what is selected, as the question) */
        GFX_HOOK_ALIGN(0, 0, DLG_W, 0, AL_H, "dialog detail centred");
        cv_text_flags(ink_in(&AF_M, f, DLG_W), 55, &AF_M, f, T_MID, T_SURF, 8u | (f[str_len(f) - 1u] == ELLIPSIS));
    }
    cv_rrect(10, 80, 90, 26, 6, T_RAISE, T_SURF);     /* OCT-: NO */
    GFX_HOOK_ALIGN(10, 80, 100, 106, AL_HV | AL_N(2), "dialog button NO");
    cv_key_hint(10 + HALF_UP(90 - kh_ink(KC_OCTDN, "NO")), 80 + HALF_UP(26 - KC_H), KC_OCTDN, "NO", 1, T_RAISE);   /* (ink centred) */
    cv_rrect(108, 80, 90, 26, 6, T_THEME, T_SURF);    /* OCT+: YES (on the THEME fill: an INK keycap, THEME label) */
    {
        int32_t x = 108 + HALF_UP(90 - kh_ink(KC_OCTUP, "YES"));
        GFX_HOOK_ALIGN(108, 80, 198, 106, AL_HV | AL_N(2), "dialog button YES");
        x = cv_keycap(x, 80 + HALF_UP(26 - KC_H), KC_OCTUP, T_INK, T_THEME, T_THEME);
        cv_text_on(x + KH_GAP, 80 + HALF_UP(26 - KC_H) - 1, &AF_S, "YES", T_INK, T_THEME);
    }
    cv_blit(DLG_X, DLG_Y);
}

/* the stored STYLE (ui_style: the menu, a settings import, a restore) into gfx.c's copy: the tokens again, all redrawn */
static void style_apply(void)
{
    if (ui_style > ST_LINE)                             /* 2, the retired PIXEL: LINE; unknown: FLAT */
        ui_style = ui_style == 2u ? ST_LINE : ST_FLAT;
    if (ux.style != ui_style) {
        ux.style = ui_style;
        palette_apply();
        ui.force = 1;
    }
}

static int8_t theme_lshift;
static uint8_t theme_picker;

static uint16_t audilune_hsv565(uint32_t idx)

{
    uint32_t col = idx & 15u, row = (idx >> 4) & 15u;
    int32_t v = row <= 7u ? (int32_t)(72u + row * 26u) : 255;
    int32_t sat = row <= 7u ? 255 : (int32_t)(255u - (row - 7u) * 26u);
    int32_t r, g, b;
    v = clamp(v + (int32_t)theme_lshift * 16, 48, 255);
    if (col == 15u) {
        int32_t gv = clamp((int32_t)(40u + row * 14u) + (int32_t)theme_lshift * 16, 40, 255);
        r = g = b = gv;
    } else {
        uint32_t h = ((uint32_t)idx * 1530u) / 32u;
        uint32_t reg = (h / 255u) % 6u, rem = h % 255u;
        int32_t p = (v * (255 - sat)) / 255;
        int32_t q = (v * (255 - (sat * (int32_t)rem) / 255)) / 255;
        int32_t t = (v * (255 - (sat * (int32_t)(255u - rem)) / 255)) / 255;
        if (reg == 0u) { r = v; g = t; b = p; }
        else if (reg == 1u) { r = q; g = v; b = p; }
        else if (reg == 2u) { r = p; g = v; b = t; }
        else if (reg == 3u) { r = p; g = q; b = v; }
        else if (reg == 4u) { r = t; g = p; b = v; }
        else { r = v; g = p; b = q; }
    }
    if (theme_lshift <= -12) return 0x0000u;
    if (theme_lshift >= 12) return 0xFFFFu;
    if (theme_lshift > 0) {
        int32_t f = theme_lshift;
        r += (255 - r) * f / 12;
        g += (255 - g) * f / 12;
        b += (255 - b) * f / 12;
    } else if (theme_lshift < 0) {
        int32_t f = 12 + theme_lshift;
        r = r * f / 12;
        g = g * f / 12;
        b = b * f / 12;
    }
    return (uint16_t)((((uint32_t)r >> 3) << 11) | (((uint32_t)g >> 2) << 5) | ((uint32_t)b >> 3));
}

static uint16_t audilune_accent(void)
{
    static const uint8_t PAL[16][3] = {
        {18, 150, 130},  /* 0: TEAL (deep studio teal default) */
        {242, 110, 18},  /* 1: ORANGE */
        {235, 24, 24},   /* 2: RED */
        {150, 22, 54},   /* 3: BURGUNDY */
        {148, 52, 228},  /* 4: PURPLE */
        {240, 75, 168},  /* 5: PINK */
        {35, 120, 245},  /* 6: BLUE */
        {45, 215, 145},  /* 7: MINT */
        {135, 142, 150}, /* 8: GREY */
        {185, 85, 240},  /* 9: VIOLET */
        {22, 175, 92},   /* 10: EMERALD */
        {25, 198, 225},  /* 11: CYAN */
        {72, 68, 215},   /* 12: INDIGO */
        {242, 95, 82},   /* 13: CORAL */
        {70, 175, 250},  /* 14: SKY */
        {185, 160, 245}  /* 15: LAVENDER */
    };
    uint32_t idx = (uint32_t)song.theme % 16u;
    int32_t r = PAL[idx][0], g = PAL[idx][1], b = PAL[idx][2];
    if (theme_lshift <= -12) return 0x0000u;
    if (theme_lshift >= 12) return 0xFFFFu;
    if (theme_lshift > 0) {
        r += (255 - r) * theme_lshift / 12;
        g += (255 - g) * theme_lshift / 12;
        b += (255 - b) * theme_lshift / 12;
    } else if (theme_lshift < 0) {
        int32_t f = 12 + theme_lshift;
        r = r * f / 12;
        g = g * f / 12;
        b = b * f / 12;
    }
    return (uint16_t)((((uint32_t)r >> 3) << 11) | (((uint32_t)g >> 2) << 5) | ((uint32_t)b >> 3));
}

static uint32_t timer_end_ms;
static uint8_t timer_done;

static void audilune_timer_sync(void)
{

    uint32_t mins = song.bright % 75u;
    if (!mins) {
        timer_end_ms = 0u;
        timer_done = 0u;
    } else {
        timer_end_ms = (fm1_ms + mins * 60000u) | 1u;
        timer_done = 0u;
    }
}

static uint8_t trk_pat_slot[NTRK];
static uint8_t top_bar_sel, top_bar_col;
static uint32_t save_grid_mask;
static void audilune_header(const char *title, uint16_t acc)
{
    const uint16_t bg = 0x0000u, white = 0xFFFFu;
    char hdr[16], tcap[24];
    uint32_t tr = song.sel % NTRK;
    uint32_t lum = (((acc >> 11) & 31u) * 3u) + (((acc >> 5) & 63u) * 3u) + (acc & 31u);
    uint16_t afg = lum > 205u ? bg : white;
    if (timer_end_ms && !timer_done && (int32_t)(fm1_ms - timer_end_ms) >= 0)
        timer_done = 1u;

    cv_begin(240, 24, bg);
    if (song.rec_src & 0x80u) {
        uint32_t used_ds = (uint32_t)(song.fx_var[tr][12u] % 121u);
        uint32_t rem_ds = used_ds <= 120u ? (120u - used_ds) : 0u;
        cv_text(6, 4, &AF_M, "USB-C", white);
        str_cpy(hdr, "REM ", sizeof hdr);
        fmt_int(hdr + 4, (int32_t)(rem_ds / 10u));
        str_cpy(hdr + str_len(hdr), ".", 2);
        fmt_int(hdr + str_len(hdr), (int32_t)(rem_ds % 10u));
        str_cpy(hdr + str_len(hdr), "S", 2);
        cv_text_r(234, 4, &AF_M, hdr, white, bg);
    } else {
        uint32_t pcur = trk_pat_next[tr] ? ((uint32_t)(trk_pat_next[tr] - 1u) % TRK_PAT_SLOTS) : (trk_pat_cur[tr] % TRK_PAT_SLOTS);
        uint32_t pslot = pcur + 1u;
        int s0 = top_bar_sel && (top_bar_col % 3u) == 0u;
        int s1 = top_bar_sel && (top_bar_col % 3u) == 1u;
        int s2 = top_bar_sel && (top_bar_col % 3u) == 2u;
        trk_pat_slot[tr] = (uint8_t)pcur;
        if (s0) cv_rect(4, 2, 68, 20, acc);
        if (s1) cv_rect(90, 2, 60, 20, acc);
        if (s2) cv_rect(168, 2, 68, 20, acc);
        str_cpy(hdr, "PROJ 1", sizeof hdr);
        hdr[5] = (char)('1' + (song.load_slot % 5u));
        cv_text(8, 4, &AF_M, hdr, s0 ? afg : white);
        str_cpy(hdr, "TRK 1", sizeof hdr);
        hdr[4] = (char)('1' + tr);
        cv_text_in(90, 4, 60, &AF_M, hdr, s1 ? afg : white, s1 ? acc : bg);
        str_cpy(hdr, "PAT ", sizeof hdr);
        fmt_int(hdr + 4, (int32_t)pslot);
        cv_text_r(232, 4, &AF_M, hdr, s2 ? afg : white, s2 ? acc : bg);
    }
    cv_blit(0, 0);
    if (title && title[0]) {
        int32_t ox, ty = CAP_IN(M, 26);
        uint16_t tfg = afg;
        const char *shown = (timer_done && ((ui.frame >> 5) & 1u)) ? "TIMES UP" : title;
        str_cpy(tcap, shown, sizeof tcap);
        for (ox = 0; tcap[ox]; ox++)
            if (tcap[ox] >= 'a' && tcap[ox] <= 'z')
                tcap[ox] = (char)(tcap[ox] - 32);
        if (!timer_done && (str_eq(tcap, "FX") || str_eq(tcap, "ENV") || str_eq(tcap, "LFO") || str_eq(tcap, "EDIT"))) {

            static const char *const CTX_TAG[3] = {" PATTERN", " STEP", " SAMPLE"};
            str_cpy(tcap + str_len(tcap), CTX_TAG[song.page_scope % 3u], sizeof tcap - str_len(tcap));
        }
        cv_begin(232, 26, acc);
        cv_rect(0, 0, 232, 1, white);
        cv_rect(0, 25, 232, 1, white);

        cv_rect(0, 0, 1, 26, white);
        cv_rect(231, 0, 1, 26, white);
        cv_text_in(0, ty, 232, &AF_M, tcap, tfg, acc);
        cv_blit(4, 23);
    }
}

static void audilune_caps(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')

            *s = (char)(*s - 32);
}

static void audilune_unique_preset(const track_t *t, char *s)
{
    char tmp[24];
    uint32_t i = 0, j = 0;
    (void)t;
    audilune_caps(s);
    while (s[i] && j + 1u < sizeof tmp) {
        if (s[i] != ' ' && s[i] != '-' && s[i] != '/')
            tmp[j++] = s[i];
        i++;
    }
    tmp[j] = 0;
    str_cpy(s, tmp, 24u);
}


static void audilune_row_frame(uint16_t acc)
{
    cv_rect(0, 0, 232, 1, acc);

    cv_rect(0, 38, 232, 1, acc);
    cv_rect(0, 0, 1, 39, acc);
    cv_rect(231, 0, 1, 39, acc);
}

static uint32_t audilune_last_view = 0xFFu;

static void audilune_draw_vis(uint16_t acc)

{
    const uint16_t bg = 0x0000u, white = 0xFFFFu, mid = 0x18E3u;
    uint32_t w = scope_w, i, band;
    int32_t peak = 1200, ys[224];
    if (audilune_last_view != 0xFEu) {
        lcd_fill(0, 0, 240, 240, bg);
        audilune_last_view = 0xFEu;
    }
    for (i = 0; i < 224u; i++) {
        int32_t s = scope_buf[(w + i) & (SCOPE_N - 1u)];
        if (s > peak) peak = s;
        else if (-s > peak) peak = -s;
    }
    for (i = 0; i < 224u; i++) {
        int32_t s = scope_buf[(w + i) & (SCOPE_N - 1u)];
        ys[i] = clamp(95 - s * 86 / peak, 4, 185);
    }
    for (band = 0; band < 2u; band++) {
        int32_t y0 = (int32_t)band * 95;
        cv_begin(240, 95, bg);
        if (band == 1u)
            cv_rect(8, 0, 224, 1, mid);
        for (i = 0; i < 224u; i++) {
            int32_t y = ys[i], top = y < 95 ? y : 95, bot = y < 95 ? 95 : y;

            int32_t c0 = top > y0 ? top : y0, c1 = bot < y0 + 95 ? bot : y0 + 95;
            if (c1 > c0)
                cv_rect(8 + (int32_t)i, c0 - y0, 1, c1 - c0, acc);
            if (i) {
                int32_t py = ys[i - 1u];
                if ((py >= y0 - 2 && py < y0 + 97) || (y >= y0 - 2 && y < y0 + 97))
                    cv_line_t(8 + (int32_t)i - 1, py - y0, 8 + (int32_t)i, y - y0, white, 2);
            }
        }
        cv_blit(0, 25 + y0);
    }
}

static void audilune_fx_env_lfo_row(uint32_t fam, uint32_t idx, char *lbl, char *sub, char *val, int *on)
{
    static const char *const FX_N[22] = {
        "REVERB", "DELAY", "CHORUS", "FLANGER", "PHASER", "DRIVE", "PUNCH",
        "PITCH", "SHIMMER", "GRANULAR", "TAPE", "STUTTER", "STRETCH", "BITCRUSH",
        "GRAVITY", "TIME TRAVELER", "FADE IN", "FADE OUT", "CHORD", "MUTATE",
        "USER FX 02", "USER FX 03"
    };
    static const char *const FX_V[20][5] = {
        {"ROOM", "HALL", "PLATE", "SPACE", "CATHEDRAL"},
        {"MONO", "STEREO", "PINGPONG", "TAPE", "SLAP"},
        {"CLASSIC", "ENSEMBLE", "WIDE", "WARM", "DRIFT"},
        {"JET", "SUBTLE", "METALLIC", "SLOW", "STEREO"},
        {"4-STAGE", "6-STAGE", "VINTAGE", "DEEP", "SWEEP"},
        {"WARM", "TUBE", "FUZZ", "GRIT", "OVERDRIVE"},

        {"SNAP", "GLUE", "SUB", "LIMIT", "PARALLEL"},
        {"CHROMATIC", "OCTAVE", "FIFTH", "DETUNE", "FORMANT"},
        {"OCTAVE UP", "FIFTH", "CRYSTAL", "ANGEL", "DARK"},
        {"CLOUD", "SCATTER", "REVERSE", "FREEZE", "DUST"},
        {"WARM", "WOW", "FLUTTER", "VHS", "WORN"},
        {"1/8", "1/16", "1/32", "TRIPLET", "RAMP"},
        {"HALF", "QUARTER", "SMEAR", "DRIFT", "SLOW"},
        {"12-BIT", "8-BIT", "4-BIT", "SMPL RATE", "LO-FI"},
        {"PULL DOWN", "ORBIT", "BLACK HOLE", "ANTI-GRAV", "SINGULARITY"},
        {"OFF", "0.5X", "1.5X", "2X", "4X"},
        {"FAST", "MEDIUM", "SLOW", "CURVE", "SWELL"},
        {"FAST", "MEDIUM", "SLOW", "TAIL", "DROP"},
        {"TRIAD", "7TH", "9TH", "SUS4", "POWER"},
        {"AMBIENT", "DRONE", "ORIGINAL", "DRIVING", "INDUST"}
    };
    static const char *const ENV_N[6] = {"ATTACK", "DECAY", "SUSTAIN", "RELEASE", "FILTER ENV", "PITCH ENV"};

    static const char *const ENV_SMP_N[6] = {"FADE IN", "HOLD", "FADE OUT", "TAIL", "FILTER ENV", "PITCH ENV"};
    static const char *const LFO_N[8] = {"RATE", "SHAPE", "TARGET", "DEPTH", "GATE", "FADE IN", "TRIGGER", "SYNC"};
    static const char *const LFO_TGT[5] = {"FILTER", "PITCH", "AMP", "PAN", "SHAPE"};
    static const char *const LFO_SMP_TGT[5] = {"START POS", "SLICE", "PITCH", "FILTER", "PAN"};
    uint32_t tr = song.sel % NTRK;
    const track_t *t = &trk[tr];
    sub[0] = 0;
    if (fam == FAM_FX) {
        uint32_t raw_r = (song.page_scope != 0u && idx >= 15u) ? ((idx + 1u) % 22u) : (idx % 22u);
        uint32_t r = (raw_r == 21u) ? 19u : (raw_r >= 19u) ? (raw_r + 1u) : raw_r;
        uint32_t v = (r == 19u ? (song.fx_var[tr][19u] + 2u) : song.fx_var[tr][r]) % 5u;
        int32_t amt = song.fx_val[tr][r];
        str_cpy(lbl, FX_N[r], 16);
        if (r < 20u) str_cpy(sub, FX_V[r][v], 12);
        else str_cpy(sub, ".ALFX", 12);
        *on = (int)((song.fx_on[tr] >> r) & 1u);
        if (r == 7u) {
            int32_t st = (amt * 24 / 127) - 12;
            fmt_int(val, st);
            str_cpy(val + str_len(val), " ST", 4);
        } else if (r == 15u) {

            if (!*on || v == 0u) str_cpy(val, "OFF", 12);
            else if (amt < 64) str_cpy(val, "PAST", 12);
            else if (amt > 64) str_cpy(val, "FUTURE", 12);

            else str_cpy(val, "1X", 12);
        } else if (r == 18u) {
            str_cpy(val, *on ? FX_V[18][v] : "OFF", 12);
        } else {
            fmt_int(val, amt * 100 / 127);

            str_cpy(val + str_len(val), "%", 2);
        }
    } else if (fam == FAM_ENV) {
        static const uint8_t EP[6] = {P_ATK, P_DEC, P_SUS, P_REL, P_ED_FLT, P_ED_PIT};
        uint32_t r = idx % 6u;
        str_cpy(lbl, song.page_scope == 2u ? ENV_SMP_N[r] : ENV_N[r], 16);
        *on = (int)((song.env_on[tr] >> r) & 1u);
        fmt_int(val, r >= 4u ? t->p[EP[r]] : t->p[EP[r]] * 100 / 127);
    } else {
        uint32_t r = idx % 8u;
        str_cpy(lbl, LFO_N[r], 16);
        *on = (int)((song.lfo_on[tr] >> r) & 1u);
        if (r == 1u) str_cpy(val, N_LWAVE[t->p[P_LWAVE] % 5], 12);

        else if (r == 2u) {
            uint32_t ti = (uint32_t)t->p[P_LPHASE] % 5u;
            str_cpy(val, song.page_scope == 2u ? LFO_SMP_TGT[ti] : LFO_TGT[ti], 12);
        }
        else if (r == 6u) str_cpy(val, N_LTRIG[t->p[P_LTRIG] & 1], 12);
        else if (r == 7u) str_cpy(val, N_LSYNC[t->p[P_LSYNC] % 11], 12);
        else fmt_int(val, r == 0u ? t->p[P_LRATE] : r == 3u ? t->p[P_LD_FLT] : r == 5u ? t->p[P_LFADE] : t->p[P_LPHASE]);
    }

}
static void audilune_edit_save_glo_row(uint32_t fam, uint32_t idx, char *lbl, char *sub, char *val, int *on)
{
    static const char *const EDIT_PAT_N[11] = {
        "CLEAR", "LENGTH", "UNDO", "QUANTIZE", "SWING",
        "GATE", "DIVISION", "KEY", "SCALE", "TRANSPOSE", "GLIDE"
    };
    static const char *const EDIT_STP_N[9] = {
        "CLEAR", "LENGTH", "UNDO", "QUANTIZE", "SWING",
        "GATE", "DIVISION", "PROBABILITY", "GLIDE"
    };
    static const char *const EDIT_SMP_N[8] = {
        "CLEAR", "LENGTH", "UNDO", "PLAY MODE", "SLICE",
        "TUNE", "BITS", "CUTOFF"
    };
    static const char *const PMODES[4] = {"ONE-SHOT", "LOOP", "PING-PONG", "GATE"};
    static const char *const THEMES[16] = {
        "TEAL", "ORANGE", "RED", "BURGUNDY",
        "PURPLE", "PINK", "BLUE", "MINT",
        "GREY", "VIOLET", "EMERALD", "CYAN",
        "INDIGO", "CORAL", "SKY", "LAVENDER"
    };
    static const char *const USBS[3] = {"AUDIO+MIDI", "WEB SYNC", "MIDI ONLY"};
    static const char *const AOUTS[3] = {"SPEAKER", "PHONES", "LINE+LC"};
    uint32_t tr = song.sel % NTRK;
    const track_t *t = &trk[tr];
    sub[0] = 0; *on = 1;
    if (fam == FAM_EDIT) {
        uint8_t sc = song.page_scope % 3u;
        if (sc == 2u) {
            uint32_t r = idx % 8u;
            str_cpy(lbl, EDIT_SMP_N[r], 16);
            if (r == 0u) str_cpy(val, "SELECT", 12);

            else if (r == 1u) { fmt_int(val, song.trk_trim[tr] ? song.trk_trim[tr] : 100); str_cpy(val + str_len(val), "%", 2); }
            else if (r == 2u) str_cpy(val, (song.vis_mode & 4u) ? "REDO" : "UNDO", 12);
            else if (r == 3u) str_cpy(val, PMODES[song.trk_pmode[tr] % 4u], 12);
            else if (r == 4u) {
                uint32_t sl = song.fx_var[tr][18u] % 17u;
                if (!sl) str_cpy(val, "ALL", 12);
                else fmt_int(val, (int32_t)sl);
            }
            else if (r == 5u) fmt_int(val, t->p[P_TRANS]);
            else if (r == 6u) { fmt_int(val, 16 - (t->p[P_E2] * 12 / 127)); str_cpy(val + str_len(val), "B", 2); }
            else fmt_int(val, t->p[P_E4] * 100 / 127);
        } else if (sc == 1u) {
            uint32_t r = idx % 9u;
            const step_t *st = &t->step[ui.cursor % NSTEP];
            str_cpy(lbl, EDIT_STP_N[r], 16);
            if (r == 0u) str_cpy(val, "SELECT", 12);
            else if (r == 1u) {
                int32_t sl = t->p[P_SLEN];
                str_cpy(sub, sl == 8 ? "1/2 BAR" : sl == 16 ? "1 BAR" : sl == 32 ? "2 BARS" : sl == 64 ? "4 BARS" : sl == 128 ? "8 BARS" : "FINE", 12);
                fmt_int(val, sl);
            }
            else if (r == 2u) str_cpy(val, (song.vis_mode & 4u) ? "REDO" : "UNDO", 12);
            else if (r == 3u) str_cpy(val, step_nudge(st) == 0 ? "GRID" : "SNAP", 12);
            else if (r == 4u) fmt_int(val, step_nudge(st));
            else if (r == 5u) { fmt_int(val, t->p[P_SGATE]); str_cpy(val + str_len(val), "%", 2); }
            else if (r == 6u) str_cpy(val, N_DIV[t->p[P_SDIV] % 10], 12);
            else if (r == 7u) { fmt_int(val, (int32_t)step_chance(st)); str_cpy(val + str_len(val), "%", 2); }
            else str_cpy(val, (st->flags & SF_SLIDE) ? "ON" : "OFF", 12);
        } else {
            uint32_t r = idx % 11u;
            str_cpy(lbl, EDIT_PAT_N[r], 16);
            if (r == 0u) str_cpy(val, "SELECT", 12);

            else if (r == 1u) {
                int32_t sl = t->p[P_SLEN];
                str_cpy(sub, sl == 8 ? "1/2 BAR" : sl == 16 ? "1 BAR" : sl == 32 ? "2 BARS" : sl == 64 ? "4 BARS" : sl == 128 ? "8 BARS" : "FINE", 12);
                fmt_int(val, sl);
            }
            else if (r == 2u) str_cpy(val, (song.vis_mode & 4u) ? "REDO" : "UNDO", 12);
            else if (r == 3u) str_cpy(val, N_QUANT[t->p[P_QUANT] % 5], 12);
            else if (r == 4u) fmt_int(val, t->p[P_SSWING]);

            else if (r == 5u) { fmt_int(val, t->p[P_SGATE]); str_cpy(val + str_len(val), "%", 2); }
            else if (r == 6u) str_cpy(val, N_DIV[t->p[P_SDIV] % 10], 12);

            else if (r == 7u) str_cpy(val, N_NOTE[t->p[P_ROOT] % 12], 12);
            else if (r == 8u) str_cpy(val, N_SCALE[t->p[P_SCALE] % 22], 12);
            else if (r == 9u) fmt_int(val, t->p[P_TRANS]);
            else {
                if (!t->p[P_GLIDE]) str_cpy(val, "OFF", 12);
                else { str_cpy(val, "ON ", 4); fmt_int(val + 3, t->p[P_GLIDE]); }

            }
        }
    } else if (fam == FAM_SAVE) {
        static const char *const SAVE4[4] = {"PATTERN", "TRACK", "PROJECT", "SAMPLE"};
        uint32_t r = idx % 4u;
        uint32_t from = (song.save_slot % 5u) + 1u;
        uint32_t to = ((song.save_slot / 5u) % 5u) + 1u;
        str_cpy(lbl, SAVE4[r], 16);
        str_cpy(val, "F:1  T:1", 12);
        val[2] = (char)('0' + from);
        val[7] = (char)('0' + to);
    } else {
        static const char *const GLO5[5] = {"THEME", "TIMER", "SYNC", "USB", "AUDIO"};
        uint32_t r = idx % 5u;
        str_cpy(lbl, GLO5[r], 16);
        if (r == 0u) str_cpy(val, THEMES[song.theme % 16u], 12);
        else if (r == 1u) {
            uint32_t mins = song.bright % 75u;
            if (!mins) str_cpy(val, "OFF", 12);
            else { fmt_int(val, (int32_t)mins); str_cpy(val + str_len(val), "M", 2); }
        }
        else if (r == 2u) str_cpy(val, N_CLOCK[song.g[G_CLOCK] % 3], 12);
        else if (r == 3u) str_cpy(val, USBS[song.usb_mode % 3u], 12);
        else str_cpy(val, AOUTS[song.audio_out % 3u], 12);
    }
}
static void audilune_draw_5row(uint16_t acc)
{
    const uint16_t bg = 0x0000u, white = 0xFFFFu, dim = 0x52AAu;
    uint32_t sub_pg = mod2600.view ? 0u : ((song.rec_src & 0x80u) ? 1u : ((!ui.home && cur_page()->fam == FAM_EDIT) ? (song.vis_mode & 3u) : 0u));
    uint32_t fam = mod2600.view ? (0xE0u + (mod2600.view & 3u)) : (sub_pg ? (0xF0u + sub_pg) : (ui.home ? FAM_HOME : cur_page()->fam)), i;
    const char *title = mod2600.view == 1u ? "ARP 2600M // MOD A" :
                        mod2600.view == 2u ? "ARP 2600M // MOD B" :
                        (song.rec_src & 0x80u) ? "SAMPLE / CHOP" :
                        sub_pg == 1u ? "TRIM" : sub_pg == 2u ? "LOOP" : sub_pg == 3u ? "CHOP" :
                        fam == FAM_HOME ? "HOME" : fam == FAM_SEQ ? "SEQ" : fam == FAM_ARP ? "ARP" :
                        fam == FAM_FX ? "FX" : fam == FAM_ENV ? "ENV" : fam == FAM_LFO ? "LFO" :
                        fam == FAM_EDIT ? "EDIT" :
                        fam == FAM_SAVE ? "SAVE" : "GLO";
    uint32_t edit_tot = song.page_scope == 2u ? 8u : song.page_scope == 1u ? 9u : 11u;
    uint32_t total = fam == FAM_FX ? (song.page_scope != 0u ? 21u : 22u) : fam == FAM_ENV ? 6u : fam == FAM_LFO ? 8u :
                     fam == FAM_EDIT ? edit_tot : fam == FAM_SAVE ? 4u : 5u;
    uint32_t cur = (fam == FAM_HOME || fam == FAM_SEQ || fam == FAM_ARP || sub_pg || mod2600.view) ? (song.sel % 5u) : (song.row_cur % total);

    uint32_t top = (fam == FAM_HOME || fam == FAM_SEQ || fam == FAM_ARP || sub_pg || mod2600.view) ? 0u : (song.row_top % total);

    uint32_t cr = (acc >> 11) & 31u, cg = (acc >> 5) & 63u, cb = acc & 31u;
    uint16_t copy_acc = (uint16_t)(((cr + ((31u - cr) * 35u) / 100u) << 11) |
                                   ((cg + ((63u - cg) * 35u) / 100u) << 5) |
                                   (cb + ((31u - cb) * 35u) / 100u));
    uint32_t alum = (((copy_acc >> 11) & 31u) * 3u) + (((copy_acc >> 5) & 63u) * 3u) + (copy_acc & 31u);
    uint16_t acc_fg = alum > 205u ? bg : white;

    if (audilune_last_view != fam) {
        lcd_fill(0, 0, 240, 240, bg);
        audilune_last_view = fam;
    }

    audilune_header(title, acc);
    if (mod2600.view) {
        static const char *const MOD_N[6] = {"VCO", "RING", "S&H", "VCF", "ENV", "VCA"};
        static const uint16_t CABLE_C[6] = {0x07F5u, 0xF800u, 0xFFE0u, 0x03BFu, 0x07E0u, 0xFD20u};
        uint32_t si = (mod2600.view - 1u) & 1u, m;
        const mod2600_patch_t *mp = &mod2600.slot[si];
        uint32_t rcur = song.row_cur % 3u;
        char b0[14], b1[14];
        mod2600_ensure();
        cv_begin(232, 30, bg);
        if (rcur == 0u && (mod2600.col & 1u) == 0u) cv_rect(0, 0, 112, 30, white);
        if (rcur == 0u && (mod2600.col & 1u) == 1u) cv_rect(120, 0, 112, 30, white);
        if (mp->in_src == 0u) str_cpy(b0, "IN: 2600", sizeof b0);
        else { str_cpy(b0, "IN: TRK ", sizeof b0); fmt_int(b0 + 8, (int32_t)mp->in_src); }
        str_cpy(b1, "OUT: TRK ", sizeof b1);
        fmt_int(b1 + 9, (int32_t)((mp->out_trk % 5u) + 1u));
        cv_text(6, 3, &AF_M, b0, (rcur == 0u && (mod2600.col & 1u) == 0u) ? bg : white);
        cv_text_r(226, 3, &AF_M, b1, (rcur == 0u && (mod2600.col & 1u) == 1u) ? bg : white,
                  (rcur == 0u && (mod2600.col & 1u) == 1u) ? white : bg);
        cv_blit(4, 50);

        cv_begin(232, 138, bg);
        for (m = 0; m < 6u; m++) {
            uint32_t mr = m / 3u, mc = m % 3u;
            int32_t bx = 2 + (int32_t)mc * 77, by = 2 + (int32_t)mr * 68;
            int32_t bw = 73, bh = 64;
            int is_sel = (rcur == mr + 1u) && ((mod2600.col % 3u) == mc);
            int is_arm = (mod2600.arm == m + 1u);
            uint16_t bdr = is_sel ? acc : dim;
            int32_t fv = (int32_t)(mp->fader[m] % 101u);
            int32_t fh = (fv * 34) / 100;
            char pv[8];
            cv_rect(bx, by, bw, 1, bdr);
            cv_rect(bx, by + bh - 1, bw, 1, bdr);
            cv_rect(bx, by, 1, bh, bdr);
            cv_rect(bx + bw - 1, by, 1, bh, bdr);
            if (is_sel) cv_rect(bx + 1, by + 1, bw - 2, 14, acc);
            cv_text(bx + 5, by + 2, &AF_S, MOD_N[m], is_sel ? bg : white);
            /* Top OUT jack & Bottom IN jack */
            cv_rect(bx + bw - 14, by + 4, 8, 8, is_arm ? white : dim);
            cv_rect(bx + bw - 12, by + 6, 4, 4, is_arm ? 0xF800u : bg);
            cv_rect(bx + bw - 14, by + bh - 12, 8, 8, dim);
            cv_rect(bx + bw - 12, by + bh - 10, 4, 4, bg);
            /* Vertical ARP 2600 Fader */
            cv_rect(bx + 14, by + 20, 4, 36, 0x2104u);
            if (fh > 0) cv_rect(bx + 14, by + 56 - fh, 4, fh, is_sel ? white : acc);
            cv_rect(bx + 10, by + 54 - fh, 12, 4, white);
            fmt_int(pv, fv);
            str_cpy(pv + str_len(pv), "%", 2);
            cv_text(bx + 26, by + 32, &AF_S, pv, is_sel ? white : dim);
        }
        for (m = 0; m < 6u; m++) {
            uint8_t s = mp->cable_src[m], d = mp->cable_dst[m];
            if (s >= 1u && s <= 6u && d >= 1u && d <= 6u && s != d) {
                uint32_t s0 = s - 1u, d0 = d - 1u;
                int32_t sx = 2 + (int32_t)(s0 % 3u) * 77 + 63;
                int32_t sy = 2 + (int32_t)(s0 / 3u) * 68 + 8;
                int32_t dx = 2 + (int32_t)(d0 % 3u) * 77 + 63;
                int32_t dy = 2 + (int32_t)(d0 / 3u) * 68 + 56;
                int32_t mx = (sx + dx) / 2 + ((int32_t)m - 2) * 3;
                uint16_t cc = CABLE_C[m];
                cv_line_t(sx, sy, mx, (sy + dy) / 2, cc, 2);
                cv_line_t(mx, (sy + dy) / 2, dx, dy, cc, 2);
                cv_rect(sx - 2, sy - 2, 5, 5, cc);
                cv_rect(dx - 2, dy - 2, 5, 5, cc);
            }
        }
        cv_blit(4, 82);
        return;
    }

    pat_chain_home = (fam == FAM_HOME) ? 1u : 0u;
    for (i = 0; i < 5u; i++) {
        uint32_t idx = (top + i) % total;
        uint32_t ry = 50u + i * 34u;
        uint32_t rh = 32u;
        int is_copied = (fam == FAM_HOME) && (copy_mode == 1u) && (idx == copy_trk) && ((trk_pat_slot[idx] % TRK_PAT_SLOTS) == copy_pat);
        int is_cur = !top_bar_sel && (idx == cur) && (i < total);
        int locked = (fam == FAM_HOME) && ((trk_lock >> idx) & 1u);
        int sel = is_cur || locked, on = 1;
        uint16_t rbg = is_copied ? copy_acc : ((fam == FAM_HOME && is_cur) ? acc : (sel ? white : bg));
        char lbl[16], sub[12], val[12];
        lbl[0] = sub[0] = val[0] = 0;
        if ((fam == FAM_SEQ || fam == FAM_ARP || sub_pg) && i > 0u)
            break;
        cv_begin(232, rh, rbg);
        if (i >= total) { cv_blit(4, ry); continue; }
        if (sub_pg) {
            uint32_t tr = song.sel % NTRK;
            uint32_t slot = song.load_slot % 5u;
            uint32_t st_pct = (uint32_t)(song.fx_var[tr][17u] % 95u);
            uint32_t en_pct = song.trk_trim[tr] ? song.trk_trim[tr] : 100u;
            uint32_t mode = song.fx_var[tr][18u] % 3u;
            uint32_t tool = song.fx_var[tr][19u] % 4u;
            uint32_t play_pct = song.fx_var[tr][16u] % 101u;
            int bar_sel = (song.row_cur == 0u);
            int bar_right = (song.rec_src & 2u) != 0u;
            int is_rec = (song.rec & (1u << tr)) != 0u;
            int is_arm = (song.fx_var[tr][15u] & 0x80u) != 0u;
            int is_stereo = (song.fx_var[tr][14u] & 1u) != 0u;
            if (en_pct <= st_pct) en_pct = st_pct + 5u <= 100u ? st_pct + 5u : 100u;
            cv_begin(232, rh, bg);
            if (bar_sel && !bar_right) cv_rect(0, 0, 108, rh, white);
            if (bar_sel && bar_right) cv_rect(124, 0, 108, rh, white);
            str_cpy(sub, "SMP ", sizeof sub);
            fmt_int(sub + 4, (int32_t)(slot + 1u));
            cv_text(6, 4, &AF_M, sub, (bar_sel && !bar_right) ? bg : white);
            str_cpy(val, mode == 0u ? "TRIM" : mode == 1u ? "AUTO" : "MAN", sizeof val);
            cv_text_r(226, 4, &AF_M, val, (bar_sel && bar_right) ? bg : white, (bar_sel && bar_right) ? white : bg);
            cv_blit(4, ry);

            cv_begin(232, 136, bg);
            {
                int32_t x0 = 4 + (int32_t)(st_pct * 224u / 100u);
                int32_t x1 = 4 + (int32_t)(en_pct * 224u / 100u);
                int32_t xp = 4 + (int32_t)(play_pct * 224u / 100u);
                int32_t col;
                if (x1 <= x0) x1 = x0 + 2;
                if (!bar_sel) {
                    cv_rect(2, 4, 228, 1, acc);
                    cv_rect(2, 99, 228, 1, acc);
                    cv_rect(2, 4, 1, 96, acc);
                    cv_rect(229, 4, 1, 96, acc);
                }
                if (is_stereo) {
                    cv_rect(4, 8, 224, 42, 0x1082u);
                    cv_rect(4, 56, 224, 42, 0x1082u);
                    cv_text(6, 10, &AF_S, "L", dim);
                    cv_text(6, 58, &AF_S, "R", dim);
                } else {
                    cv_rect(4, 8, 224, 90, 0x1082u);
                    cv_text(6, 10, &AF_S, "MONO", dim);
                }
                for (col = 0; col < 112; col++) {
                    int32_t x = 4 + col * 2;
                    uint32_t ph = (uint32_t)col * 7u + slot * 31u + tr * 13u;
                    int32_t env = (col < 8) ? (col * 4 + 4) : (col > 96) ? ((112 - col) * 2) : 28;
                    int32_t pk_l = (((int32_t)((ph * 37u ^ (ph >> 2)) & 31u) * env) / 32) + 2;
                    int32_t pk_r = (((int32_t)(((ph + 19u) * 53u ^ (ph >> 1)) & 31u) * env) / 32) + 2;
                    int in_trim = (x >= x0 && x <= x1);
                    uint16_t wcol = is_rec && x <= xp ? 0xF800u : (in_trim ? acc : 0x39E7u);
                    if (is_stereo) {
                        int32_t hl = clamp(pk_l * 18 / 32, 1, 19);
                        int32_t hr = clamp(pk_r * 18 / 32, 1, 19);
                        cv_rect(x, 29 - hl, 1, hl * 2, wcol);
                        cv_rect(x, 77 - hr, 1, hr * 2, wcol);
                    } else {
                        int32_t hm = clamp(pk_l * 40 / 32, 2, 42);
                        cv_rect(x, 53 - hm, 1, hm * 2, wcol);
                    }
                }
                if (mode > 0u) {
                    uint32_t s_cnt = (mode == 1u) ? 16u : (uint32_t)clamp(song.fx_var[tr][13u] ? song.fx_var[tr][13u] : 16u, 1u, 16u);
                    uint32_t s_idx;
                    for (s_idx = 0; s_idx < s_cnt; s_idx++) {
                        int32_t sx = x0 + (int32_t)((s_idx * (uint32_t)(x1 - x0)) / s_cnt);
                        int cur_sl = (s_idx == (ui.cursor % s_cnt));
                        cv_rect(sx, 8, cur_sl ? 2 : 1, 90, cur_sl ? white : dim);
                    }
                }
                cv_rect(x0, 6, 2, 94, (tool == 0u && !bar_sel) ? acc : white);
                cv_rect(x1 - 2, 6, 2, 94, (tool == 1u && !bar_sel) ? acc : white);
                cv_rect(xp, 4, 1, 98, is_rec ? 0xF800u : ((tool == 2u && !bar_sel) ? acc : white));
                {
                    char foot[28];
                    if (is_rec) str_cpy(foot, "REC LIVE", sizeof foot);
                    else if (is_arm) str_cpy(foot, "ARMED: AUDIO / PLAY", sizeof foot);
                    else if (tool == 0u) {
                        str_cpy(foot, "TRIM START ", sizeof foot);
                        fmt_int(foot + str_len(foot), (int32_t)st_pct);
                        str_cpy(foot + str_len(foot), "%", 2);
                    } else if (tool == 1u) {
                        str_cpy(foot, "TRIM END ", sizeof foot);
                        fmt_int(foot + str_len(foot), (int32_t)en_pct);
                        str_cpy(foot + str_len(foot), "%", 2);
                    } else if (tool == 2u) {
                        str_cpy(foot, "PLAYHEAD ", sizeof foot);
                        fmt_int(foot + str_len(foot), (int32_t)play_pct);
                        str_cpy(foot + str_len(foot), "%", 2);
                    } else {
                        uint32_t s_cnt = (mode == 1u) ? 16u : (uint32_t)clamp(song.fx_var[tr][13u] ? song.fx_var[tr][13u] : 16u, 1u, 16u);
                        str_cpy(foot, mode == 2u ? "MAN CHOP " : "AUTO CHOP ", sizeof foot);
                        fmt_int(foot + str_len(foot), (int32_t)((ui.cursor % s_cnt) + 1u));
                        str_cpy(foot + str_len(foot), "/", 2);
                        fmt_int(foot + str_len(foot), (int32_t)s_cnt);
                    }
                    cv_text(6, 106, &AF_S, foot, is_rec ? 0xF800u : (is_arm ? white : acc));
                }
            }
            cv_blit(4, 84);
            continue;
        } else if (fam == FAM_HOME) {
            const track_t *t = &trk[idx];
            int muted = t->p[P_MUTE] != 0;
            int at_cur = (idx == cur) && (i < total);
            uint16_t base_bg = is_copied ? copy_acc : (locked ? white : bg);
            uint16_t row_fg = is_copied ? acc_fg : (locked ? bg : white);
            uint16_t trk_fg = at_cur ? acc_fg : (muted ? dim : row_fg);
            uint16_t fg = muted ? dim : row_fg;
            rbg = base_bg;
            cv_rect(0, 0, 232, rh, base_bg);
            if (at_cur) cv_rect(0, 1, 50, 23, acc);
            lbl[0] = 'T'; lbl[1] = 'R'; lbl[2] = 'K'; lbl[3] = ' '; lbl[4] = (char)('1' + idx); lbl[5] = 0;
            cv_text(2, 4, &AF_M, lbl, trk_fg);
            if ((idx == cur) && ui.msg_t && ui.msg[0]) {
                str_cpy(sub, ui.msg, sizeof sub);
                audilune_caps(sub);
            } else {
                sound_name(t, sub);
                audilune_unique_preset(t, sub);
            }
            {
                char fit[16];
                text_fit(fit, sizeof fit, sub[0] ? sub : "---", &AF_M, 102);
                cv_text_in(54, 4, 104, &AF_M, fit, fg, base_bg);
            }
            if (muted) cv_text_r(232, 4, &AF_M, "MUTE", dim, base_bg);
            else {
                int32_t pct = (int32_t)trk_level(idx) * 100 / 127;
                int32_t vw;
                fmt_int(val, pct);
                str_cpy(val + str_len(val), "%", 2);
                vw = text_w(&AF_M, val);
                cv_text_r(232 - vw - 3, 6, &AF_S, "VOL", row_fg, base_bg);
                cv_text_r(232, 4, &AF_M, val, row_fg, base_bg);
            }
            cv_rect(0, 26, 232, 4, (locked || at_cur) ? 0xCE59u : 0x18E3u);
            {
                uint32_t len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);


                uint32_t pos = song.playing ? ((t->seq_idx % len) + 1u) * 232u / len : 0u;
                if (pos) cv_rect(0, 26, (int32_t)pos, 4, muted ? dim : (sel ? bg : acc));
            }
        } else if (fam == FAM_SEQ || fam == FAM_ARP) {
            uint32_t tr = song.sel % NTRK;
            const track_t *t = &trk[tr];
            uint32_t len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);
            int bar_sel = (song.row_cur == 0u);
            int bar_right = (song.rec_src & 2u) != 0u;
            cv_begin(232, rh, bg);
            if (bar_sel && !bar_right) cv_rect(60, 0, 82, rh, white);
            if (bar_sel && bar_right) cv_rect(146, 0, 86, rh, white);
            lbl[0] = 'T'; lbl[1] = 'R'; lbl[2] = 'K'; lbl[3] = ' '; lbl[4] = (char)('1' + tr); lbl[5] = 0;
            cv_text(0, 4, &AF_M, lbl, white);

            if (bar_sel && ui.msg_t && ui.msg[0]) {
                str_cpy(sub, ui.msg, sizeof sub);
            } else if (fam == FAM_ARP) {
                sub[0] = 'V';
                sub[1] = (char)('1' + (song.fx_var[tr][16u] & 3u));
                sub[2] = 0;
            } else {
                str_cpy(sub, N_DIV[t->p[P_SDIV] % 10], sizeof sub);
            }
            audilune_caps(sub);
            cv_text_in(62, 4, 78, &AF_M, sub, (bar_sel && !bar_right) ? bg : white, (bar_sel && !bar_right) ? white : bg);
            if (fam == FAM_SEQ) {

                str_cpy(val, "LEN ", sizeof val);
                fmt_int(val + 4, (int32_t)len);
            } else {
                uint32_t am = (uint32_t)t->p[P_AMODE] % 8u;
                str_cpy(val, am == 7u ? "NEG HARM" : !am ? "OFF" : str_eq(N_AMODE[am], "CHORD") ? "ARPHORD" : N_AMODE[am], sizeof val);
                audilune_caps(val);
            }
            cv_text_r(228, 4, &AF_M, val, (bar_sel && bar_right) ? bg : white, (bar_sel && bar_right) ? white : bg);
            cv_blit(4, ry);
            if (fam == FAM_SEQ && drum_track(t)) {
                uint32_t cur_s = ui.cursor % len;
                uint32_t base_bar = (cur_s / 16u) * 16u;
                uint32_t r_idx, c_idx;

                {
                    static uint16_t ghost_mask;
                    static uint8_t ghost_bar = 0xFFu;
                    uint8_t cur_bar = (uint8_t)(base_bar >> 4);
                    if (cur_bar != ghost_bar || !song.playing) {
                        ghost_bar = cur_bar;
                        ghost_mask = 0u;
                    }
                    if (song.playing && fm1_in.notes) {
                        uint32_t ps = t->seq_idx % len;
                        if ((ps >> 4) == cur_bar)
                            ghost_mask |= (uint16_t)(1u << (ps & 15u));
                    }
                    cv_begin(232, 136, bg);
                    for (r_idx = 0; r_idx < DV_NLANE; r_idx++) {
                        int32_t gy = 2 + (int32_t)r_idx * 16;
                        int lane_sel = !bar_sel && (r_idx == (ui.lane % DV_NLANE));
                        if (lane_sel)
                            cv_rect(0, gy - 1, 20, 13, white);
                        cv_text(1, gy - 1, &AF_S, drum_lane_abbr(t, r_idx), lane_sel ? bg : white);
                        for (c_idx = 0; c_idx < 16u; c_idx++) {
                            uint32_t si = base_bar + c_idx;
                            int32_t gx = 22 + (int32_t)c_idx * 13;
                            int hit = 0, is_cur = 0, is_play = 0, ghost = 0;
                            if (si < len) {
                                const step_t *st = &seq_steps(t)[si];
                                hit = ((step_lanes(st) >> r_idx) & 1u) != 0u;
                                is_cur = !bar_sel && lane_sel && (si == cur_s);
                                is_play = song.playing && (si == (t->seq_idx % len));
                                ghost = !hit && lane_sel && ((ghost_mask >> c_idx) & 1u);
                            }
                            cv_rect(gx, gy, 10, 11, hit ? acc : (ghost ? 0x4B56u : (si < len ? 0x2104u : 0x1082u)));
                            if (is_play)
                                cv_rect(gx + 3, gy + 3, 4, 5, white);

                            if (is_cur || (si < 32u && ((save_grid_mask >> si) & 1u))) {
                                cv_rect(gx, gy, 10, 1, white);
                                cv_rect(gx, gy + 10, 10, 1, white);

                            cv_rect(gx, gy, 1, 11, white);
                            cv_rect(gx + 9, gy, 1, 11, white);
                        }
                    }
                }
                cv_blit(4, 84);
                }
            } else {
                uint32_t rows = (len + 15u) / 16u, r_idx, c_idx;
                if (rows > 8u) rows = 8u;
                cv_begin(232, 136, bg);

                for (r_idx = 0; r_idx < rows; r_idx++) {
                    int32_t gy = 4 + (int32_t)r_idx * 16;
                    for (c_idx = 0; c_idx < 16u; c_idx++) {
                        uint32_t si = r_idx * 16u + c_idx;
                        int32_t gx = (int32_t)c_idx * 14 + (int32_t)(c_idx / 2u);
                        int hit = 0, is_cur = 0, is_play = 0, is_cp = 0;
                        if (si < len) {
                            const step_t *st = &seq_steps(t)[si];
                            hit = step_on(st) || (fam == FAM_ARP && t->arp_note && si == (t->seq_idx % len));
                            is_cur = !bar_sel && (si == (ui.cursor % len));
                            is_play = song.playing && (si == (t->seq_idx % len));
                            is_cp = (copy_mode == 2u) && (tr == copy_trk) && (si == copy_step);
                        }
                        cv_rect(gx, gy, 11, 11, is_cp ? copy_acc : (hit ? acc : (si < len ? 0x2104u : 0x1082u)));
                        if (is_play)
                            cv_rect(gx + 3, gy + 3, 5, 5, white);
                        if (is_cur || is_cp || (si < 32u && ((save_grid_mask >> si) & 1u))) {
                            cv_rect(gx, gy, 11, 1, white);
                            cv_rect(gx, gy + 10, 11, 1, white);
                            cv_rect(gx, gy, 1, 11, white);
                            cv_rect(gx + 10, gy, 1, 11, white);
                        }
                    }

                }
                cv_blit(4, 84);
            }
            continue;

        } else {
            uint16_t fg = on ? (sel ? bg : white) : dim;
            char left[28];
            if (fam == FAM_FX || fam == FAM_ENV || fam == FAM_LFO) audilune_fx_env_lfo_row(fam, idx, lbl, sub, val, &on);
            else audilune_edit_save_glo_row(fam, idx, lbl, sub, val, &on);
            audilune_caps(lbl); audilune_caps(sub); audilune_caps(val);
            fg = on ? (sel ? bg : white) : dim;
            str_cpy(left, lbl, sizeof left);
            if (fam == FAM_FX && sub[0]) {
                uint32_t ll = str_len(left);
                if (ll + 2u < sizeof left) {
                    left[ll] = ' ';
                    str_cpy(left + ll + 1u, sub, sizeof left - ll - 1u);

                }
            }
            cv_text(0, 10, &AF_M, left, fg);
            cv_text_r(232, 10, &AF_M, val, fg, rbg);
        }
        cv_blit(4, ry);
    }
    {
        int32_t pct = clamp(((int32_t)song.batt_raw - 500) * 100 / 120, 0, 100);
        char bpml[16];

        const int32_t bx = 208, by = 4, bw = 24, bh = 12, iw = 20, ih = 8;
        int32_t fw = (iw * pct + 50) / 100, row;
        uint16_t fill = pct <= 10 ? (((ui.frame >> 4) & 1u) ? white : bg) : acc;
        str_cpy(bpml, "BPM ", sizeof bpml);
        fmt_int(bpml + 4, song.g[G_BPM]);
        cv_begin(240, 20, bg);
        cv_text(6, 0, &AF_M, bpml, white);
        cv_rect(bx, by, bw, 1, white);

        cv_rect(bx, by + bh - 1, bw, 1, white);
        cv_rect(bx, by, 1, bh, white);
        cv_rect(bx + bw - 1, by, 1, bh, white);
        cv_rect(bx + bw, by + 3, 2, 6, white);
        if (fw > 0 && fill != bg) {
            for (row = 0; row < ih; row++) {
                int32_t slant = (ih - 1 - row) / 3;
                int32_t rw = fw + slant;
                if (rw > iw) rw = iw;
                cv_rect(bx + 2, by + 2 + row, rw, 1, fill);
            }
        }
        cv_blit(0, 220);
    }
}


static void ui_draw_page(uint32_t counting);


static void ui_draw(void)
{
    static uint8_t counting;
    style_apply();




    ui.frame++;


    if (counting != (uint8_t)seq_counting()) {          /* a count-in began or ended: the page drawn again after it */
        counting = (uint8_t)seq_counting();
        ui.force = 1;
    }
    if (!scr_frame())                                   /* MENU > SCREEN OFF: dark (or waking), nothing drawn */
        return;
    ui_draw_page(counting);
    scr_shown();
}
static void ui_draw_page(uint32_t counting)
{
    if (ui.uboot) {
        draw_uboot();
        draw_head();
        return;
    }
    if (ui.menu) {
        draw_menu();
        ui.force = 0;
        return;
    }
    if (counting && !ui.confirm && !name_on()) {        /* the count-in: over the page (and a layer) */
        draw_countin();
        draw_head();
        return;
    }
    if (ui.confirm) {                                   /* the OCT- / OCT+ dialog */
        if (ui.force) {
            draw_confirm();
            ui.force = 0;
        }
        draw_head();                                    /* recording remains visible over confirmations */
        return;
    }
    if (name_on()) {                                    /* NAME: a user preset's or a project's (ui_name.c) */
        name_draw();
        return;
    }
    if (ui.layer) {                                     /* a layer's map over the page (ui_layer.c) */
        if (ui.force)
            draw_frame();
        draw_head();
        draw_layer();
        if (ui.msg_t && !--ui.msg_t && ui.msg2[0]) {
            str_cpy(ui.msg, ui.msg2, sizeof ui.msg);
            ui.msg2[0] = 0;
            ui.msg_t = 60;
        }
        if (ui.hot_t)
            ui.hot_t--;
        if (ui.bpm_t)
            ui.bpm_t--;
        ui.force = 0;
        return;
    }
    if (!ui.uboot) {
        uint16_t acc = audilune_accent();
        if (theme_picker) {
            uint32_t r, c;
            lcd_fill(0, 0, 240, 240, 0x0000u);
            for (r = 0; r < 16u; r++) {
                cv_begin(221, 11, 0x0000u);
                for (c = 0; c < 16u; c++) {
                    uint32_t idx = (r << 4) | c;
                    int32_t x = (int32_t)(c * 14u);
                    cv_rect(x, 0, 11, 11, audilune_hsv565(idx));
                    if (idx == (uint32_t)song.theme) {
                        cv_rect(x, 0, 11, 1, 0xFFFFu);
                        cv_rect(x, 10, 11, 1, 0xFFFFu);
                        cv_rect(x, 0, 1, 11, 0xFFFFu);
                        cv_rect(x + 10, 0, 1, 11, 0xFFFFu);
                    }
                }
                cv_blit(9, 9 + r * 14u);
            }
        } else if (song.rec_src & 0x80u) {
            const uint16_t bg = 0x0000u, white = 0xFFFFu, dim = 0x52AAu;
            uint32_t tr = song.sel % NTRK;
            uint32_t is_ext = song.rec_src & 1u;
            uint32_t is_chop = (song.rec_src >> 1) & 1u;
            uint32_t smp_slot = ((song.rec_src >> 4) & 7u) + 1u;
            int bar_sel = (song.row_cur == 0u);
            uint16_t bar_bg = bar_sel ? white : bg, tfg = bar_sel ? bg : white;
            char s_mid[10];
            if (audilune_last_view != 0xFDu) {
                lcd_fill(0, 0, 240, 240, bg);
                audilune_last_view = 0xFDu;
            }
            audilune_header("SAMPLE", acc);
            cv_begin(232, 34, bar_bg);
            cv_text(4, 8, &AF_M, is_ext ? "EXTERNAL" : "INTERNAL", tfg);
            str_cpy(s_mid, "SMP 1", sizeof s_mid);
            s_mid[4] = (char)('0' + smp_slot);
            cv_text_in(88, 8, 56, &AF_M, s_mid, bar_sel ? bg : acc, bar_bg);
            cv_text_r(228, 8, &AF_M, is_chop ? "CHOP" : "TRIM", tfg, bar_bg);
            if (!bar_sel) {
                cv_rect(0, 0, 232, 1, acc);
                cv_rect(0, 33, 232, 1, acc);
                cv_rect(0, 0, 1, 34, acc);
                cv_rect(231, 0, 1, 34, acc);
            }
            cv_blit(4, 50);
            cv_begin(232, 130, bg);
            if (!is_chop) {
                uint32_t st_pct = (uint32_t)(song.fx_var[tr][17u] % 95u);
                uint32_t en_pct = song.trk_trim[tr] ? song.trk_trim[tr] : 100u;
                int edit_end = (song.fx_var[tr][19u] & 2u) != 0u;
                int32_t x0, x1;
                char b0[8], b1[8];
                if (en_pct <= st_pct) en_pct = st_pct + 5u <= 100u ? st_pct + 5u : 100u;
                x0 = 4 + (int32_t)(st_pct * 224u / 100u);
                x1 = 4 + (int32_t)(en_pct * 224u / 100u);
                if (x1 <= x0) x1 = x0 + 2;
                cv_rect(4, 16, 224, 72, 0x18E3u);
                cv_rect(x0, 16, x1 - x0, 72, acc);
                cv_rect(x0, 12, 2, 80, (!bar_sel && !edit_end) ? white : acc);
                cv_rect(x1 - 2, 12, 2, 80, (!bar_sel && edit_end) ? white : acc);
                fmt_int(b0, (int32_t)st_pct); str_cpy(b0 + str_len(b0), "%", 2);
                fmt_int(b1, (int32_t)en_pct); str_cpy(b1 + str_len(b1), "%", 2);
                cv_text(6, 98, &AF_S, b0, (!bar_sel && !edit_end) ? white : dim);
                cv_text_r(226, 98, &AF_S, b1, (!bar_sel && edit_end) ? white : dim, bg);
            } else {
                uint32_t chop_n = song.fx_var[tr][18u] == 1u ? 8u : song.fx_var[tr][18u] == 2u ? 16u : 4u;
                int manual_chop = (song.fx_var[tr][19u] & 1u) != 0u;
                uint32_t s_idx;
                for (s_idx = 0; s_idx < 16u; s_idx++) {
                    int32_t sx = 4 + (int32_t)s_idx * 14;
                    int active = s_idx < chop_n;
                    int cur_sl = !bar_sel && (s_idx == (ui.cursor % chop_n));
                    cv_rect(sx, 20, 12, 64, active ? (cur_sl ? white : acc) : 0x2104u);
                }
                cv_text(6, 98, &AF_S, manual_chop ? "KEYS: DROP CHOP" : "SELECT: CHOP COUNT", white);
            }
            cv_blit(4, 88);
            {
                int32_t pct = clamp(((int32_t)song.batt_raw - 500) * 100 / 120, 0, 100);
                char bpml[16];
                const int32_t bx = 208, by = 4, bw = 24, bh = 12, iw = 20, ih = 8;
                int32_t fw = (iw * pct + 50) / 100, row;
                uint16_t fill = pct <= 10 ? (((ui.frame >> 4) & 1u) ? white : bg) : acc;
                str_cpy(bpml, "BPM ", sizeof bpml);
                fmt_int(bpml + 4, song.g[G_BPM]);
                cv_begin(240, 20, bg);
                cv_text(6, 0, &AF_M, bpml, white);
                cv_rect(bx, by, bw, 1, white);
                cv_rect(bx, by + bh - 1, bw, 1, white);
                cv_rect(bx, by, 1, bh, white);
                cv_rect(bx + bw - 1, by, 1, bh, white);
                cv_rect(bx + bw, by + 3, 2, 6, white);
                if (fw > 0 && fill != bg) {
                    for (row = 0; row < ih; row++) {
                        int32_t slant = (ih - 1 - row) / 3;
                        int32_t rw = fw + slant;
                        if (rw > iw) rw = iw;
                        cv_rect(bx + 2, by + 2 + row, rw, 1, fill);
                    }
                }
                cv_blit(0, 220);
            }
        } else if (song.vis_active) audilune_draw_vis(acc);
        else audilune_draw_5row(acc);
        if (ui.msg_t && !--ui.msg_t && ui.msg2[0]) {
            str_cpy(ui.msg, ui.msg2, sizeof ui.msg);
            ui.msg2[0] = 0;
            ui.msg_t = 60;
        }
        if (ui.bpm_t) ui.bpm_t--;

        if (ui.hot_t) ui.hot_t--;
        if (ui.help_t) ui.help_t--;
        ui.force = 0;
        return;

    }
    if (ui.home) {
        const uint16_t bg = 0x0000u, white = 0xFFFFu, dim = 0x52AAu, teal = 0x073Au;
        char hdr[16];
        uint32_t i;

        if (ui.force)
            lcd_fill(0, 0, 240, 240, bg);
        cv_begin(240, 24, bg);
        fmt_int(hdr, song.g[G_BPM]);
        cv_text(6, 4, &AF_M, hdr, white);
        if (song.rec)
            cv_text(52, 6, &AF_S, "REC", T_REC);
        cv_text_in(0, 4, 240, &AF_M, "TRACKS", teal, bg);
        hdr[0] = 'P'; hdr[1] = 'A'; hdr[2] = 'T'; hdr[3] = ' ';
        hdr[4] = (char)('A' + ((pat_from[song.sel % NTRK] ? pat_from[song.sel % NTRK] - 1u : 0u) % 5u));
        hdr[5] = 0;
        cv_text_r(234, 4, &AF_M, hdr, white, bg);
        cv_rect(0, 23, 240, 1, teal);
        cv_blit(0, 0);
        for (i = 0; i < NTRK; i++) {
            const track_t *t = &trk[i];
            int sel = (i == (song.sel % NTRK));
            int muted = t->p[P_MUTE] != 0;
            uint16_t fg = muted ? dim : white;
            uint32_t ry = 27u + i * 42u;
            char trk_lbl[8], snd_lbl[16], vol_lbl[8];
            cv_begin(232, 39, bg);
            if (sel) {
                cv_rect(0, 0, 232, 1, teal);
                cv_rect(0, 38, 232, 1, teal);
                cv_rect(0, 0, 1, 39, teal);
                cv_rect(231, 0, 1, 39, teal);
            }
            trk_lbl[0] = 'T'; trk_lbl[1] = 'R'; trk_lbl[2] = 'K'; trk_lbl[3] = ' ';
            trk_lbl[4] = (char)('1' + i); trk_lbl[5] = 0;
            cv_text(6, 5, &AF_M, trk_lbl, sel ? teal : fg);
            sound_name(t, snd_lbl);

            if (!snd_lbl[0])
                str_cpy(snd_lbl, "---", sizeof snd_lbl);
            cv_text_fit(62, 5, &AF_M, snd_lbl, fg, bg, 114);
            if (muted) {
                cv_text_r(226, 7, &AF_S, "MUTE", dim, bg);
            } else {
                fmt_int(vol_lbl, (int32_t)trk_level(i));
                cv_text_r(226, 7, &AF_S, vol_lbl, sel ? teal : dim, bg);
            }
            cv_rect(6, 27, 220, 4, 0x18E3u);
            {
                uint32_t len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);
                uint32_t pos = song.playing ? ((t->seq_idx % len) + 1u) * 220u / len : 0u;
                if (pos)
                    cv_rect(6, 27, (int32_t)pos, 4, muted ? dim : teal);
            }
            cv_blit(4, ry);
        }
        if (ui.msg_t && !--ui.msg_t && ui.msg2[0]) {
            str_cpy(ui.msg, ui.msg2, sizeof ui.msg);
            ui.msg2[0] = 0;
            ui.msg_t = 60;
        }
        if (ui.bpm_t)
            ui.bpm_t--;
        if (ui.hot_t)
            ui.hot_t--;
        if (ui.help_t)
            ui.help_t--;
        ui.force = 0;
        return;
    }
    if (!ui.home && !page_visible(ui.page)) {          /* an OP page of a track that is not DIGITAL (without
                                                         * FELUCCA_FM4: any track): EDIT 1 */
        ui.page = (uint8_t)page_first(FAM_EDIT);
        page_entered();
    }
    cursor_fix();
    if (ui.force)
        draw_frame();
    felucca_dbg.stage = 3;
    draw_head();
    felucca_dbg.stage = 4;
    draw_columns();
    felucca_dbg.stage = 5;
    draw_graph();
    if (ui.msg_t && !--ui.msg_t && ui.msg2[0]) {     /* the second message (ui_notices) */
        str_cpy(ui.msg, ui.msg2, sizeof ui.msg);
        ui.msg2[0] = 0;
        ui.msg_t = 60;
    }
    if (ui.bpm_t)
        ui.bpm_t--;
    if (ui.hot_t)
        ui.hot_t--;
    if (ui.help_t)
        ui.help_t--;
    felucca_dbg.stage = 6;
    draw_foot();
    ui.force = 0;
}

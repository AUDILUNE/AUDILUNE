/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
 * AUDILUNE branch modifications: David MacArthur (in collaboration with Gemini) */
/* Keyboard, scale, arpeggiator, sequencer and transport.

 * Everything here runs in the audio ISR, once per CTL-sample block, and
 * ends in trk_note_on / trk_note_off: engines never see where a note came from.
 * Four tracks, one transport: every track's pattern loops on its own LEN / DIV /
 * SWING / GATE (polymeter). The keys play the selected track; MIDI IN by MENU > MIDI > MIDI IN (G_ROUTE):
 * CH1-4 (0) channels 1..4 play parts 1..4, channels 5..16 are ignored (midi_control.c midi_event); SEL (1)
 * every channel the selected track; 1.2: CH5-8, CH9-12, CH13-16 as CH1-4 on those four channels (midi_base). Their CC1 (mod wheel), CC11 (expression) and channel aftertouch go to
 * the same track's modulation matrix (mod.c; the selected track: the one selected then).
 * A note into an armed track (song.rec) while
 * the transport runs is recorded into its pattern, quantised to its (swung) steps, with its
 * held length as TIE steps (rec_note, rec_hold, rec_release). With the ARP on, the notes the arp
 * plays are recorded, not the keys held (what plays back is what was heard). A key or MIDI note plays a
 * chord when the track's CHRD is on (chord.c): its notes go through the same input as so many keys. */
static const uint16_t SCALE_MASK[] = {
    0xFFF,                                   /* 0: CHR */
    (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 11),   /* 1: MAJ */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10),   /* 2: MIN */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 10),   /* 3: DOR */
    (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 10),   /* 4: MIX */
    (1 << 0) | (1 << 2) | (1 << 4) | (1 << 7) | (1 << 9),                          /* 5: PEN */
    (1 << 0) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 10),                         /* 6: MPEN */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 11),   /* 7: HARM */
    (1 << 0) | (1 << 1) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10),   /* 8: PHRY */
    (1 << 0) | (1 << 2) | (1 << 4) | (1 << 6) | (1 << 7) | (1 << 9) | (1 << 11),   /* 9: LYD */
    (1 << 0) | (1 << 1) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 8) | (1 << 10),   /* 10: LOC */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 11),   /* 11: MEL (ascending) */
    (1 << 0) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 7) | (1 << 10),              /* 12: BLUES (minor) */
    (1 << 0) | (1 << 2) | (1 << 4) | (1 << 6) | (1 << 8) | (1 << 10),              /* 13: WHOLE */
    (1 << 0) | (1 << 1) | (1 << 3) | (1 << 4) | (1 << 6) | (1 << 7) | (1 << 9) | (1 << 10), /* 14: DIMHW */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 8) | (1 << 9) | (1 << 11), /* 15: DIMWH */
    (1 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10),   /* 16: PHRYDOM */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 6) | (1 << 7) | (1 << 8) | (1 << 11),   /* 17: HUNGMIN */
    (1 << 0) | (1 << 1) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 11),   /* 18: DBLHARM */
    (1 << 0) | (1 << 2) | (1 << 3) | (1 << 7) | (1 << 8),                          /* 19: HIRAJOS */
    (1 << 0) | (1 << 1) | (1 << 5) | (1 << 7) | (1 << 10),                         /* 20: IN_SEN */
    (1 << 0) | (1 << 1) | (1 << 4) | (1 << 6) | (1 << 8) | (1 << 10) | (1 << 11),  /* 21: ENIGMA */
};

#define KB_SILENT 255u
static uint32_t kb_prev;

static volatile uint8_t kb_boot_hold;    /* #137: set from power-on to the end of the splash (main.c): the keys sound nothing,
                                          * and one held across its end stays silent until it is let go and pressed again */
static uint8_t kb_note[27], kb_trk[27];  /* per key: the note it started and on which track */
static uint8_t in_key;                   /* the key (+ 1) whose notes go into input_on now (key_on), 0: none (MIDI IN) */
static uint8_t kb_vel = 100;             /* 1.5.6 (#84): the keys' velocity (MENU > SELECT VEL, ui_input.c sel_play) */
/* #191: where each track's held[i] came from, so the arp maps it again as it plays (arp_list: TRN, ROOT, SCALE, QNT as
 * they are now). held_key: the key + 1 (bits 0..4) and the octave buttons then + 3 (bits 5..7); 0: not a key's own
 * mapping (MIDI IN, the DRUM grid, an engine's own key map), held[i] plays as it is. held_dt: held[i] above the key's
 * note (a CHRD chord's other notes). Out of track_t: its size stays as the audio ISR's trk[] indexing wants it */
static uint8_t held_key[NTRK][16];
static int8_t held_dt[NTRK][16];
static volatile uint8_t kb_asleep;       /* MENU > SCREEN OFF (ui.c): the screen dark or waking, a key pressed now only
                                          * wakes it (silent, no layer, its release nothing) */
static uint8_t last_note = 60;
static volatile uint8_t transport_req;   /* 1 start, 2 stop, 3 restart (from the UI) */
static volatile uint8_t step_record_mask; /* transient per-track STEP REC; never live-write at the playhead */
static volatile uint8_t panic_req;       /* bit per track: release every sounding note (preset / engine change) */
static volatile uint8_t clock_lost;      /* 1.8: an external clock (G_CLOCK 1 USB, 2 TRS) stopped coming: the play
                                          * stopped (the UI says so) */
static volatile uint8_t midi_hint;       /* MIDI IN played track n - 1, which is not the selected one (the UI says so) */
static volatile uint8_t midi_seen;       /* 1.5.5 (#208): bit per track, a MIDI IN note-on played it since the UI last
                                          * looked (ui_input.c midi_follow: the track's light, AUTO SELECT;
                                          * ui.c scr_input: MENU > MIDI > SCREEN WAKE +MIDI) */

static uint32_t trk_index(const track_t *t) { return (uint32_t)(t - trk); }

/* MENU > MIDI > MIDI IN (G_ROUTE, up to 1.1.5 GLO > SYSTEM ROUT): the first channel (0..15) of the block of four that
 * plays tracks 1..4, -1 with SEL, -2 with TRACK (each track its own: song.mch). Stored
 * 0 CH1-4, 1 SEL, then (1.2, Discussion #143) 2 CH5-8, 3 CH9-12, 4 CH13-16, (1.5.5, #202) 5 TRACK */
static int32_t midi_base(void)
{
    uint32_t r = (uint32_t)song.g[G_ROUTE];
    return r == ROUTE_SEL ? -1 : r == ROUTE_TRACK ? -2 : r ? (int32_t)(r - 1u) * 4 : 0;
}
/* MIDI channel 0..15 of track i (keys -> MIDI out): its channel in ROUT's block (SEL, CH1-4: 1..4); TRACK its own (OMNI,
 * OFF: as CH1-4) */
static uint32_t trk_midi_ch(uint32_t i)
{
    int32_t b = midi_base();
    if (b == -2)
        return mch_get(i) < 16u ? mch_get(i) : i % NTRK;
    return (b > 0 ? (uint32_t)b : 0u) + i % NTRK;
}

static int drum_track(const track_t *t) { return ENGINES[eng_idx(t->eng_req)] == &ENG_DRUM; }

/* the 27 keys from F: black or white, and the key's place among the keys of its colour (white 0..15, black
 * 0..10). The DRUM grid: white keys are steps, black keys 1..8 lanes, 9 ACC, 10 / 11 the page */
static int key_black(uint32_t k) { return (int)((0x54Au >> ((k + 5u) % 12u)) & 1u); }
static uint32_t key_place(uint32_t k)
{
    uint32_t i, n = 0;
    for (i = 0; i < k; i++)
        n += (uint32_t)(key_black(i) == key_black(k));
    return n;
}
enum { GK_ACC = NLANE, GK_PGDN, GK_PGUP };       /* black keys 9..11 on the grid */
/* the DRUM grid: key k's lane note (black keys 1..8), KB_SILENT for the rest. Out of line (1.5): called from the audio
 * ISR's key loop only on a key change; inlined there, its % 12 and key_place's loop sat in the ISR's static cost
 * (tests/target_budget.py) for a path that runs once per key press */
static __attribute__((noinline)) uint8_t grid_key_note(uint32_t k)
{
    return key_black(k) && key_place(k) < NLANE ? DRUM_LANE_NOTE[key_place(k)] : KB_SILENT;
}
/* GLO > SONG (song.grid 3): key k's slot, the white keys A3 B3 C4 D4 (white places 2..5: keys 4 6 7 9 from F) A..D; -1 = a
 * key that plays. A table, not key_place (a loop); the audio ISR's key loop reads SONG_KEYS, the same keys */
#define SONG_KEYS (1u << 4 | 1u << 6 | 1u << 7 | 1u << 9)
static int32_t song_key(uint32_t k)
{
    static const int8_t S[10] = {-1, -1, -1, -1, 0, -1, 1, 2, -1, 3};
    return k < 10u ? S[k] : -1;
}

static uint32_t scale_mask(const track_t *t)
{
    return SCALE_MASK[clamp(t->p[P_SCALE], 0, sizeof SCALE_MASK / sizeof SCALE_MASK[0] - 1)];
}

/* note n moved down onto the track's scale (ROOT, SCALE): QNT SNAP's keys and QNT SEQ's sequenced notes */
static int32_t scale_snap(const track_t *t, int32_t n)
{
    uint32_t mask = scale_mask(t), guard = 12;
    while (guard-- && !((mask >> (uint32_t)((n - t->p[P_ROOT] + 120) % 12)) & 1u))
        n--;
    return n;
}

enum { QN_OFF, QN_SNAP, QN_WHITE, QN_SEQ, QN_SEQT };   /* P_QUANT (SEQ+T, 1.5.6 #218: appended; older firmware loads SEQ) */

/* the engine's own key map (DRUM's GM map, slices) for key k, -1 none */
static int32_t kb_engine(const track_t *t, uint32_t k)
{
    const engine_t *e = ENGINES[eng_idx(t->eng_req)];   /* (the engine it switches to) */
    return e->keys ? e->keys(t, k) : -1;
}

/* key k's note with the octave buttons at oct: QNT, ROOT, SCALE, TRN (KB_SILENT: a black key under WHITE). The keys
 * (kb_map) and the arp's latched keys (arp_list, #191: as the keys play now, the octave they were pressed in) */
static uint32_t kb_pitch(const track_t *t, uint32_t k, int32_t oct)
{
    static const int8_t DEGREE[12] = {0, -1, 1, -1, 2, 3, -1, 4, -1, 5, -1, 6};
    int32_t n = 53 + (int32_t)k;
    if (t->p[P_QUANT] == QN_SNAP || t->p[P_QUANT] >= QN_SEQ)   /* SNAP (and SEQ, SEQ+T): every key, rounded down */
        return (uint32_t)clamp(scale_snap(t, n + 12 * oct + t->p[P_TRANS]), 0, 127);
    if (t->p[P_QUANT] == QN_WHITE) {                    /* WHITE: white keys walk the scale, black keys are silent */
        uint32_t mask = scale_mask(t), i;
        int32_t count = 0, degree = DEGREE[n % 12], wo;
        if (degree < 0)
            return KB_SILENT;
        /* C4 is the root. Walk scale degrees on successive white keys, including
         * below C4; scales with 5, 6, 8 or 12 notes still have no duplicated degrees. */
        degree += (n / 12 - 5) * 7;
        for (i = 0; i < 12u; i++)
            count += (mask >> i) & 1u;
        wo = degree / count;
        degree %= count;
        if (degree < 0) {
            degree += count;
            wo--;
        }
        for (i = 0; i < 12u; i++)
            if ((mask >> i) & 1u) {
                if (!degree)
                    break;
                degree--;
            }
        n = 60 + t->p[P_ROOT] + 12 * wo + (int32_t)i;
    }
    return (uint32_t)clamp(n + 12 * oct + t->p[P_TRANS], 0, 127);
}

static uint32_t kb_map(const track_t *t, uint32_t k)
{
    int32_t n;
    if (drum_track(t))
        return key_black(k) ? KB_SILENT : DRUM_LANE_NOTE[key_place(k) % NLANE];
    n = song.grid == 4u ? -1 : kb_engine(t, k);
    return n >= 0 ? (uint32_t)n : kb_pitch(t, k, song.octave);
}

#include "chord.c"

/* ------------------------------------------------------------- arp --- */
static void arp_add(track_t *t, uint32_t note)
{
    uint32_t i, k = in_key - 1u;
    if (t->p[P_AHOLD] && t->arp_phys == 0u)
        t->nheld = 0;                               /* new chord replaces the latched one */
    t->arp_phys++;                                  /* every key-down: arp_remove counts every key-up */
    for (i = 0; i < t->nheld; i++)
        if (t->held[i] == note)
            return;                                 /* repeated note-on: not a new note */
    if (t->nheld < 16u) {
        /* #191: a key the track's scale keyboard maps (not the DRUM grid, not an engine's own map) is kept as that
         * key, so TRN, ROOT, SCALE and QNT reach the notes the arp holds (arp_list); the octave stays the one it was


         * pressed in. Anything else (MIDI IN) plays as it came, as before */
        uint8_t *hk = held_key[trk_index(t)];
        hk[t->nheld] = in_key && song.grid != 1u && kb_engine(t, k) < 0
                           ? (uint8_t)(in_key | (uint32_t)(song.octave + 3) << 5) : 0u;
        held_dt[trk_index(t)][t->nheld] = (int8_t)(hk[t->nheld] ? (int32_t)note - kb_note[k] : 0);
        t->held[t->nheld++] = (uint8_t)note;
    }
    if (t->nheld == 1u) {
        t->arp_pos = 0xFFFFFFF;                     /* fire on this block */
        t->arp_idx = 0xFFFFFFFFu;
    }
}

static void arp_remove(track_t *t, uint32_t note)
{
    uint32_t i, k = 0;
    uint8_t *hk = held_key[trk_index(t)];
    int8_t *dt = held_dt[trk_index(t)];
    if (t->arp_phys)
        t->arp_phys--;
    if (t->p[P_AHOLD])
        return;
    for (i = 0; i < t->nheld; i++)
        if (t->held[i] != note) {
            hk[k] = hk[i];
            dt[k] = dt[i];
            t->held[k++] = t->held[i];
        }
    t->nheld = (uint8_t)k;
}

static void rec_note(track_t *t, uint32_t note, uint32_t vel);
static void rec_release(track_t *t, uint32_t note);
static int rec_on(const track_t *t) { return (((song.rec & ~step_record_mask) >> trk_index(t)) & 1u) && song.playing && !chain.running; }

#include "motion.c"

/* the ARP's modes (P_AMODE): 0 OFF, 1 UP, 2 DOWN, 3 UP/DOWN, 4 RANDOM, 5 CHORD, 6 USER */
enum { AM_OFF, AM_UP, AM_DN, AM_UPDN, AM_RND, AM_CHORD, AM_USER, AM_DNUP, AM_UP8, AM_CONV, AM_DIVG, AM_PINKY,
       AM_THUMB, AM_WALK, AM_ORD };

/* External clock advances exact quarter notes; sequencer/ARP periods are whole
 * samples. Carry the fractional difference instead of accumulating floor()
 * error each step. Separate carries retain polymeter and each ARP rate. */
#define MIDI_CLOCK_GRID 24000u                    /* fixed units per quarter, divisible by every DIV denominator */
typedef struct { uint32_t remainder; } midi_grid_t;
static midi_grid_t midi_seq_grid[NTRK], midi_arp_grid[NPART], midi_click_grid, midi_beat_grid;
static __attribute__((noinline)) void midi_grid_reset(void)
{
    memset(midi_seq_grid, 0, sizeof midi_seq_grid);
    memset(midi_arp_grid, 0, sizeof midi_arp_grid);
    memset(&midi_click_grid, 0, sizeof midi_click_grid);
    memset(&midi_beat_grid, 0, sizeof midi_beat_grid);
}
static __attribute__((noinline)) uint32_t midi_grid_advance(midi_grid_t *g, uint32_t n, uint32_t div)
{
    uint32_t quarter = beat_samples();
    if (div < 6u) quarter = (quarter / DIV_DEN[div]) * DIV_DEN[div];
    /* n <= GRID/2 and quarter <= 66150: numerator fits uint32_t. */
    uint32_t numerator = n * quarter + g->remainder;
    uint32_t samples = numerator / MIDI_CLOCK_GRID;
    g->remainder = numerator % MIDI_CLOCK_GRID;
    return samples;
}
static __attribute__((noinline)) uint32_t midi_seq_preview(const track_t *t, uint32_t n)
{
    midi_grid_t copy = midi_seq_grid[trk_index(t)];
    return midi_grid_advance(&copy, n, (uint32_t)t->p[P_SDIV]);
}

static void arp_forget(track_t *t)               /* (its notes ended otherwise: trk_all_off) */
{
    t->arp_note = t->arp_ch[0] = t->arp_ch[1] = t->arp_ch[2] = 0;
}


/* CHORD's notes. Not inlined: they run once an arp step, and kept out of the audio ISR's loop over the tracks
 * (tests/target_budget.py) */
static __attribute__((noinline)) void arp_chord_off(track_t *t, int rec)   /* the other notes end */
{
    uint32_t i;
    for (i = 0; i < 3u; i++)
        if (t->arp_ch[i]) {
            if (rec)
                rec_release(t, t->arp_ch[i]);
            trk_note_off(t, t->arp_ch[i]);
            t->arp_ch[i] = 0;
        }
}

static __attribute__((noinline)) void arp_chord(track_t *t, const uint32_t *list, uint32_t n)
{
    uint32_t i, nt, top = 0, o = t->arp_idx % (uint32_t)(t->p[P_AOCT] > 0 ? t->p[P_AOCT] : 1);
    if (n > 4u)
        n = 4u;
    for (i = 0; i < n; i++) {                       /* the held notes (sorted or as played), o octaves up */
        nt = (uint32_t)clamp((int32_t)list[i] + 12 * (int32_t)o, 0, 127);
        if (nt == 127u && top++)
            continue;                               /* (notes clamped onto the top one: once) */
        if (!t->arp_note)
            t->arp_note = (uint8_t)nt;
        else
            t->arp_ch[i - 1u] = (uint8_t)nt;
        if (rec_on(t))
            rec_note(t, nt, 100);
        trk_note_on(t, nt, 100);
    }
}

static void arp_silence(track_t *t)              /* the sounding arp note(s) end */
{
    if (t->arp_ch[0] | t->arp_ch[1] | t->arp_ch[2])
        arp_chord_off(t, 0);
    trk_note_off(t, t->arp_note);
    t->arp_note = 0;
}

static void arp_off(track_t *t)                  /* the sounding arp note(s) end (a recorded one too) */
{
    if (t->arp_ch[0] | t->arp_ch[1] | t->arp_ch[2])
        arp_chord_off(t, rec_on(t));
    trk_note_off(t, t->arp_note);
    if (rec_on(t))
        rec_release(t, t->arp_note);
    t->arp_note = 0;
}

/* the place in the note list (len notes) the step arp_idx plays (not inlined, as arp_chord); UP+8 adds its note */
static __attribute__((noinline)) uint32_t arp_pick(track_t *t, uint32_t *list, uint32_t len)
{
    static const uint8_t FIB[16] = {1, 1, 2, 3, 5, 8, 13, 5, 2, 7, 9, 0, 9, 9, 2, 11};
    static const uint8_t THUE[16] = {0, 1, 2, 2, 3, 3, 3, 4, 5, 5, 5, 6, 6, 7, 8, 8};
    static const uint16_t COLLATZ[16] = {27, 82, 41, 124, 62, 31, 94, 47, 142, 71, 214, 107, 322, 161, 484, 242};
    static const uint8_t PRIMES[16] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53};
    static const uint8_t MAGIC4[16] = {3, 3, 5, 4, 4, 3, 5, 5, 4, 3, 6, 6, 8, 8, 7, 7};
    static const uint8_t E728[16] = {1, 2, 6, 2, 12, 10, 6, 3, 14, 7, 15, 5, 11, 4, 9, 8};
    uint32_t i = t->arp_idx, m = (uint32_t)t->p[P_AMODE], cyc, k, w;
    if (m == 1u) return FIB[i & 15u] % len;
    if (m == 2u) return THUE[i & 15u] % len;
    if (m == 3u) return COLLATZ[i & 15u] % len;
    if (m == 5u) return PRIMES[i & 15u] % len;
    if (m == 6u) return MAGIC4[i & 15u] % len;
    if (m == 7u) return E728[i & 15u] % len;
    if (m == AM_UP8 && len < 64u)                   /* UP+8: the first note again over the top */
        list[len++] = (uint32_t)clamp((int32_t)list[0] + 12 * t->p[P_AOCT], 0, 127);
    cyc = len > 1u ? 2u * len - 2u : 1u;
    k = i % cyc;
    switch (m) {

    case AM_RND:
        return rng() % len;
    case AM_CONV:
    case AM_DIVG:
        k = i % len;
        if (m == AM_DIVG)
            k = len - 1u - k;
        return (k & 1u) ? len - 1u - k / 2u : k / 2u;
    case AM_PINKY:
        return len < 2u ? 0u : (k & 1u) ? len - 1u : k / 2u;
    case AM_THUMB:
        return len < 2u ? 0u : (k & 1u) ? 1u + k / 2u : 0u;
    case AM_WALK:
        w = t->arp_walk;
        if (!i)
            w = 0;                                  /* (from the bottom) */
        else if (w >= len)
            w = len - 1u;                           /* (notes let go) */
        else if (len > 1u)
            w = !w ? 1u : w == len - 1u ? w - 1u : (rng() >> 7) & 1u ? w + 1u : w - 1u;

        t->arp_walk = (uint8_t)w;
        return w;
    default:
        return i % len;
    }
}

/* n: samples the arp advances by (the external clock's while it runs, 0 stopped); gate_n: samples its
 * gate counts down by (real time when the external transport stops: a tapped or latched note still ends) */
static volatile uint32_t beat_pos, beat_n;      /* samples into the beat, the beat of the bar (0..3) */

/* the metronome (click.c) and the count-in (1.1, Discussion #131). The click follows the song tempo's quarter notes
 * (BPM, or the external clock's 24 pulses), 4 to the bar, the first accented, whatever a track's DIV or SWING: a beat is
 * four 1/16 steps as the sequencer counts them (click_beat_len: 4 x div_samples(1/16), which may be a few samples
 * shorter than beat_samples, so the click never drifts from the 1/16 tracks it is recorded against). clk_pos and
 * clk_step count the 1/16 steps as seq_tick counts a 1/16 track's (and midi_clock_pulse rescales clk_pos with them when
 * an external clock's tempo moves): CLK_START at seq_start clicks the first beat in the block step 0 starts in, and
 * beat k in the block a 1/16 track's step 4k starts in (every 4th step; step 0 of 16, the bar's first, accented).
 * The count-in: with MENU > COUNT-IN on, PLAY from stop with a track armed (REC while stopped starts PLAY too) on
 * the internal clock counts cin_total beats first (1 or 2 bars, clicked whatever CLICK is), then
 * starts the sequencer at step 1 exactly that many beats later (song.playing stays 0 until then: nothing plays or
 * records; the keys sound). A note into an armed track in the count-in's last eighth (the second half of its last
 * beat) is recorded onto step 1 when it starts (cin_keep, cin_flush), held on or let go as it was. An external clock
 * never counts in (its Start starts). STOP (seq_stop) cancels it. */
#define CLK_START 0xFFFFFFFFu
static uint32_t clk_pos = CLK_START, clk_step;  /* samples into the 1/16 step, the step of the bar (0..15) */
static volatile uint8_t cin_left, cin_total;    /* the count-in's beats still to come (0: none), of how many */
static volatile uint32_t cin_pos;               /* samples into its beat playing */
static uint8_t cin_flush;                       /* the count-in ended in this block: record what was kept */
static uint8_t cin_note[NTRK][4], cin_vel[NTRK][4], cin_n[NTRK], cin_up[NTRK];   /* kept notes; cin_up bit k: let go */
static int seq_counting(void) { return cin_left != 0u; }
static uint32_t click_beat_len(void) { return 4u * div_samples(2); }   /* DIV 2: 1/16 */
static int click_wanted(void)                  /* CLICK REC: while a track is armed, or KNOB 2 click_pct > 0 */
{
    return click_pct > 0u || click_mode == CLICK_ON || (click_mode == CLICK_REC && song.rec && !chain.running);
}

/* the arp's note list (list, its length returned; 0: nothing to play): the held notes (sorted or as played) over OCT
 * octaves, *cnt of them. #191: the notes as they play now, a key's mapped again through kb_pitch (TRN, ROOT, SCALE,
 * QNT now, the octave it was pressed in; a chord's note as far above it), the rest (MIDI IN) as they came; each once
 * (two keys may meet on one note now), a key silent now (a black key, QNT WHITE since) left out. With nothing changed
 * since the keys were pressed, exactly the list of held[] as before */
static uint32_t arp_list(const track_t *t, uint32_t *list, uint32_t *cnt)
{
    uint32_t i, j, n = 0, x, s, last = 0, len = 0, o;
    const uint8_t *hk = held_key[trk_index(t)];
    const int8_t *dt = held_dt[trk_index(t)];
    for (i = 0; i < t->nheld; i++) {
        x = t->held[i];
        if ((s = hk[i]) != 0u) {
            x = kb_pitch(t, (s & 31u) - 1u, (int32_t)(s >> 5) - 3);
            if (x == KB_SILENT)
                continue;
            x = (uint32_t)clamp((int32_t)x + dt[i], 0, 127);
        }
        last = x;
        for (j = 0; j < n && list[j] != x; j++)
            ;
        if (j == n)
            list[n++] = x;
    }
    *cnt = n;
    if (n && t->p[P_AMODE] == AM_USER) {            /* USER: play track's recorded pattern transposed by held key */
        uint32_t slen = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);
        const step_t *st = seq_steps(t);
        int32_t trn = (int32_t)last - 60;
        for (i = 0; i < slen && len < 64u; i++)
            if (st[i].time == ST_NOTE && st[i].n)
                list[len++] = (uint32_t)clamp((int32_t)st[i].note[0] + trn, 0, 127);
        if (!len) {
            list[0] = last;
            len = 1u;
        }
        return len;
    }
    if (n == 1u && t->p[P_AMODE] != AM_OFF) {
        static const uint8_t DEG[3] = {2u, 4u, 6u};
        uint32_t mask = scale_mask(&trk[0]), root = list[0], p = root, step_i, deg = 0u, d_idx = 0u;
        for (step_i = 1u; step_i <= 12u && d_idx < 3u; step_i++) {
            p = root + step_i;
            if (p > 127u)
                break;
            if ((mask >> (uint32_t)((p - (uint32_t)trk[0].p[P_ROOT] + 120u) % 12u)) & 1u) {
                deg++;
                if (deg == DEG[d_idx]) {
                    list[n++] = p;
                    d_idx++;
                }
            }
        }
        *cnt = n;
    }
    if (!t->p[P_AORDER] && t->p[P_AMODE] != AM_ORD)   /* (ORD: as pressed, held[] keeps that order) */
        for (i = 1; i < n; i++)
            for (j = i; j > 0 && list[j - 1] > list[j]; j--) {
                x = list[j];
                list[j] = list[j - 1];
                list[j - 1] = x;

            }
    for (o = 0; o < (uint32_t)t->p[P_AOCT]; o++)
        for (i = 0; i < n && len < 64u; i++)
            list[len++] = clamp((int32_t)list[i] + 12 * (int32_t)o, 0, 127);
    return len;
}

/* an arp step starts (period: its length): the next note of the list. Not inlined: once a step, kept out of the audio
 * ISR's loop over the tracks (tests/target_budget.py) */
static __attribute__((noinline)) void arp_fire(track_t *t, uint32_t period)
{
    uint32_t cnt, list[64], len, j, av;
    int32_t nn;
    if (!(len = arp_list(t, list, &cnt))) {        /* (every key silent now: QNT WHITE's black keys) */

        if (t->arp_note)


            arp_off(t);

        return;
    }
    t->arp_idx++;
    j = arp_pick(t, list, len);
    av = song.fx_var[trk_index(t)][16u] % 3u;
    if (av == 1u)
        j = (j + (t->arp_idx & 1u)) % len;


    if (t->arp_note)
        arp_off(t);
    if ((uint32_t)(rng() & 127u) <= (uint32_t)t->p[P_APROB]) {
        t->arp_off = period * (uint32_t)t->p[P_AGATE] / 128u;





        nn = (int32_t)list[j];


        if (av == 2u && (t->arp_idx & 1u) && nn < 116)
            nn += 12;
        t->arp_note = (uint8_t)nn;
        if (rec_on(t))
            rec_note(t, t->arp_note, 100);           /* recording: what the arp plays */

        trk_note_on(t, t->arp_note, 100);


    }

}

static __attribute__((noinline)) void arp_external_due(track_t *t, uint32_t period, int32_t sw)

{
    uint32_t duration = period + (uint32_t)((t->arp_idx & 1u) ? sw : -sw);
    while (t->arp_pos >= duration) {
        t->arp_pos -= duration;
        arp_fire(t, period);
        duration = period + (uint32_t)((t->arp_idx & 1u) ? sw : -sw);
    }
    if (t->arp_note) {
        if (t->arp_off <= t->arp_pos) arp_off(t);
        else t->arp_off -= t->arp_pos;
    }
}

static void arp_step(track_t *t, uint32_t n, uint32_t gate_n)
{
    uint32_t period;
    int32_t sw;
    if (t->arp_note) {
        if (t->arp_off <= gate_n)
            arp_off(t);
        else
            t->arp_off -= gate_n;
    }
    if (!t->p[P_AMODE] || !t->nheld) {
        if (!t->nheld && t->arp_note)
            arp_off(t);
        return;
    }
    period = div_samples((uint32_t)t->p[P_ARATE]);
    sw = t->p[P_ASWING] * (int32_t)period / 250;
    t->arp_pos += n;
    uint32_t dur = period + (uint32_t)((t->arp_idx & 1u) ? sw : -sw);
    if (t->arp_pos < dur && t->arp_pos != 0xFFFFFFF + n)
        return;
    if (song.g[G_CLOCK] && t->arp_pos != 0xFFFFFFFu + n) {
        arp_external_due(t, period, sw);
        return;
    }
    if (song.g[G_CLOCK]) midi_arp_grid[trk_index(t)].remainder = 0;
    t->arp_pos = (t->arp_pos == 0xFFFFFFFu + n) ? (song.playing && period ? t->seq_pos % period : 0u) : (t->arp_pos - dur);
    arp_fire(t, period);

}

static void arp_tick(track_t *t, uint32_t n) { arp_step(t, n, n); }

/* -------------------------------------------------------- note input --- */
/* the length of step idx in samples: SWING (the track's + the global, at most 100) makes the even steps longer
 * and the odd ones shorter, so every odd step starts late */
static uint32_t step_samples(const track_t *t, uint32_t period, uint32_t idx)
{
    return swing_step_len(t, period, idx);   /* core.h: own + global, at most 100 */
}

/* NUDGE (1.2, #162): a note `off` samples from the start of the step it goes into, in 1/NUDGE_DIV of the step (period),
 * rounded (step_set_nudge keeps -8..+7): the first note of a fresh step sets it; QUANTIZE (P_SQNT) decides whether it
 * plays (not inlined: its divide stays out of the audio ISR's loops) */
static __attribute__((noinline)) int32_t rec_nudge(int32_t off, uint32_t period)
{
    return (off * NUDGE_DIV + (off < 0 ? -(int32_t)period / 2 : (int32_t)period / 2)) / (int32_t)(period ? period : 1u);
}

/* live recording: when QUANTIZE is OFF, hits land on the exact playing step with positive sub-step nudge (0..+7)
 * so timing never morphs onto the next step and never double-triggers; when QUANTIZE is ON, hits snap to the
 * nearest step with rskip suppression. */
static void rec_note(track_t *t, uint32_t note, uint32_t vel)
{
    uint32_t len = t->p[P_SLEN] > 0 ? (uint32_t)t->p[P_SLEN] : 1u, idx = t->seq_idx % len, k;
    uint32_t period = div_samples((uint32_t)t->p[P_SDIV]), cur = step_samples(t, period, t->seq_idx);
    uint32_t qnt = t->p[P_SQNT] != 0;
    uint32_t next = qnt && (t->seq_pos > cur / 2u), sounds;
    int32_t off = qnt ? 0 : clamp(rec_nudge(t->seq_pos >= cur ? 0 : (int32_t)t->seq_pos, period), 0, 7);
    step_t *s;
    if (next)

        idx = (idx + 1u) % len;
    s = &t->step[idx];
    /* the step's notes play later in this pass (it is the next one, not played early yet, or the one playing whose
     * nudge has not come yet): what sounds now must not play again there (rskip) */
    sounds = next ? t->nd_fired != idx + 1u : t->nd_late != ND_NONE;
    if (drum_track(t)) {                            /* DRUM: into the grid, no holds (hits) */
        uint32_t l = drum_lane(note);
        if (s->time != ST_NOTE || (!s->n && !s->hit)) {
            s->n = s->hit = s->acc = 0;
            s->flags = 0;
            s->vel = 0;
            step_set_nudge(s, off);
        }
        s->time = ST_NOTE;
        if (note == DRUM_LANE_NOTE[l]) {            /* a lane's note: its hit */
            s->hit |= (uint8_t)(1u << l);
            if (vel > 110)
                s->acc |= (uint8_t)(1u << l);
        } else {                                    /* another GM drum (a low tom, a crash): a note */
            for (k = 0; k < s->n && s->note[k] != note; k++)
                ;
            if (k == s->n) {
                if (s->n < 4u)
                    s->n++;
                s->note[s->n - 1u] = (uint8_t)note;
            }
            if (vel > 110)
                s->flags |= SF_ACCENT;
        }
        if (vel > s->vel)
            s->vel = (uint8_t)vel;
        t->seq_active = 1;
        if (sounds) {
            if (t->rskip_idx != idx)
                t->rskip_n = 0;
            t->rskip_idx = (uint8_t)idx;
            if (t->rskip_n < NLANE)
                t->rskip[t->rskip_n++] = (uint8_t)note;
        }
        return;
    }
    if (s->time != ST_NOTE || !s->n) {
        s->n = 0;                                   /* a fresh step */
        s->flags = (uint8_t)((t->rh_n && t->rh_start != idx) ? SF_SLIDE : 0u);
        s->vel = 0;
        step_set_nudge(s, off);
    }
    for (k = 0; k < s->n && s->note[k] != note; k++)
        ;
    if (k == s->n) {
        if (s->n < 4u)
            s->n++;
        s->note[s->n - 1u] = (uint8_t)note;
    }
    s->time = ST_NOTE;
    if (vel > 110)
        s->flags |= SF_ACCENT;

    if (vel > s->vel)
        s->vel = (uint8_t)vel;
    t->seq_active = 1;
    if (sounds) {                                   /* it sounds now: the step must not trigger it again */
        if (t->rskip_idx != idx)
            t->rskip_n = 0;
        t->rskip_idx = (uint8_t)idx;
        if (t->rskip_n < 4u)
            t->rskip[t->rskip_n++] = (uint8_t)note;
    }
    if (!t->rh_n || t->rh_start != idx) {           /* a new hold (one in another step ends) */
        t->rh_n = 0;
        t->rh_start = (uint8_t)idx;
        t->rh_ties = 0;
    }
    for (k = 0; k < t->rh_n && t->rh_note[k] != note; k++)
        ;
    if (k == t->rh_n && t->rh_n < 4u)
        t->rh_note[t->rh_n++] = (uint8_t)note;      /* a chord: held until its last key is up */
}

/* the sequencer enters step idx (before playing it): a recorded note still held ties into it */
static void rec_hold(track_t *t, uint32_t idx, uint32_t len)
{
    step_t *s;
    uint32_t k;
    if (!t->rh_n)
        return;
    if (!(((song.rec & ~step_record_mask) >> trk_index(t)) & 1u) || t->rh_ties + 1u >= len) {
        t->rh_n = 0;                                /* disarmed, or the whole pattern is this note */
        return;
    }
    if (idx == t->rh_start)
        return;                                     /* (recorded ahead into the step now starting) */
    s = &t->step[idx];
    t->rh_bak = *s;
    t->rh_last = (uint8_t)idx;
    t->rh_ties++;
    for (k = 0; k < 4u; k++)
        s->note[k] = 0;
    s->n = 0;
    s->time = ST_TIE;
    s->flags = 0;
    s->vel = 0;
    s->hit = s->acc = 0;
}

/* a key of a recorded note is up: the hold ends with the last one */
static void rec_release(track_t *t, uint32_t note)
{
    uint32_t i, k = 0;
    for (i = 0; i < t->rh_n; i++)
        if (t->rh_note[i] != note)
            t->rh_note[k++] = t->rh_note[i];
    if (k == t->rh_n || (t->rh_n = (uint8_t)k))
        return;                                     /* not one of them, or others still held */
    (void)t->rh_bak;
}

/* a note into armed track t in the count-in's last eighth: kept for step 1 (cin_flush); once each, 4 per track */
static __attribute__((noinline)) void cin_keep(track_t *t, uint32_t note, uint32_t vel)
{
    uint32_t i = trk_index(t), k;
    if (cin_left != 1u || cin_pos < click_beat_len() / 2u || !(((song.rec & ~step_record_mask) >> i) & 1u) || t->p[P_AMODE])
        return;
    for (k = 0; k < cin_n[i] && cin_note[i][k] != note; k++)
        ;
    if (k == cin_n[i]) {
        if (k == 4u)
            return;
        cin_n[i]++;
    }
    cin_note[i][k] = (uint8_t)note;
    cin_vel[i][k] = (uint8_t)vel;
    cin_up[i] &= (uint8_t)~(1u << k);
}

static void input_on(track_t *t, uint32_t note, uint32_t vel)
{
    last_note = (uint8_t)note;
    if (cin_left)
        cin_keep(t, note, vel);
    if (rec_on(t) && !t->p[P_AMODE])               /* (ARP on: arp_tick records its notes) */
        rec_note(t, note, vel);
    if (t->p[P_AMODE])
        arp_add(t, note);
    else
        trk_note_on(t, note, vel);
}

static int midi_note_held(const track_t *t, uint32_t note);
static int midi_local_held(const track_t *t, uint32_t note);
static void input_off(track_t *t, uint32_t note)
{
    if (midi_note_held(t, note))
        return;
    if (cin_left) {                                 /* a kept note let go before step 1: recorded, then let go */
        uint32_t i = trk_index(t), k;
        for (k = 0; k < cin_n[i]; k++)
            if (cin_note[i][k] == note)
                cin_up[i] |= (uint8_t)(1u << k);
    }
    rec_release(t, note);
    arp_remove(t, note);                            /* both: the note may have started in the */
    trk_note_off(t, note);                          /* other mode (ARP switched while held) */
}

/* the effect of key k in the FX layer (PF_N none): the white keys F3 .. G5 the map's (perf_map: the settings,
 * ui_layer.c; by default 1.1.5's ten, FLANGER, PHASER, REV / ECHO THROW), black keys 1..4 the track mutes */
static uint32_t perf_key(uint32_t k)
{
    uint32_t p = key_place(k);
    return !key_black(k) ? (p < PF_KEYS ? perf_map[p] : PF_N) : p < NTRK ? PF_M1 + p : PF_N;
}

/* a key of the FX layer down (FX held) / up: the effect it holds. kb_fx: the one it took (+ 1, 0 none), so a key
 * remapped while held lets go of what it holds; an effect two keys hold ends with the last of them. noinline: out
 * of keyboard_block's loop (the audio ISR) */
static uint8_t kb_fx[27];
static __attribute__((noinline)) void perf_key_press(uint32_t k, int down)
{
    uint32_t e, j;
    if (down) {
        e = perf_key(k);
        kb_fx[k] = (uint8_t)(e + 1u);
        perf_press(e, 1);
        return;
    }
    if (!kb_fx[k])
        return;
    e = kb_fx[k] - 1u;
    kb_fx[k] = 0;
    for (j = 0; j < 27u; j++)
        if (kb_fx[j] == e + 1u)
            return;
    perf_press(e, 0);
}

/* the map changed (ui_layer.c: PRESETS with a key held, EDIT, a settings load): a white key held takes its new
 * effect at once (the old one let go); FX LATCH: a latched effect of the key's becomes the new one */
static __attribute__((noinline)) void perf_key_remap(void)
{
    uint32_t k, e, o;
    perf_remap = 0;
    for (k = 0; k < 27u; k++) {
        if (!kb_fx[k] || key_black(k) || (o = kb_fx[k] - 1u) == (e = perf_key(k)))
            continue;
        if (!perf_latch_on) {
            perf_key_press(k, 0);
            perf_key_press(k, 1);
            continue;
        }
        if (o < PF_N && ((perf_held >> o) & 1u))      /* (a hold begun before FX LATCH went on: let go of it) */
            perf_key_press(k, 0);
        kb_fx[k] = (uint8_t)(e + 1u);
        if (o < PF_N && ((perf_latched >> o) & 1u)) {
            perf_latched &= ~PF_BIT(o);
            if (e < PF_N) {
                perf_latched |= PF_BIT(e);
                perf_ord[e] = ++perf_seq;
            }
        }
    }
}

/* key k plays kb_note[k] on track t: its chord (chord.c; the note alone with CHRD OFF). A note another key
 * holds already sounds: it is not started again (nor sent to MIDI OUT); the key keeps its notes */
static void key_on(uint32_t k, track_t *t)
{
    uint32_t n = chord_build(t, kb_note[k], kb_chord[k]), i, mc = trk_midi_ch(trk_index(t)), vel = kb_vel;
    kb_chn[k] = 0;
    in_key = (uint8_t)(k + 1u);                     /* (the arp keeps the key: arp_add) */
    for (i = 0; i < n; i++) {
        uint32_t x = kb_chord[k][i];
        if (midi_local_held(t, x))
            continue;
        input_on(t, x, vel);
        midi_out_event(0x09u | (0x90u | mc) << 8 | x << 16 | vel << 24);
    }
    in_key = 0;
    kb_chn[k] = (uint8_t)n;
    last_note = kb_note[k];                         /* (step entry, the SAMPLE zone: the key's note) */
}

/* key k is up: the notes it started end, but those another key still holds */
static void key_off(uint32_t k, track_t *t)
{
    uint32_t n = kb_chn[k], i, mc = trk_midi_ch(trk_index(t));
    kb_chn[k] = 0;
    for (i = 0; i < n; i++) {
        uint32_t x = kb_chord[k][i];
        if (midi_local_held(t, x))
            continue;
        input_off(t, x);
        midi_out_event(0x08u | (0x80u | mc) << 8 | x << 16);
    }
}

#ifdef FM1_INPUT_LAT
/* the press latency stats (bsp/boards/fm1/fm1_input.h fm1_in_stat, console `inp`): from the first scan that saw
 * key k closed to its note-on here, and to the note's first sample leaving the DMA (kb_out_tick:
 * audio.c, the TIMER4 tick at which the block being rendered starts to play) */
static uint32_t kb_out_tick;
static __attribute__((noinline)) void kb_lat(uint32_t k)
{
    uint32_t t0 = fm1_in.note_t0[k], d = fm1_ticks() - t0, o = kb_out_tick - t0;
    fm1_in_stat.kb_n++;
    fm1_in_stat.kb_sum += d;
    fm1_in_stat.dac_sum += o;
    if (d > fm1_in_stat.kb_max)
        fm1_in_stat.kb_max = d;
    if (o > fm1_in_stat.dac_max)
        fm1_in_stat.dac_max = o;
}
#endif

static void keyboard_block(void)
{
    uint32_t cur = fm1_in.notes, ch, k;
    uint32_t lay, fx, mute;
    ch = cur ^ kb_prev;                          /* keys also sound while entering steps */
    if (perf_remap)
        perf_key_remap();
    if (!ch)
        return;
    if (kb_boot_hold) {                           /* #137: under the splash; their release is silent too */
        for (k = 0; k < 27u; k++)
            if ((ch & cur) >> k & 1u)
                kb_note[k] = KB_SILENT;
        kb_prev = cur;
        return;
    }
    lay = (fm1_in.buttons & kb_mask) || kb_lock;  /* (#83: kb_lock, a layer locked open with no button held) */
    fx = (fm1_in.buttons & perf_mask) || (kb_lock & 2u);
    mute = song.grid == 2u ? ~0u : 0u;   /* keep all keys playable on GLOBAL */
    for (k = 0; k < 27u; k++) {
        if (!((ch >> k) & 1u))
            continue;

        if ((cur >> k) & 1u) {                    /* the selected track; the key-up goes to the same one */
            kb_trk[k] = song.sel;
            if (kb_asleep) {                      /* (SCREEN OFF: the wake press is swallowed) */
                kb_note[k] = KB_SILENT;
                continue;
            }
            if (lay) {                            /* a layer's button held (or locked): the key is the layer's */
                kb_note[k] = KB_SILENT;           /* (ui_layer.c), with FX an effect (perform.c) */
                kb_layer |= 1u << k;
                if (fx)
                    perf_key_press(k, 1);
                continue;
            }
            if ((mute >> k) & 1u)                 /* NAME (ui_name.c): every key types, none sounds; SONG: A..D */
                kb_note[k] = KB_SILENT;
            else if (song.grid == 1u)             /* the DRUM grid: a lane key plays its lane, the rest are the UI's */
                kb_note[k] = grid_key_note(k);
            else
                kb_note[k] = (uint8_t)kb_map(&trk[kb_trk[k]], k);
            if (kb_note[k] == KB_SILENT)
                continue;
            key_on(k, &trk[kb_trk[k]]);
#ifdef FM1_INPUT_LAT
            kb_lat(k);
#endif
        } else {
            if ((kb_layer >> k) & 1u) {
                kb_layer &= ~(1u << k);
                perf_key_press(k, 0);
                continue;
            }
            if (kb_note[k] == KB_SILENT)
                continue;
            key_off(k, &trk[kb_trk[k] % NTRK]);
        }
    }
    kb_prev = cur;
}

/* 1.8 AFTERTOUCH: each key's pressure (kt_p, 0..127 by its track's SENS; keytouch.c writes it from the main loop and
 * bumps kt_seq; the host builds: always 0) to its track's AT, the most of the keys playing it, and to MIDI OUT as
 * channel pressure, on a change. A track no key presses stays as MIDI IN left it. noinline: out of the audio ISR's
 * loop, and nothing to do until kt_seq moves */
#define KT_KEYS 20u              /* the keys on the analog rows, F3 .. C5 (the top seven: none) */
static volatile uint8_t kt_p[KT_KEYS], kt_seq;
static uint8_t kt_done, kt_at[NTRK];
static __attribute__((noinline)) void kt_block(void)
{
    uint8_t m[NTRK] = {0};
    uint32_t k, i;
    kt_done = kt_seq;
    for (k = 0; k < KT_KEYS; k++)
        if (kb_chn[k] && kb_trk[k] < NTRK && kt_p[k] > m[kb_trk[k]])
            m[kb_trk[k]] = kt_p[k];
    for (i = 0; i < NTRK; i++)
        if (m[i] != kt_at[i]) {
            kt_at[i] = m[i];
            trk[i].at = m[i];
            midi_out_event(0x0Du | (0xD0u | trk_midi_ch(i)) << 8 | (uint32_t)m[i] << 16);
        }
}

/* -------------------------------------------------------- sequencer --- */
static void seq_start(void)
{
    uint32_t i;
    midi_grid_reset();
    motion_begin();
    chain_start();
    for (i = 0; i < NTRK; i++) {                   /* every track from its step 0, together */
        track_t *t = &trk[i];
        t->seq_idx = (uint16_t)(t->p[P_SLEN] - 1);
        t->seq_pos = 0x7FFFFFFF;                   /* step 0 fires on the first block */
        t->rskip_n = 0;
        t->rh_n = 0;
        t->rat_left = 0;
        t->nd_late = t->nd_early = ND_NONE;
        t->nd_fired = 0;
        if (t->p[P_LTRIG] && t->p[P_LSYNC])        /* LFO 2 FREE + SYNC: in time with the bars from PLAY */
            t->lfo_ph = (uint32_t)t->p[P_LPHASE] << 25;
    }
    song.tick = 0;
    beat_pos = 0; beat_n = 0;                      /* the ARP LED's beat from the top too */
    clk_pos = CLK_START;                           /* the metronome's first beat with step 0 */
    song.playing = 1;
    slicer_start();                                /* slicer.c: its step 0 with the sequencer's */
    perf_start();                                  /* perform.c: its 1/16 grid too */
}

static void seq_release(track_t *t)
{
    uint32_t i;
    for (i = 0; i < t->seq_n; i++)
        trk_note_off(t, t->seq_notes[i]);
    t->seq_n = 0;
    t->seq_hold = 0;
    t->slide_glide = 0;                             /* live MONO / LEG keys must not glide after it */
}

static void seq_stop(void)
{
    uint32_t i;
    song.playing = 0;
    cin_left = 0;                                  /* (a count-in: cancelled, nothing recorded) */
    cin_flush = 0;
    memset(cin_n, 0, sizeof cin_n);
    if (song.g[G_CLOCK])                           /* external clock: the arp stops with the transport, */
        for (i = 0; i < NPART; i++)                /* its sounding note too (HOLD keeps the latched chord) */
            if (trk[i].arp_note)
                arp_off(&trk[i]);
    for (i = 0; i < NTRK; i++) {
        seq_release(&trk[i]);
        trk[i].rh_n = 0;                           /* a recorded note held over the stop: as far as it got */
        trk[i].rat_left = 0;
        trk[i].nd_late = trk[i].nd_early = ND_NONE;   /* (a nudged step not played yet: not after the stop) */
        trk[i].nd_fired = 0;
    }
    chain_stop();
    motion_end();
}

/* play one step: TIE extends, REST releases, NOTE (re)triggers its notes, then its lane hits (their GM
 * notes, DRUM_LANE_NOTE; an accented hit at 127); a SLIDE on the previous step makes this one legato with a
 * glide (acid style). skip: bit k = note k, bit 8 + l = the hit of lane l already sounds from live
 * recording (not triggered, not released here); SEQ_REP: a RATCH repeat (seq_ratchet).
 * RATCH x2..x4 (core.h step_ratchet): a NOTE step plays all of it again in equal parts of its swung length, each
 * part retriggered with GATE of the part; the chance is rolled once for the whole step (a failed roll: no part),
 * a slide into it glides into the first part only, and it never slides or ties out (its last part ends at its
 * gate). x1, what every older pattern holds, is the step exactly as before. */
/* 1.5.5 (#209): a step's CONDITION (core.h step_cond). a:b plays on loop a of every b of its track: cond_loop counts the
 * passes through the track's LEN, 0 the first (seq_tick: each wrap to step 1 adds one, modulo COND_LOOPS, a multiple
 * of 2, 3 and 4). It starts at 0 on PLAY (and RESTART) and on every SONG section (each section's pattern from its
 * first loop: 4:4 plays on a section's 4th repeat); a pattern loaded or LEN changed while playing keeps counting. Each
 * track counts its own LEN. A step played early by its NUDGE (step 1 at the end of the loop before) is the next
 * loop's. FILL / !FILL: seq_fill, set by the UI while GLO + E4 is held (ui_layer.c). Read where the chance is rolled
 * (seq_play): a step whose condition fails plays as a failed roll (nothing, none of its locks). Every step with no
 * condition (every older pattern) plays as before, its roll untouched */
#define COND_LOOPS 12u
static volatile uint8_t seq_fill;
static const uint8_t COND_A[9] = {1, 2, 1, 2, 3, 1, 2, 3, 4}, COND_B[9] = {2, 2, 3, 3, 3, 4, 4, 4, 4};
static __attribute__((noinline)) int seq_cond_miss(const track_t *t, const step_t *s, uint32_t idx)
{
    uint32_t c = step_cond(s), loop;
    if (c >= COND_FILL)
        return (c == COND_FILL) != (seq_fill != 0u);
    if (!c)
        return 0;
    loop = t->cond_loop + (idx < t->seq_idx);       /* (an early play of step 1: the next loop's) */
    return loop % COND_B[c - 1u] != COND_A[c - 1u] - 1u;
}
/* the step does not play: its condition fails, or its chance's roll */
static int seq_miss(const track_t *t, const step_t *s, uint32_t idx)
{
    if (s->probability >= COND_FIRST)
        return seq_cond_miss(t, s, idx);
    return step_chance(s) < 100u && rng() % 100u >= step_chance(s);
}
#define SEQ_REP (1u << 16)
#define SEQ_ROLLED (1u << 17)   /* seq_tick rolled the chance already (before the step's parameter locks): it passed */
#define SEQ_MISS (1u << 18)     /* .. it failed: nothing plays */
static __attribute__((noinline)) void seq_step(track_t *t, const step_t *s, uint32_t idx, uint32_t period, uint32_t skip)
{
    uint32_t i, j, gate = period * (uint32_t)t->p[P_SGATE] / 128u;
    uint32_t vel = (s->flags & SF_ACCENT) ? 127u : (s->vel ? s->vel : 96u);
    uint32_t slide_in = t->seq_hold && t->seq_n && !(skip & SEQ_REP);
    uint32_t len = t->p[P_SLEN] ? (uint32_t)t->p[P_SLEN] : 1u;
    uint32_t next_tie = seq_steps(t)[(idx + 1u) % len].time == ST_TIE;
    uint32_t hits = step_ratchet(s);
    uint8_t nn[4 + NLANE], vv[4 + NLANE];           /* the notes it plays: its notes, then its hits */
    uint32_t m = 0, sk = 0;
    /* QNT SEQ: the step's notes (not the lane hits) snap to the scale as they play; never on a drum kit, the slices
     * or another engine that maps the keys itself. SEQ+T (#218): moved by TRN first, as the keys are. seq_notes keeps
     * the notes that sound: their note-offs match */
    const engine_t *e = ENGINES[eng_idx(t->eng_req)];
    uint32_t qseq = t->p[P_QUANT] >= QN_SEQ && !(e->keys && e->keys(t, 0) >= 0);
    int32_t qtrn = qseq && t->p[P_QUANT] == QN_SEQT ? t->p[P_TRANS] : 0;
    if (!(skip & SEQ_REP)) {
        t->rat_left = 0;
        if ((skip & SEQ_MISS) || (!(skip & SEQ_ROLLED) && seq_miss(t, s, idx))) {
            seq_release(t);
            return;
        }
    }
    if (s->time == ST_TIE) {
        if (t->seq_n) {
            t->seq_off = gate + period / 2u;
            t->seq_hold = (s->flags & SF_SLIDE) != 0 || next_tie;   /* chains hold at any GATE / swing */
        }
        return;
    }
    if (s->time == ST_REST || (!s->n && !s->hit)) {
        seq_release(t);
        return;
    }
    if (hits > 1u) {                                /* RATCH: the gate of a part, no slide or tie out */
        gate = step_samples(t, period, idx) / hits * (uint32_t)t->p[P_SGATE] / 128u;
        if (!(skip & SEQ_REP))
            t->rat_left = (uint8_t)(hits - 1u);
    }
    for (i = 0; i < s->n && i < 4u; i++) {
        uint32_t x = s->note[i];
        if (qseq) {                                 /* QNT SEQ: onto the scale now; two notes snapping */
            x = (uint32_t)clamp(scale_snap(t, (int32_t)x + qtrn), 0, 127);   /* together play once */
            for (j = 0; j < m && nn[j] != x; j++)
                ;
            if (j < m)
                continue;
        }
        nn[m] = (uint8_t)x;
        vv[m] = (uint8_t)vel;
        sk |= ((skip >> i) & 1u) << m;
        m++;
    }
    for (i = 0; i < NLANE; i++)
        if ((s->hit >> i) & 1u) {
            nn[m] = DRUM_LANE_NOTE[i];
            vv[m] = (uint8_t)((s->acc >> i) & 1u ? 127u : vel);
            sk |= ((skip >> (8u + i)) & 1u) << m;
            m++;
        }
    t->slide_glide = (uint8_t)slide_in;
    if (!slide_in)
        seq_release(t);
    for (i = 0; i < m; i++)
        if (!((sk >> i) & 1u))
            trk_note_on(t, nn[i], vv[i]);
    if (slide_in)                                   /* release what is not held over */
        for (i = 0; i < t->seq_n; i++) {
            for (j = 0; j < m && nn[j] != t->seq_notes[i]; j++)
                ;
            if (j == m)
                trk_note_off(t, t->seq_notes[i]);
        }
    t->seq_n = 0;
    for (i = 0; i < m; i++)
        if (!((sk >> i) & 1u))
            t->seq_notes[t->seq_n++] = nn[i];
    t->seq_off = gate;
    t->seq_hold = hits == 1u && ((s->flags & SF_SLIDE) != 0 || next_tie);   /* next step a TIE: keep the notes to it */
}

/* MENU > CONTROL > STEP PREVIEW (1.2, Discussion #169): the UI asks for a step of a track to sound once (aud_req: step
 * << 8 | track + 1; ui_input.c cursor_move); with the transport stopped it plays here as the sequencer would play it,
 * through the track's sound: its notes or hits, accent, QNT SEQ (not its chance, ratchet repeats or locks), for a 1/16
 * at the track's GATE (seq_tick lets it go, stopped too). A SLIDE or TIE after it does not hold it. Nothing is recorded:
 * the step is only read */
static volatile uint16_t aud_req;
static __attribute__((noinline)) void seq_audition(void)
{
    uint32_t r = aud_req, i = (r & 0xFFu) - 1u, idx = r >> 8;
    track_t *t;
    uint16_t at;
    aud_req = 0;
    if (song.playing || cin_left || i >= NTRK || idx >= NSTEP)
        return;
    t = &trk[i];
    at = t->seq_idx;
    t->seq_idx = (uint16_t)idx;
    seq_step(t, &t->step[idx], idx, div_samples(2), SEQ_ROLLED);
    t->seq_idx = at;
    t->seq_hold = 0;
    t->rat_left = 0;
}

/* RATCH: the next part of the playing step once the sequencer is that far into it (seq_step played the first).
 * The step is read again: an edit to fewer parts (or another source in a song) ends the repeats */
static __attribute__((noinline)) void seq_ratchet(track_t *t, uint32_t period)
{
    const step_t *s = &seq_steps(t)[t->seq_idx];
    uint32_t hits = step_ratchet(s);
    if (t->rat_left >= hits) {
        t->rat_left = 0;
        return;
    }
    if (t->seq_pos < (hits - t->rat_left) * (step_samples(t, period, t->seq_idx) / hits))
        return;
    t->rat_left--;
    seq_step(t, s, t->seq_idx, period, SEQ_REP);
}

/* the nudge of step s in 1/NUDGE_DIV of the step (NUDGE, core.h) when it plays off its start: the track's QUANTIZE OFF,
 * a NOTE step that plays something, x1 (a ratcheted step's parts divide the step: on its start); else 0 */
static int32_t seq_nudge(const track_t *t, const step_t *s)
{
    if (t->p[P_SQNT] || s->time != ST_NOTE || (!s->n && !s->hit) || step_ratchet(s) != 1u)
        return 0;
    return step_nudge(s);
}

/* 1.5.6 (#213): the matrix's TIME on step idx: how late it plays (samples, 0: on time). A NOTE step that plays
 * something, x1 (a ratcheted step's parts divide the step, as NUDGE); its VEL and first note are the sources' VEL
 * and KEY (mod.c mod_time). Not inlined: once a step, off the audio ISR's loop */
static __attribute__((noinline)) uint32_t seq_time(track_t *t, uint32_t idx, uint32_t period)
{
    const step_t *s = &seq_steps(t)[idx];
    uint32_t vel = (s->flags & SF_ACCENT) ? 127u : (s->vel ? s->vel : 96u);
    if (s->time != ST_NOTE || (!s->n && !s->hit) || step_ratchet(s) != 1u)
        return 0;
    return mod_time(t, s->n ? s->note[0] : DRUM_LANE_NOTE[__builtin_ctz(s->hit) & (NLANE - 1u)], vel, period);
}

/* the automation a track plays: its slot's while a song plays (song_chain.c lanes; 0: a silent lane, none) */
static const motion_store_t *chain_motion(const track_t *t)
{
    uint32_t s = chain.lane[trk_index(t)];
    return !chain.running ? &motion : s < 4u ? &chain.source[s].motion : 0;
}

/* step idx plays: its chance (the one roll, as seq_step made it: a step that does not play applies no lock), the
 * automation and the locks before the notes (so a note-on reads them: eng_drum's KIT, ..), the notes live recording
 * already sounds left out (rskip), then its notes. On its start, or (NUDGE) at its start + its nudge */
static __attribute__((noinline)) void seq_play(track_t *t, uint32_t idx, uint32_t period)
{
    const step_t *s = &seq_steps(t)[idx];
    const motion_store_t *m = chain_motion(t);
    uint32_t skip = SEQ_ROLLED, i, k;
    if (seq_miss(t, s, idx))
        skip = SEQ_MISS;
    if (m)
        motion_step(t, idx, m, skip == SEQ_ROLLED);
    if (t->rskip_n && t->rskip_idx == idx) {
        for (k = 0; k < t->rskip_n; k++) {
            for (i = 0; i < s->n; i++)
                if (s->note[i] == t->rskip[k])
                    skip |= 1u << i;
            for (i = 0; i < NLANE; i++)
                if (((s->hit >> i) & 1u) && DRUM_LANE_NOTE[i] == t->rskip[k])
                    skip |= 1u << (8u + i);
        }
        t->rskip_n = 0;
    }
    seq_step(t, s, idx, period, skip);
}

/* QUANTIZE ON: step seq_idx plays on its start, or (1.5.6, #213) late by the matrix's TIME (not inlined, as seq_play) */
static __attribute__((noinline)) void seq_play_on(track_t *t, uint32_t period)
{
    uint32_t h = seq_time(t, t->seq_idx, period);
    if (h)
        t->nd_late = h + 1u;
    else
        seq_play(t, t->seq_idx, period);
}

/* NUDGE (1.2, #162; QUANTIZE OFF): a step plays at its start + nudge x DIV / 16. When a step starts its own late play
 * (nd_late) and the next step's early one (nd_early: that much before the end of this one) are latched; an early
 * play marks the step (nd_fired), whose start then plays nothing. A late play falls before the next start (at most
 * 7/16 of the step, the shortest swung step is 0.6 of it); an early one never before the late one of the step before.
 * Not across the end of a song row's pattern (the next row's pattern is not there yet): such a step plays on its
 * start. QUANTIZE ON (the default), or every nudge 0 (every older pattern): each step plays on its start, as before. */
static __attribute__((noinline)) void seq_nd_due(track_t *t, uint32_t period, uint32_t len, uint32_t cur_len, uint32_t n)
{
    if (t->nd_late != ND_NONE && (t->seq_pos >= t->nd_late - 1u || t->seq_pos >= cur_len)) {
        t->nd_late = ND_NONE;
        seq_play(t, t->seq_idx, period);
    }
    if (t->nd_early != ND_NONE && t->seq_pos >= t->nd_early - 1u && t->seq_pos != 0x7FFFFFFFu + n) {
        uint32_t nx = (t->seq_idx + 1u) % len;
        t->nd_early = ND_NONE;
        t->nd_fired = (uint8_t)(nx + 1u);
        seq_play(t, nx, period);
    }
}

static __attribute__((noinline)) void seq_nd_start(track_t *t, uint32_t period, uint32_t len)
{
    uint32_t nx = (t->seq_idx + 1u) % len;
    int32_t d;
    t->nd_early = ND_NONE;
    if (t->nd_fired == t->seq_idx + 1u) {
        ;
    } else {
        uint32_t h = seq_time(t, t->seq_idx, period);
        d = seq_nudge(t, &seq_steps(t)[t->seq_idx]);
        if (d > 0 || h)
            t->nd_late = (uint32_t)(d > 0 ? d : 0) * period / NUDGE_DIV + h + 1u;
        else
            seq_play(t, t->seq_idx, period);
    }
    t->nd_fired = 0;
    if ((!chain.running || nx) && (d = seq_nudge(t, &seq_steps(t)[nx])) < 0) {
        uint32_t at = step_samples(t, period, t->seq_idx), back = (uint32_t)-d * period / NUDGE_DIV;
        at = (at > back ? at - back : 0u) + 1u;
        t->nd_early = at < t->nd_late ? t->nd_late : at;
    }
}

#define TRK_PAT_STEPS 128u
#define TRK_PAT_SLOTS 10u
typedef struct { uint16_t w; } trk_pstep_t;
static trk_pstep_t trk_pat_lo[NTRK][9][TRK_PAT_STEPS];
static trk_pstep_t trk_pat_hi[NTRK][1][TRK_PAT_STEPS] __attribute__((section(".pool")));
static int16_t trk_pat_len[NTRK][TRK_PAT_SLOTS], trk_pat_div[NTRK][TRK_PAT_SLOTS];
static uint8_t trk_pat_init[NTRK], trk_pat_cur[NTRK], trk_pat_next[NTRK];
static volatile uint8_t pat_chain_home = 1u;
static volatile uint8_t autosave_req;

static trk_pstep_t *trk_pat_buf(uint32_t tr, uint32_t s)

{
    uint32_t ti = tr % NTRK, si = s % TRK_PAT_SLOTS;
    return si < 9u ? trk_pat_lo[ti][si] : trk_pat_hi[ti][0];
}

static void trk_pat_pack(trk_pstep_t *d, const step_t *s)
{
    d->w = (uint16_t)(((uint32_t)(s->note[0] & 0x7Fu)) |
                      ((uint32_t)(s->hit & 0x3Fu) << 7) |

                      ((uint32_t)(s->time & 3u) << 13) |
                      ((uint32_t)(s->n ? 1u : 0u) << 15));
}

static void trk_pat_unpack(step_t *d, const trk_pstep_t *s)
{
    uint32_t v = s->w;
    memset(d, 0, sizeof *d);
    d->note[0] = (uint8_t)(v & 0x7Fu);
    d->hit = (uint8_t)((v >> 7) & 0x3Fu);
    d->time = (uint8_t)((v >> 13) & 3u);
    d->n = (uint8_t)((v >> 15) & 1u);
    d->vel = 96u;
    d->probability = 100u;
}

static void trk_pat_ensure(uint32_t tr)
{
    uint32_t s, i;
    track_t *t = &trk[tr % NTRK];
    if (trk_pat_init[tr]) return;
    trk_pat_init[tr] = 1u;
    trk_pat_cur[tr] = 0u;
    for (s = 0; s < TRK_PAT_SLOTS; s++) {
        trk_pstep_t *buf = trk_pat_buf(tr, s);
        if (s == 0u) {
            for (i = 0; i < TRK_PAT_STEPS; i++) trk_pat_pack(&buf[i], &t->step[i]);
            trk_pat_len[tr][0] = t->p[P_SLEN];
            trk_pat_div[tr][0] = t->p[P_SDIV];
        } else {
            for (i = 0; i < TRK_PAT_STEPS; i++)
                buf[i].w = (uint16_t)(ST_REST << 13);
            trk_pat_len[tr][s] = 64;
            trk_pat_div[tr][s] = t->p[P_SDIV];
        }
    }
}

static uint8_t trk_lock;
static uint8_t copy_mode, copy_trk, copy_pat, copy_step;
static step_t copy_step_buf;
static uint8_t trk_chain_slot[NTRK][16];
static uint8_t trk_chain_bars[NTRK][16];
static uint8_t trk_chain_len[NTRK];
static uint8_t trk_chain_pos[NTRK];
static uint8_t trk_chain_cnt[NTRK];
static uint8_t trk_chain_hist_slot[3][NTRK][16];
static uint8_t trk_chain_hist_bars[3][NTRK][16];
static uint8_t trk_chain_hist_len[3][NTRK];

static uint8_t trk_chain_hist_idx, trk_chain_hist_cnt;

static uint8_t trk_pchain_eng[NTRK][16];
static uint8_t trk_pchain_pre[NTRK][16];
static uint8_t trk_pchain_bars[NTRK][16];
static uint8_t trk_pchain_len[NTRK];
static uint8_t trk_pchain_pos[NTRK];
static uint8_t trk_pchain_cnt[NTRK];
static uint8_t trk_pchain_req[NTRK];

static trk_pstep_t mut_base[NTRK][32];
static uint8_t mut_vel[NTRK][32];
static uint8_t mut_base_preset[NTRK];
static volatile uint8_t mut_preset_req[NTRK];

static int16_t mut_base_flt[NTRK], mut_base_rev[NTRK], mut_base_bpm;
static uint8_t mut_snap_ok[NTRK], mut_cur_amt[NTRK], mut_bars[NTRK], mut_epoch[NTRK];
static uint8_t mut_base_fx[NTRK][19], mut_base_fvar[NTRK][4];
static int16_t mut_base_gate[NTRK], mut_base_swing[NTRK];

static int mut_step_on(const step_t *st) { return st->time == ST_NOTE && (st->n || st->hit); }
static void mut_step_clear(step_t *st) { memset(st, 0, sizeof(step_t)); st->time = ST_REST; }
static void mut_restore_steps(uint32_t tr)
{
    uint32_t i;
    for (i = 0; i < 32u; i++) {
        trk_pat_unpack(&trk[tr].step[i], &mut_base[tr][i]);
        trk[tr].step[i].vel = mut_vel[tr][i] ? mut_vel[tr][i] : 96u;
    }
}

static uint8_t mut_scale_deg(const track_t *t, int32_t base_note, int32_t deg)
{
    uint16_t mask = SCALE_MASK[(uint32_t)t->p[P_SCALE] % 22u];
    int32_t root = t->p[P_ROOT] % 12, n = clamp(base_note, 28, 104);

    int32_t dir = deg >= 0 ? 1 : -1, left = deg >= 0 ? deg : -deg;
    mask = SCALE_MASK[(uint32_t)trk[0].p[P_SCALE] % 22u]; root = trk[0].p[P_ROOT] % 12;
    while (left > 0 && n > 28 && n < 104) {
        n += dir;
        if ((mask >> ((n - root + 120) % 12)) & 1u) left--;
    }
    return (uint8_t)clamp(n, 28, 104);
}
static int16_t mut_base_len[NTRK];
static void audilune_mutate_apply(uint32_t tr, uint32_t amt)
{
    track_t *t = &trk[tr %= NTRK];
    uint32_t style = (song.fx_var[tr][19u] + 2u) % 5u;
    uint32_t len, i, has_hits = 0u, epoch = mut_epoch[0];
    uint32_t sec = epoch % 8u, mov = epoch / 8u;
    int is_drum = drum_track(t);
    int is_bass = !is_drum && (tr == 1u || t->eng_req == 0u || t->eng_req == 2u);
    seq_release(t);
    if (!mut_snap_ok[tr]) {
        uint32_t any_snap = 0u, k;
        for (k = 0; k < NTRK; k++) if (mut_snap_ok[k]) any_snap = 1u;
        if (!any_snap) mut_base_bpm = song.g[G_BPM];
        for (i = 0; i < 32u; i++) {
            trk_pat_pack(&mut_base[tr][i], &t->step[i]);
            mut_vel[tr][i] = t->step[i].vel;

        }
        for (i = 0; i < 19u; i++) mut_base_fx[tr][i] = song.fx_val[tr][i];
        for (i = 0; i < 3u; i++) mut_base_fvar[tr][i] = song.fx_var[tr][10u + i];
        mut_base_fvar[tr][3u] = song.fx_var[tr][15u];
        mut_base_gate[tr] = t->p[P_SGATE];
        mut_base_swing[tr] = t->p[P_SSWING];
        mut_base_preset[tr] = t->preset;
        mut_base_flt[tr] = t->p[P_ED_FLT];
        mut_base_rev[tr] = t->p[P_REV];
        mut_base_len[tr] = t->p[P_SLEN];
        mut_snap_ok[tr] = 1u;
        mut_epoch[tr] = mut_bars[tr] = 0u;
        sec = mov = 0u;
    }
    if (amt == 0u) {
        uint32_t any_left = 0u, k, e = eng_idx(t->eng_req);
        mut_restore_steps(tr);
        if (t->preset != mut_base_preset[tr] && ENGINES[e]->npresets) {
            uint8_t rp = mut_base_preset[tr] % ENGINES[e]->npresets;
            t->preset = rp;
            mut_preset_req[tr] = (uint8_t)(rp + 1u);
        }
        for (i = 0; i < 19u; i++) song.fx_val[tr][i] = mut_base_fx[tr][i];
        for (i = 0; i < 3u; i++) song.fx_var[tr][10u + i] = mut_base_fvar[tr][i];
        song.fx_var[tr][15u] = mut_base_fvar[tr][3u];
        t->p[P_SGATE] = mut_base_gate[tr];
        t->p[P_SSWING] = mut_base_swing[tr];
        t->p[P_ED_FLT] = mut_base_flt[tr];
        t->p[P_REV] = mut_base_rev[tr];
        if (mut_base_len[tr] >= 1) t->p[P_SLEN] = mut_base_len[tr];
        mut_snap_ok[tr] = mut_cur_amt[tr] = mut_epoch[tr] = mut_bars[tr] = 0u;
        for (k = 0; k < NTRK; k++) if (mut_snap_ok[k]) any_left = 1u;
        if (!any_left && mut_base_bpm >= 40) song.g[G_BPM] = mut_base_bpm;
        return;
    } else {
        int32_t sgn = ((epoch + tr) & 1u) ? 1 : -1;
        t->p[P_SGATE] = (int16_t)clamp((int32_t)mut_base_gate[tr] + (sgn * (int32_t)amt) / 5, 12, 127);
        t->p[P_SSWING] = (int16_t)clamp((int32_t)mut_base_swing[tr] + ((int32_t)(sec & 3u) * (int32_t)amt) / 16, 0, 75);
        for (i = 0; i < 19u; i++) {
            if (song.fx_on[tr] & (1u << i)) {
                int32_t delta = (((int32_t)((epoch * 13u + i * 29u) & 31u) - 16) * (int32_t)amt) / 64;
                song.fx_val[tr][i] = (uint8_t)clamp((int32_t)mut_base_fx[tr][i] + delta, 1, 127);
            }
        }
        for (i = 0; i < 3u; i++) {
            int32_t base_b = mut_base_fvar[tr][i] ? (int32_t)mut_base_fvar[tr][i] : 64;
            int32_t off = (((int32_t)((epoch * 19u + i * 37u + style * 11u) & 63u) - 32) * (int32_t)amt) / 127;
            song.fx_var[tr][10u + i] = (uint8_t)clamp(base_b + off, 1, 127);
        }
        {
            int32_t base_p = mut_base_fvar[tr][3u] ? (int32_t)mut_base_fvar[tr][3u] : 64;
            int32_t poff = (sgn * (int32_t)((sec + 1u) * 6u) * (int32_t)amt) / 127;
            song.fx_var[tr][15u] = (uint8_t)clamp(base_p + poff, 1, 127);
        }
    }
    mut_cur_amt[tr] = (uint8_t)amt;

    mut_restore_steps(tr);
    if (amt >= 102u) {
        static const int16_t POLY_L[4] = {12, 24, 32, 48};
        if (sec == 3u || sec == 5u) t->p[P_SLEN] = POLY_L[(mov + tr) & 3u];
        else if (mut_base_len[tr] >= 1) t->p[P_SLEN] = mut_base_len[tr];
    } else if (mut_base_len[tr] >= 1) {
        t->p[P_SLEN] = mut_base_len[tr];
    }
    len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);
    for (i = 0; i < len; i++) if (mut_step_on(&t->step[i])) has_hits = 1u;
    if (!is_drum && amt >= 56u && ENGINES[eng_idx(t->eng_req)]->npresets > 1u && (mov > 0u || sec == 2u || sec == 3u || sec == 5u)) {
        uint32_t e = eng_idx(t->eng_req);
        uint8_t np = ENGINES[e]->npresets;
        uint8_t tgt_p = (uint8_t)((mut_base_preset[tr] + mov + (sec == 3u ? 1u : (sec == 5u ? 2u : 0u))) % np);
        if (t->preset != tgt_p) {
            t->preset = tgt_p;
            mut_preset_req[tr] = (uint8_t)(tgt_p + 1u);
        }
    }
    t->p[P_ED_FLT] = (int16_t)clamp((int32_t)mut_base_flt[tr] + (((style <= 1u ? -14 : (style >= 3u ? 16 : 0)) + ((sec == 0u || sec == 6u) ? -10 : (sec == 2u || sec == 5u ? 16 : 0))) * (int32_t)amt) / 127, -64, 63);
    t->p[P_REV] = (int16_t)clamp((int32_t)mut_base_rev[tr] + (((style <= 1u ? 28 : (style >= 3u ? -8 : 8)) + ((sec == 0u || sec == 6u) ? 20 : 0)) * (int32_t)amt) / 127, 0, 127);
    t->p[P_DLY] = (int16_t)clamp((int32_t)song.fx_val[tr][1u] + (((style <= 1u || sec == 0u || sec == 6u) ? 24 : 10) * (int32_t)amt) / 127, 0, 127);
    t->p[P_CHOR] = (int16_t)clamp((int32_t)song.fx_val[tr][2u] + (((sec == 2u || sec == 5u) ? 22 : 12) * (int32_t)amt) / 127, 0, 127);
    t->p[P_ATK] = (int16_t)clamp((int32_t)TP[P_ATK].def + (((sec == 0u || sec == 6u) ? 28 : 0) * (int32_t)amt) / 127, 0, 127);
    t->p[P_DEC] = (int16_t)clamp((int32_t)TP[P_DEC].def + (((style >= 3u) ? -16 : 18) * (int32_t)amt) / 127, 0, 127);
    t->p[P_REL] = (int16_t)clamp((int32_t)TP[P_REL].def + (((sec == 0u || sec == 6u || style <= 1u) ? 26 : 0) * (int32_t)amt) / 127, 0, 127);
    t->p[P_LRATE] = (int16_t)clamp((int32_t)TP[P_LRATE].def + (((style >= 3u) ? 24 : 8) * (int32_t)amt) / 127, 0, 127);
    t->p[P_LD_FLT] = (int16_t)clamp((((sec == 2u || sec == 5u) ? 22 : 12) * (int32_t)amt) / 127, -64, 63);
    if (!has_hits) {
        uint8_t root = (uint8_t)((is_bass ? 36 : 60) + (t->p[P_ROOT] % 12));
        for (i = 0; i < len; i++) {
            mut_step_clear(&t->step[i]);
            if (is_drum) {
                uint8_t hm = ((i % 4u) == 0u ? 1u : 0u) | ((i % 8u) == 4u ? 2u : 0u) | ((i % 2u) == 1u ? 4u : 0u);
                if (hm) { t->step[i].time = ST_NOTE; t->step[i].hit = hm; t->step[i].vel = (hm & 3u) ? 104 : 72; }
            } else if (is_bass) {
                if ((i % 4u) == 0u || ((i % 8u) == 6u && amt >= 40u)) {
                    uint8_t nn = mut_scale_deg(t, root, (i % 8u) == 6u ? 4 : 0);
                    t->step[i].time = ST_NOTE; t->step[i].n = 1;
                    t->step[i].note[0] = nn > 78u ? (uint8_t)(nn - 12u) : nn;
                    t->step[i].vel = (i % 4u) == 0u ? 110 : 88;
                }
            } else if ((i % 2u) == 0u) {
                static const int8_t ARP_D[8] = {0, 2, 4, 7, 4, 2, 5, 4};
                uint8_t nn = mut_scale_deg(t, root, ARP_D[(i / 2u + mov) & 7u]);
                t->step[i].time = ST_NOTE; t->step[i].n = 1; t->step[i].note[0] = nn > 78u ? (uint8_t)(nn - 12u) : nn; t->step[i].vel = 92;
            }
        }
    }
    {
        uint8_t root = (uint8_t)((is_bass ? 36 : 60) + (t->p[P_ROOT] % 12));
        int32_t sec_shift = (sec == 3u) ? 4 : (sec == 2u || sec == 5u) ? 2 : (sec == 6u ? -2 : 0);
        int do_arp = !is_drum && !is_bass && (amt >= 32u) && (sec == 0u || sec == 2u || sec == 5u || sec == 6u || style >= 3u);
        for (i = 0; i < len; i++) {
            uint32_t h = (i * 73u + (epoch + 1u) * 137u + tr * 29u + style * 53u) & 0xFFu;
            uint32_t thresh = amt * 2u;
            int is_anchor = (i % 4u) == 0u, is_fill = (len >= 8u && i >= len - 4u);
            int sparse_sec = (sec == 0u || sec == 6u || sec == 7u || style <= 1u);
            if (is_anchor && style == 2u && sec != 6u) thresh = thresh * 40u / 100u;
            if (h >= thresh && !(is_drum && (sec == 6u || is_fill))) continue;
            if (is_drum) {
                if (sec == 6u) {
                    if (amt >= 72u || (i % 4u) != 2u) mut_step_clear(&t->step[i]);
                    else { t->step[i].time = ST_NOTE; t->step[i].hit = 4u; t->step[i].vel = 62; }
                } else if (sparse_sec) {
                    if (!is_anchor) mut_step_clear(&t->step[i]);
                    else { t->step[i].time = ST_NOTE; t->step[i].hit = 1u; t->step[i].vel = 94; }
                } else if (is_fill && (sec == 2u || sec == 3u || sec == 5u)) {
                    t->step[i].time = ST_NOTE;
                    t->step[i].hit = (uint8_t)((1u << (1u + ((i + mov) & 3u))) | ((i & 1u) ? 8u : 0u));
                    t->step[i].vel = (uint8_t)clamp(88 + (int32_t)(i - (len - 4u)) * 9, 80, 126);
                } else if (!mut_step_on(&t->step[i]) && ((i % 2u) == 0u || (h & 1u) == 0u)) {
                    t->step[i].time = ST_NOTE; t->step[i].hit = (uint8_t)(1u << (((i >> 1) + epoch) & 7u)); t->step[i].vel = 96;
                } else if (mut_step_on(&t->step[i])) {
                    if (sec == 2u || sec == 5u || style >= 3u) t->step[i].hit |= (uint8_t)(1u << (2u + ((i + mov) & 3u)));
                    t->step[i].vel = (uint8_t)clamp((style >= 3u ? 102 : 86) + (int32_t)(h & 23u), 72, 126);
                }
            } else if (is_bass) {
                static const int8_t BASS_D[8] = {0, 0, 7, 0, 5, 4, 7, -1};

                if (sparse_sec && !is_anchor) {
                    mut_step_clear(&t->step[i]);
                } else if (is_anchor || (amt >= 48u && ((i % 2u) == 0u || (h & 3u) == 0u))) {
                    int32_t deg = is_anchor ? ((sec == 3u) ? 3 : 0) : BASS_D[(i + mov) & 7u];
                    t->step[i].time = ST_NOTE; t->step[i].n = 1;
                    t->step[i].note[0] = (uint8_t)clamp((int32_t)mut_scale_deg(t, root, deg), 28, 55);
                    t->step[i].vel = is_anchor ? 112 : 86;
                }
            } else if (sparse_sec && !is_anchor && (h & 3u) != 0u) {
                mut_step_clear(&t->step[i]);
            } else if (do_arp || (!mut_step_on(&t->step[i]) && (h & 1u) == 0u)) {
                static const int8_t ARP_P[4][8] = {{0,2,4,7,9,7,4,2},{0,4,7,9,7,4,2,-1},{7,4,2,0,2,4,7,11},{0,2,4,5,7,9,11,14}};
                uint8_t anc = mut_step_on(&t->step[i & ~3u]) ? t->step[i & ~3u].note[0] : root;
                int32_t deg = ARP_P[(mov + tr) & 3u][i & 7u] + sec_shift;
                uint8_t n0 = (style == 4u && (h & 4u)) ? (uint8_t)clamp((int32_t)anc + deg + 1, 28, 78) : mut_scale_deg(t, anc, deg);
                if (style == 0u || sec == 0u) n0 = (uint8_t)clamp((int32_t)n0 + 12, 36, 78);
                while (n0 > 78u) n0 = (uint8_t)(n0 - 12u);
                t->step[i].time = ST_NOTE; t->step[i].n = 1; t->step[i].note[0] = n0;
                if ((sec == 2u || sec == 5u) && tr >= 2u && is_anchor) {
                    uint8_t n1 = mut_scale_deg(t, n0, 2), n2 = mut_scale_deg(t, n0, 4);
                    while (n1 > 78u) n1 = (uint8_t)(n1 - 12u);
                    while (n2 > 78u) n2 = (uint8_t)(n2 - 12u);
                    t->step[i].n = 3; t->step[i].note[1] = n1; t->step[i].note[2] = n2;
                }
                t->step[i].vel = (uint8_t)clamp((sparse_sec ? 56 : 88) + (int32_t)(h & 31u), 42, 122);
            } else if (mut_step_on(&t->step[i])) {
                static const int8_t MEL_I[8] = {-2, -1, 1, 2, 3, 4, 5, 7};
                uint8_t n0 = mut_scale_deg(t, t->step[i].note[0], MEL_I[(h >> 2) & 7u] + sec_shift);
                while (n0 > 78u) n0 = (uint8_t)(n0 - 12u);
                t->step[i].note[0] = n0;
                if (t->step[i].n > 1u) {
                    uint8_t n1 = mut_scale_deg(t, n0, 2);
                    while (n1 > 78u) n1 = (uint8_t)(n1 - 12u);
                    t->step[i].note[1] = n1;
                }
                if (t->step[i].n > 2u) {
                    uint8_t n2 = mut_scale_deg(t, n0, 4);
                    while (n2 > 78u) n2 = (uint8_t)(n2 - 12u);
                    t->step[i].note[2] = n2;
                }
            }
        }
    }
}

static void trk_chain_hist_push(void)

{
    uint32_t tr, i;
    if (trk_chain_hist_idx < 2u) trk_chain_hist_idx++;

    else {
        uint32_t k;
        for (k = 0; k < 2u; k++) {
            for (tr = 0; tr < NTRK; tr++) {
                trk_chain_hist_len[k][tr] = trk_chain_hist_len[k + 1u][tr];
                for (i = 0; i < 16u; i++) {
                    trk_chain_hist_slot[k][tr][i] = trk_chain_hist_slot[k + 1u][tr][i];
                    trk_chain_hist_bars[k][tr][i] = trk_chain_hist_bars[k + 1u][tr][i];

                }

            }
        }
    }
    for (tr = 0; tr < NTRK; tr++) {
        trk_chain_hist_len[trk_chain_hist_idx][tr] = trk_chain_len[tr];
        for (i = 0; i < 16u; i++) {
            trk_chain_hist_slot[trk_chain_hist_idx][tr][i] = trk_chain_slot[tr][i];
            trk_chain_hist_bars[trk_chain_hist_idx][tr][i] = trk_chain_bars[tr][i];
        }
    }
    trk_chain_hist_cnt = trk_chain_hist_idx;
}

static void trk_pat_apply(uint32_t tr, uint32_t dst)
{
    track_t *t = &trk[tr % NTRK];
    trk_pstep_t *cbuf, *dbuf;
    uint32_t cur, i;
    tr %= NTRK;
    dst %= TRK_PAT_SLOTS;
    trk_pat_ensure(tr);
    cur = trk_pat_cur[tr] % TRK_PAT_SLOTS;
    cbuf = trk_pat_buf(tr, cur);
    dbuf = trk_pat_buf(tr, dst);
    for (i = 0; i < TRK_PAT_STEPS; i++) trk_pat_pack(&cbuf[i], &t->step[i]);
    trk_pat_len[tr][cur] = t->p[P_SLEN];
    trk_pat_div[tr][cur] = t->p[P_SDIV];
    for (i = 0; i < TRK_PAT_STEPS; i++) trk_pat_unpack(&t->step[i], &dbuf[i]);
    for (i = TRK_PAT_STEPS; i < NSTEP; i++) {
        memset(&t->step[i], 0, sizeof(step_t));
        t->step[i].time = ST_REST;
    }
    t->p[P_SLEN] = trk_pat_len[tr][dst];
    t->p[P_SDIV] = trk_pat_div[tr][dst];
    trk_pat_cur[tr] = (uint8_t)dst;
    trk_pat_next[tr] = 0u;
}
static int trk_pat_has_notes(uint32_t tr, uint32_t s)
{
    uint32_t i;
    tr %= NTRK;
    s %= TRK_PAT_SLOTS;
    if (!trk_pat_init[tr] || s == (trk_pat_cur[tr] % TRK_PAT_SLOTS)) {
        const track_t *t = &trk[tr];
        for (i = 0; i < TRK_PAT_STEPS; i++)
            if (t->step[i].time == ST_NOTE && (t->step[i].n || t->step[i].hit))
                return 1;
        return 0;
    } else {
        const trk_pstep_t *buf = trk_pat_buf(tr, s);
        for (i = 0; i < TRK_PAT_STEPS; i++) {
            uint32_t v = buf[i].w;
            if (((v >> 13) & 3u) == ST_NOTE && (((v >> 15) & 1u) || ((v >> 7) & 0x3Fu)))
                return 1;
        }
        return 0;

    }
}

static uint32_t trk_pat_avail(uint32_t tr)

{
    (void)tr;
    return TRK_PAT_SLOTS;
}

/* step seq_idx starts (seq_tick; top: PLAY's or a SONG section's first): a loop's first counts it (seq_cond_miss), a
 * recorded note held ties into it (not inlined: once a step, off the audio ISR's loop) */
static __attribute__((noinline)) void seq_enter(track_t *t, uint32_t top, uint32_t len)
{
    uint32_t tr = trk_index(t);
    if (!t->seq_idx) {
        if (tr < NTRK) {
            if (trk_pat_next[tr]) {
                trk_pat_apply(tr, (uint32_t)trk_pat_next[tr] - 1u);
                len = (uint32_t)(t->p[P_SLEN] ? t->p[P_SLEN] : 1);
            } else if (trk_chain_len[tr] > 1u && !(song.rec & (1u << tr))) {
                uint32_t pos = trk_chain_pos[tr] % trk_chain_len[tr];
                uint32_t hold = trk_chain_bars[tr][pos] ? trk_chain_bars[tr][pos] : 1u;
                if (++trk_chain_cnt[tr] >= hold) {
                    uint32_t npos = (pos + 1u) % trk_chain_len[tr];
                    uint32_t dst = trk_chain_slot[tr][npos] % TRK_PAT_SLOTS;
                    trk_chain_pos[tr] = (uint8_t)npos;
                    trk_chain_cnt[tr] = 0u;
                    if (dst != (trk_pat_cur[tr] % TRK_PAT_SLOTS)) {
                        trk_pat_apply(tr, dst);
                        len = (uint32_t)(t->p[P_SLEN] ? t->p[P_SLEN] : 1);
                    }
                }
            } else if (trk_chain_len[tr] > 0u && (song.rec & (1u << tr))) {
                uint32_t pos = (trk_chain_len[tr] - 1u) % 16u;
                if (trk_chain_bars[tr][pos] < 16u) trk_chain_bars[tr][pos]++;
            }
            if (mut_snap_ok[tr] || ((song.fx_on[tr] & (1u << 19u)) && song.fx_val[tr][19u] > 0u)) {
                uint32_t tgt = (song.fx_on[tr] & (1u << 19u)) ? song.fx_val[tr][19u] : 0u;
                uint32_t style = (song.fx_var[tr][19u] + 2u) % 5u;
                uint32_t period = (style <= 1u) ? 8u : (style == 2u) ? 4u : 2u;
                if (tgt == 0u && mut_cur_amt[tr] > 0u) {
                    uint32_t next_amt = mut_cur_amt[tr] > 42u ? (uint32_t)mut_cur_amt[tr] - 42u : 0u;
                    audilune_mutate_apply(tr, next_amt);
                } else if (tgt > 0u && ++mut_bars[tr] >= period) {
                    mut_bars[tr] = 0u;
                    mut_epoch[tr]++;
                    audilune_mutate_apply(tr, tgt);
                }
            }
        }
        t->cond_loop = (uint8_t)(top || t->cond_loop + 1u >= COND_LOOPS ? 0u : t->cond_loop + 1u);
    }
    if (tr < NTRK && (song.rec & (1u << tr)) && (song.fx_on[tr] & (1u << 19u)) && song.fx_val[tr][19u] > 0u) {
        uint32_t sidx = t->seq_idx % TRK_PAT_STEPS;
        trk_pstep_t *pbuf = trk_pat_buf(tr, trk_pat_cur[tr] % TRK_PAT_SLOTS);
        if (sidx < 32u) {
            trk_pat_pack(&mut_base[tr][sidx], &t->step[sidx]);
            mut_vel[tr][sidx] = t->step[sidx].vel;
        }
        trk_pat_pack(&pbuf[sidx], &t->step[sidx]);

        trk_pat_len[tr][trk_pat_cur[tr] % TRK_PAT_SLOTS] = t->p[P_SLEN];
    }
    if (0) {
        uint32_t ms;
        for (ms = 0; ms < 2u; ms++) {

            const mod2600_patch_t *mp = &mod2600.slot[ms];
            uint32_t otr = mp->out_trk % NTRK;
            track_t *ot = &trk[otr];
            uint32_t ci, sh_v = ((t->seq_idx * 73u + ms * 37u + 19u) & 63u);
            int32_t flt = ((int32_t)mp->fader[3] - 50) * 63 / 50;
            int32_t pit = ((int32_t)mp->fader[0] - 50) * 24 / 50;
            int32_t dist = ((int32_t)mp->fader[1] * 127) / 100;
            for (ci = 0; ci < 6u; ci++) {
                uint8_t cs = mp->cable_src[ci], cd = mp->cable_dst[ci];
                if (cs == 3u && cd == 4u) flt += (((int32_t)sh_v - 32) * (int32_t)mp->fader[2]) / 80;
                else if (cs == 3u && cd == 1u) pit += (((int32_t)sh_v - 32) * (int32_t)mp->fader[2]) / 160;
                else if (cs == 2u && cd == 4u) flt += ((int32_t)mp->fader[1] - 50) / 2;
                else if (cs == 5u && cd == 1u) pit += ((int32_t)mp->fader[4] - 50) / 3;
                else if (cs == 5u && cd == 6u) ot->p[P_DEC] = (int16_t)clamp(20 + (int32_t)mp->fader[4], 10, 127);

            }
            if (otr == tr || mod2600.view == ms + 1u) {
                ot->p[P_ED_FLT] = (int16_t)clamp(flt, -64, 63);
                ot->p[P_ED_PIT] = (int16_t)clamp(pit, -64, 63);
                ot->p[P_DIST] = (int16_t)clamp(dist, 0, 127);
                ot->p[P_LEVEL] = (int16_t)clamp(((int32_t)mp->fader[5] * 127) / 100, 0, 127);
            }
            if (mp->in_src >= 1u && (mp->in_src - 1u) == tr && mut_step_on(&t->step[t->seq_idx % len])) {
                uint32_t olen = (uint32_t)clamp(ot->p[P_SLEN], 1, NSTEP);
                uint32_t osi = t->seq_idx % olen;
                uint8_t root = (uint8_t)(60 + (ot->p[P_ROOT] % 12));
                uint8_t note = mut_scale_deg(ot, root, (int32_t)(sh_v & 7u) * 2 - 4);
                ot->step[osi].time = ST_NOTE;
                ot->step[osi].n = 1;
                ot->step[osi].note[0] = note;
                ot->step[osi].vel = (uint8_t)clamp(64 + (int32_t)(mp->fader[5] / 2u), 48, 124);
            }
        }
    }
    rec_hold(t, t->seq_idx, len);
}

static uint8_t trk_pchain_qsub[NTRK];

static void seq_tick(track_t *t, uint32_t n)
{

    uint32_t period, len, top;
    if (song.g[G_CLOCK])

        n = midi_grid_advance(&midi_seq_grid[trk_index(t)], n, (uint32_t)t->p[P_SDIV]);
    if (t->seq_n && !t->seq_hold) {
        if (t->seq_off <= n)

            seq_release(t);
        else
            t->seq_off -= n;
    }

    if (!song.playing)
        return;
    period = div_samples((uint32_t)t->p[P_SDIV]);
    len = (uint32_t)t->p[P_SLEN];
    len = len ? len : 1u;
    t->seq_pos += n;
    {
        uint32_t tr = trk_index(t);
        uint32_t cl = step_samples(t, period, t->seq_idx);
        uint32_t qsub = cl ? ((t->seq_pos * 4u) / cl) : 0u;
        if (qsub > 3u) qsub = 3u;
        if (qsub != trk_pchain_qsub[tr]) {
            trk_pchain_qsub[tr] = (uint8_t)qsub;
            if (trk_pchain_len[tr] > 1u && !(song.rec & (1u << tr))) {
                uint32_t pos = trk_pchain_pos[tr] % trk_pchain_len[tr];
                uint32_t hold = trk_pchain_bars[tr][pos] ? trk_pchain_bars[tr][pos] : 1u;
                if (++trk_pchain_cnt[tr] >= hold) {
                    uint32_t npos = (pos + 1u) % trk_pchain_len[tr];
                    trk_pchain_pos[tr] = (uint8_t)npos;
                    trk_pchain_cnt[tr] = 0u;
                    trk_pchain_req[tr] = (uint8_t)(npos + 1u);
                }
            } else if (trk_pchain_len[tr] > 0u && (song.rec & (1u << tr))) {
                uint32_t pos = (trk_pchain_len[tr] - 1u) % 16u;
                if (trk_pchain_bars[tr][pos] < 250u) trk_pchain_bars[tr][pos]++;
            }
        }
    }
    for (;;) {
        uint32_t tr = trk_index(t);
        uint32_t tt_on = 0u;
        uint32_t tt_spd = 0u;
        uint32_t cur_len = step_samples(t, period, t->seq_idx);
        if (tt_on) {
            if (tt_spd == 1u) cur_len *= 2u;
            else if (tt_spd == 2u) cur_len = (cur_len * 2u) / 3u;
            else if (tt_spd == 3u) cur_len /= 2u;
            else if (tt_spd == 4u) cur_len /= 4u;
            if (cur_len < 64u) cur_len = 64u;

        }
        if (t->nd_late | t->nd_early)
            seq_nd_due(t, period, len, cur_len, n);

        if (t->seq_pos < cur_len && t->seq_pos != 0x7FFFFFFFu + n)
            break;
        top = t->seq_pos >= 0x7FFFFFFFu;            /* (PLAY, a SONG section: its first step) */
        t->seq_pos = top ? (chain.running ? chain.carry : 0u) : t->seq_pos - cur_len;
        if (!top && tt_on && song.fx_val[tr][15u] < 64u)
            t->seq_idx = (uint16_t)((t->seq_idx + len - 1u) % len);
        else
            t->seq_idx = (uint16_t)((t->seq_idx + 1u) % len);
        seq_enter(t, top, len);
        if (t->p[P_SQNT] && !t->nd_fired)
            seq_play_on(t, period);                 /* QUANTIZE ON: every step on its start, as before 1.2 */
        else
            seq_nd_start(t, period, len);
    }
    if (t->rat_left)
        seq_ratchet(t, period);
}

/* MIDI in: the track a channel plays (0..15): G_ROUTE CH1-4 (0) channels 1..4 their parts (5..16 never get
 * here: midi_event drops them), SEL (1) every channel the selected track; CH5-8 .. CH13-16 (2..4) as CH1-4 on
 * their four channels (midi_base); TRACK (5, 1.5.5) the first track set to the channel, else the first set to OMNI, else
 * none (dropped as a channel outside a block) */
static uint8_t midi_route;                 /* the G_ROUTE events_block last saw (a change to a block: midi_route_block;
                                            * MIDI_ROUTE_AGAIN: TRACK's channels changed, the same again) */
#define MIDI_ROUTE_AGAIN 0xFFu
static int32_t midi_slot(uint32_t ch)      /* the track channel ch plays, -1 none (and with SEL) */
{
    int32_t b = midi_base(), omni = -1;
    uint32_t i;
    if (b != -2)
        return b >= 0 && ch - (uint32_t)b < NPART ? (int32_t)(ch - (uint32_t)b) : -1;
    for (i = 0; i < NPART; i++) {
        uint32_t c = mch_get(i);

        if (c == ch)
            return (int32_t)i;
        if (c == MCH_OMNI && omni < 0)
            omni = (int32_t)i;
    }
    return omni;
}
static int midi_in_block(uint32_t ch) { return midi_slot(ch) >= 0; }   /* ch is heard by a track (never with SEL) */
static track_t *midi_track(uint32_t ch)
{
    int32_t k = midi_slot(ch);
    return k >= 0 ? &trk[k] : TSEL;
}

#include "midi_control.c"
#include "midi_clock.c"

/* the count-in: its first beat now (accented) */
static __attribute__((noinline)) void cin_begin(void)
{
    cin_total = cin_left = (uint8_t)(4u * cin_bars);
    cin_pos = 0;
    memset(cin_n, 0, sizeof cin_n);
    click_req = 2;
}
/* n samples on: a beat ends; the last one starts the sequencer (in this block, before seq_tick: step 0 with it) */
static __attribute__((noinline)) void cin_block(uint32_t n)
{
    uint32_t b = click_beat_len();
    cin_pos += n;
    if (cin_pos < b)
        return;
    cin_pos -= b;
    cin_pos = cin_pos < b ? cin_pos : 0u;
    if (--cin_left) {
        click_req = (uint8_t)((cin_total - cin_left) % 4u ? 1u : 2u);
        return;
    }
    seq_start();
    cin_flush = 1;
}
/* the count-in's kept notes onto step 1, which has just started (events_block, after seq_tick): as if played now */
static __attribute__((noinline)) void cin_record(void)
{
    uint32_t i, k;
    cin_flush = 0;
    for (i = 0; i < NTRK; i++) {
        track_t *t = &trk[i];
        for (k = 0; k < cin_n[i]; k++)
            if (rec_on(t)) {
                rec_note(t, cin_note[i][k], cin_vel[i][k]);
                if ((cin_up[i] >> k) & 1u)
                    rec_release(t, cin_note[i][k]);
            }
        cin_n[i] = 0;
    }
}
/* the metronome's beat: adv samples on while the transport runs (click.c sounds it in this block) */
static void click_tick(uint32_t adv)
{
    if (song.g[G_CLOCK]) adv = midi_grid_advance(&midi_click_grid, adv, 2u);
    uint32_t p = div_samples(2), beat = 0;
    if (clk_pos == CLK_START) {
        clk_pos = 0;
        clk_step = 0;
        beat = 2;
    } else {
        clk_pos += adv;
        while (clk_pos >= p) {                      /* (as seq_tick: the remainder kept) */
            clk_pos -= p;
            clk_step = (clk_step + 1u) & 15u;
            if (!(clk_step & 3u))
                beat = clk_step ? 1u : 2u;
        }
    }
    if (beat && click_wanted())
        click_req = (uint8_t)beat;
}
/* the beat of the bar the click is on (0..3: 0 the accented first), -1 stopped: the count-in's, else the playing
 * transport's (clk_step, internal or external clock). It moves in the block a beat clicks in (the header's metronome,
 * ui_draw.c, swings on it; CLICK OFF it moves all the same) */
static int32_t click_beat_now(void)
{
    if (cin_left)
        return (int32_t)((uint32_t)(cin_total - cin_left) % 4u);
    if (!song.playing)
        return -1;
    return clk_pos == CLK_START ? 0 : (int32_t)(clk_step >> 2);
}

/* everything that happens between two rendered blocks */
static void events_block(uint32_t n)
{
    uint32_t i, pr, seq_n = n;
    uint32_t clock_mode = (uint32_t)song.g[G_CLOCK];
    if (midi_clock.mode != clock_mode) {
        seq_stop();
        memset(&midi_clock, 0, sizeof midi_clock);
        midi_clock.mode = (uint8_t)clock_mode;
        midi_beat_samples = 0;
    }
    if (cin_left && !clock_mode)
        cin_block(n);
    if (transport_req == 1u) {
        if (clock_mode)
            midi_clock_transport(0xFAu, fm1_ms);
        else if (cin_left)
            ;                                       /* counting in already (the UI's PLAY stops it: seq_counting) */
        else if (cin_bars && (song.rec & ~step_record_mask) && !song.playing && !chain.armed)
            cin_begin();                            /* recording from stop: the count-in first */
        else
            seq_start();
        transport_req = 0;
    } else if (transport_req == 2u) {
        seq_stop();
        transport_req = 0;
    } else if (transport_req == 3u) {                 /* GLO + PLAY: from the top without stopping (INT clock) */
        if (!clock_mode) {
            seq_stop();
            seq_start();
        }
        transport_req = 0;
    }
    if (midi_route != (uint8_t)song.g[G_ROUTE]) {     /* ROUT changed: a block lets go of the other channels */
        midi_route = (uint8_t)song.g[G_ROUTE];
        if (midi_route != ROUTE_SEL)
            midi_route_block();
    }
    pr = panic_req;
    panic_req = 0;
    if (midi_in_overflow) {                            /* a lost note-off must never leave a held note */
        mi_r = mi_w;
        memset(midi_sel_on, 0, sizeof midi_sel_on);
        memset(midi_ch, 0, sizeof midi_ch);
        memset(midi_owners, 0, sizeof midi_owners);
        memset(mchord, 0, sizeof mchord);
        midi_hint = 0;
        for (i = 0; i < NTRK; i++) {
            trk[i].rh_n = trk[i].rskip_n = 0;
            trk[i].seq_n = trk[i].seq_hold = trk[i].slide_glide = trk[i].rat_left = 0;
        }
        pr |= (1u << NTRK) - 1u;
        RING_PUBLISH();
        midi_in_overflow = 0;
    }
    for (i = 0; i < NTRK; i++) {
        track_t *t = &trk[i];
        if ((pr >> i) & 1u) {
            midi_forget_track(i);
            trk_all_off(t);
            t->nheld = 0;
            t->arp_phys = 0;
            arp_forget(t);
        }
        engine_block(t);                              /* engine switch: fade, then switch (voice.c) */
        /* ARP turned off, or HOLD released with no key down: drop the latched chord */
        if ((t->armp && !t->p[P_AMODE]) || (t->aholdp && !t->p[P_AHOLD] && !t->arp_phys)) {
            t->nheld = 0;
            if (!t->p[P_AMODE])
                t->arp_phys = 0;
            if (t->arp_note)
                arp_silence(t);
        }
        t->armp = t->p[P_AMODE];
        t->aholdp = t->p[P_AHOLD];
    }
    keyboard_block();
    if (kt_seq != kt_done)
        kt_block();
    while (mi_r != mi_w) {                            /* USB-MIDI (and TRS) in */
        uint32_t at = mi_r % MQ, pkt = midi_in_q[at], status = (pkt >> 8) & 0xFFu;
        uint32_t st = status & 0xF0u, ch = status & 0x0Fu;
        uint32_t d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu;
        uint32_t source = midi_in_source[at] ? midi_in_source[at] : 1u, ms = midi_in_ms[at];
        mi_r++;
        if (status >= 0xF8u) {
            if (clock_mode == source) {
                if (status == 0xF8u)
                    midi_clock_pulse(ms);
                else
                    midi_clock_transport(status, ms);
            }
        } else
            midi_event(st, ch, d1, d2);
    }
    if (clock_mode) {
        seq_n = 0;
        if (song.playing) {
            uint32_t last = midi_clock.have_pulse ? midi_clock.last_ms : midi_clock.start_ms;
            if (fm1_ms - last > 500u) {
                seq_stop();                         /* cable loss must not leave a running held note */
                midi_clock.tempo_valid = 0;
                clock_lost = (uint8_t)clock_mode;
            } else
                seq_n = midi_clock_advance(fm1_ms);
        }
    }
    if (aud_req)
        seq_audition();                               /* (STEP PREVIEW: a step sounds, stopped) */
    chain_tick(clock_mode && chain.running ? midi_seq_preview(&trk[chain.clk], seq_n) : seq_n);
    for (i = 0; i < NTRK; i++)
        seq_tick(&trk[i], seq_n);
    if (cin_flush)
        cin_record();
    if (song.playing || click_pct > 0u)
        click_tick(song.playing ? seq_n : n);
    for (i = 0; i < NPART; i++) {
        uint32_t arp_n = clock_mode ? midi_grid_advance(&midi_arp_grid[i], seq_n, (uint32_t)trk[i].p[P_ARATE]) : n;
        arp_step(&trk[i], arp_n, clock_mode && song.playing ? arp_n : n);
    }
    beat_pos += clock_mode ? midi_grid_advance(&midi_beat_grid, seq_n, 0u) : n; /* ARP LED beat */
    if (beat_pos >= beat_samples()) {
        beat_pos -= beat_samples();
        beat_pos = beat_pos < beat_samples() ? beat_pos : 0u;
        beat_n = (beat_n + 1u) & 3u;
    }
    if (song.playing)
        song.tick++;
}


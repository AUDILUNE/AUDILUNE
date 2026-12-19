/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Engine table (order = PRESETS browsing order and the engine numbers of the editor protocol), the
 * factory patterns (SAVE > PHRASES) and the parts' sounds at power-on. */
#include "../engines/src/dsp.c"   /* Felucca-Engines (MIT): the shared DSP blocks */

/* The parts' engine memory (1.5): a part plays one engine at a time, so the engines with large per-part state
 * (engine_t.mem: PHYS's slots, GRAIN's grains and index, DRUM's lanes, FM6's notes, SLICE's reverse windows)
 * keep it in one region per part instead of an array each. The region holds the state of the engine that
 * last claimed it (eng_mem_owner); a switch to another such engine zeroes its engine_t.mem bytes, which is
 * the state each had at power-on, so a switch sounds as it did with the arrays (tests/union_test.c). State
 * that runs on across notes and switches stays outside (WHEEL's wheels, GRAIN's random numbers).
 * Sized by the largest, ADPCM when it is built (else PHYS, 3 x SYMP's slot); an engine that needs more than ENG_MEM_PART grows it for
 * every part (x NPART of the pool). Zero-initialised pool section: main.c fm1_cstart clears it. */
#if FELUCCA_ADPCM
#define ENG_MEM_PART 13344u    /* ADPCM: its 192 ms echo line, 8 voices and the DSP (13288 B; the host's pointers 13320) */
#else
#define ENG_MEM_PART 12888u
#endif
static union {
    uint64_t align;
    uint8_t b[ENG_MEM_PART];
} eng_mem[NPART] __attribute__((section(".pool")));
static uint8_t eng_mem_owner[NPART];       /* engine index + 1 whose state is in the region, 0 = none (zeros) */
#define ENG_MEM(p) ((void *)eng_mem[p].b)  /* part p's region (p < NPART) */
#define ENG_MEM_FITS(name, size) _Static_assert((size) <= ENG_MEM_PART, name " state over ENG_MEM_PART")

#include "../engines/src/eng_analog.c"   /* Felucca-Engines (MIT): ANALOG LOFI TRIO WHEEL NOISE */
#include "../engines/src/eng_phase.c"   /* Felucca-Engines (MIT): PHASE */
#include "../engines/src/eng_lofi.c"
#include "eng_sample.c"
#include "eng_formant.c"
#include "../engines/src/eng_trio.c"
#include "../engines/src/eng_wheel.c"
#include "eng_grain.c"
#include "eng_phys.c"           /* PHYS: DaisySP physical models (phys_dsp.c, MIT) */
#include "eng_drum.c"           /* DRUM: the 8-lane kit (drum_voice.c) */
#include "../engines/src/eng_noise.c"
#include "eng_fm6.c"            /* FM6: 6-operator FM, msfa ported (fm6_core.c, Apache-2.0) */
#include "fm4_convert.c"        /* DIGITAL's tables, and its sounds -> FM6 */
#if FELUCCA_FM4
#include "eng_digital.c"        /* DIGITAL: four-operator FM (retired; FELUCCA_FM4=1 builds it) */
#endif
#if FELUCCA_SLICE
#include "eng_slice.c"
#endif
#if FELUCCA_ADPCM
#include "eng_adpcm.c"           /* ADPCM: BRR waves and an FIR echo, its DSP ported from snes_spc (adpcm_dsp.c, LGPL-2.1+) */
#endif
static void kiasmos_note_on(track_t *t, voice_t *v)
{
    (void)t;
    v->s[2] = 16384;
    if (!v->env && !v->env_out) {
        v->ph[0] = v->ph[1] = v->ph[2] = 0;
        v->s[0] = v->s[1] = 0;
    }
}

static void kiasmos_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t inc = m->inc, i, p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2];
    int32_t lp = v->s[0], bow = v->s[1], hammer = v->s[2];
    int32_t felt = 1200 + clamp((p[P_E0] << 7) + (m->cutoff >> 1), 0, 16384);
    int32_t bow_amt = p[P_E1] * 258, drift = (uint32_t)(p[P_E2] * 3600u);
    int32_t fifth = p[P_E3] * 180;
    for (i = 0; i < n; i++) {
        int32_t d = (sine_i(p2) * (int32_t)drift) >> 15;
        int32_t f_osc = sine_i(p0) + (sine_i(p0 << 1) >> 2) + ((sine_i(p0 * 3u) * hammer) >> 17);
        int32_t b_osc = (sine_i(p1) >> 1) + (sine_i((p1 * 3u) >> 1) >> 2);
        int32_t raw;
        bow += (bow_amt - bow) >> 9;
        hammer -= hammer >> 8;
        raw = ((f_osc * (32768 - (bow >> 1))) >> 15) + ((b_osc * bow) >> 15) + ((sine_i((p0 * 3u) >> 1) * fifth) >> 15);
        lp += ((raw - lp) * felt) >> 15;
        p0 += inc + (uint32_t)d;
        p1 += (inc << 1) - (uint32_t)(d >> 1);
        p2 += 14000u;
        out[i] += voice_amp(soft_knee(lp, 26000), m, i);
    }
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2;
    v->s[0] = lp; v->s[1] = bow; v->s[2] = hammer;
}

static const preset_t KIASMOS_PRESETS[] = {
    {"REYKJAVIK", {42, 74, 38, 44, 64, 30, 50, 0}, {18, 92, 108, 96}, 0, 0, FX(0, 48, 36, 78), PAT(4)},
    {"FELT",      {28, 32, 24, 20, 48, 20, 40, 0}, {4, 78, 96, 72}, 0, 0, FX(0, 34, 24, 64), PAT(4)},
    {"GLACIER",   {58, 96, 52, 68, 72, 42, 60, 0}, {56, 104, 116, 110}, 0, 0, FX(0, 56, 44, 88), PAT(5)},
    {"AURORA",    {72, 88, 64, 82, 80, 54, 70, 0}, {44, 100, 112, 104}, 0, 0, FX(0, 62, 52, 92), PAT(5)},
};

static const engine_t ENG_KIASMOS = {
    .name = "KIASMOS",
    .page_title = {"FELT", "BOW"},
    .edit = {
        {"FELT", F_PCT, 0, 127, 48, 0, 0},
        {"BOW", F_PCT, 0, 127, 64, 0, 0},
        {"DRIFT", F_PCT, 0, 127, 36, 0, 0},
        {"FIFTH", F_PCT, 0, 127, 40, 0, 0},
        {"WARM", F_PCT, 0, 127, 64, 0, 0},
        {"AIR", F_PCT, 0, 127, 32, 0, 0},
        {"SPACE", F_PCT, 0, 127, 50, 0, 0},
        {"RAND", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = KIASMOS_PRESETS,
    .npresets = NELEM(KIASMOS_PRESETS),
    .note_on = kiasmos_note_on,
    .render = kiasmos_render,
    .knob = {P_E0, P_E1, P_E2, P_E3},
    .poly = 6,
};

static void lightanjl_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t inc = m->inc, i, p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2];
    int32_t env_c = v->s[0];
    int32_t casc_spd = 2 + (p[P_E0] >> 3);
    int32_t fold = 4096 + p[P_E1] * 48, shim = p[P_E2] * 240, air = p[P_E3] * 200;
    for (i = 0; i < n; i++) {
        int32_t c2, c3, c4, h1, h2, h3, h4, s, wf;
        if (env_c < 32768) env_c = clamp(env_c + casc_spd, 0, 32768);
        c2 = clamp((env_c - 4096) << 1, 0, 32768);
        c3 = clamp((env_c - 12288) << 1, 0, 32768);
        c4 = clamp((env_c - 20480) << 1, 0, 32768);
        h1 = sine_i(p0);
        h2 = (sine_i((p0 << 1) + (p1 >> 3)) * c2) >> 15;
        h3 = (sine_i((p0 * 3u) + (p1 >> 2)) * c3) >> 15;
        h4 = (sine_i((p0 << 2) + (p2 >> 2)) * c4) >> 15;
        s = h1 + ((h2 * shim) >> 15) + ((h3 * air) >> 15) + ((h4 * (air >> 1)) >> 15);
        wf = soft_knee((s * fold) >> 12, 22000);
        p0 += inc;
        p1 += 18000u + (uint32_t)(p[P_E0] * 400u);
        p2 += 27000u + (uint32_t)(p[P_E0] * 600u);
        out[i] += voice_amp(soft_knee((s + wf) >> 1, 26000), m, i);
    }
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2;
    v->s[0] = env_c;
}

static const preset_t LIGHTANJL_PRESETS[] = {
    {"SERAPH",   {52, 68, 92, 84, 72, 64, 56, 0}, {24, 96, 112, 102}, 0, 0, FX(0, 58, 64, 90), PAT(5)},
    {"HALO",     {36, 48, 86, 76, 64, 58, 48, 0}, {42, 104, 118, 112}, 0, 0, FX(0, 64, 58, 94), PAT(5)},
    {"CRYSTAL",  {78, 88, 104, 96, 84, 76, 64, 0}, {4, 74, 82, 86}, 0, 0, FX(0, 52, 68, 84), PAT(4)},
    {"CELESTIA", {64, 76, 98, 90, 78, 70, 60, 0}, {60, 108, 120, 116}, 0, 0, FX(0, 68, 62, 96), PAT(5)},
};

static const engine_t ENG_LIGHTANJL = {
    .name = "LIGHTANJL",
    .page_title = {"CASC", "SHIM"},
    .edit = {
        {"CASC", F_PCT, 0, 127, 56, 0, 0},
        {"FOLD", F_PCT, 0, 127, 64, 0, 0},
        {"SHIM", F_PCT, 0, 127, 88, 0, 0},
        {"AIR", F_PCT, 0, 127, 80, 0, 0},
        {"BELL", F_PCT, 0, 127, 64, 0, 0},
        {"HALO", F_PCT, 0, 127, 64, 0, 0},
        {"GLOW", F_PCT, 0, 127, 56, 0, 0},
        {"RAND", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = LIGHTANJL_PRESETS,
    .npresets = NELEM(LIGHTANJL_PRESETS),
    .note_on = kiasmos_note_on,
    .render = lightanjl_render,
    .knob = {P_E0, P_E1, P_E2, P_E3},
    .poly = 6,
};

static void darkanjl_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t inc = m->inc, i, p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2];
    int32_t lp = v->s[0], bp = v->s[1];
    uint32_t det = (uint32_t)(p[P_E0] * 14500u);
    int32_t sub_amt = p[P_E1] * 258, grime = 4096 + p[P_E2] * 140;
    int32_t cut = 2400 + clamp((p[P_E3] << 7) + (m->cutoff >> 1), 0, 19500);
    int32_t res = p[P_E4] > 96 ? (p[P_E4] - 96) * 820 : 0;
    for (i = 0; i < n; i++) {
        int32_t saw1 = (int32_t)(p0 >> 16) - 32768;
        int32_t saw2 = (int32_t)(p1 >> 16) - 32768;
        int32_t reese = ((saw1 + saw2) * grime) >> 13;
        int32_t sub = sine_i(p2);
        int32_t mid, mix, fb;
        reese = soft_knee(reese, 20000);
        fb = res ? (((lp - bp) * res) >> 15) : 0;
        lp += (((reese + fb) - lp) * cut) >> 15;
        bp += ((lp - bp) * (cut >> 1)) >> 15;
        mid = soft_knee(res ? (lp + (bp >> 1)) : ((reese - bp + lp) >> 1), 22000);
        mix = mid + ((sub * sub_amt) >> 15);
        p0 += inc + det;
        p1 += inc - det;
        p2 += inc >> 1;
        out[i] += voice_amp(soft_knee(mix, 28000), m, i);
    }
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2;
    v->s[0] = lp; v->s[1] = bp;
}

static const preset_t DARKANJL_PRESETS[] = {
    {"TECHSTEP", {68, 124, 108, 76, 84, 84, 64, 0}, {2, 68, 120, 26}, 0, 1, FX(0, 22, 18, 28), PAT(4)},
    {"REESE",    {84, 127, 116, 88, 92, 92, 72, 0}, {6, 76, 124, 34}, 0, 1, FX(0, 28, 22, 32), PAT(4)},
    {"JUNGLE",   {54, 127, 94, 62, 76, 76, 56, 0}, {0, 62, 118, 20}, 0, 1, FX(0, 18, 14, 24), PAT(4)},
    {"SUBZERO",  {42, 127, 82, 48, 68, 68, 48, 0}, {4, 72, 122, 30}, 0, 1, FX(0, 14, 12, 22), PAT(4)},
    {"SQUELCH",  {6, 94, 92, 34, 124, 112, 64, 0}, {0, 36, 38, 16}, 58, 1, FX(0, 16, 14, 24), PAT(1)},
};

static const engine_t ENG_DARKANJL = {
    .name = "DARKANJL",
    .page_title = {"GRIME", "SUB"},
    .edit = {
        {"DETUNE", F_PCT, 0, 127, 68, 0, 0},
        {"SUB", F_PCT, 0, 127, 118, 0, 0},
        {"GRIME", F_PCT, 0, 127, 104, 0, 0},
        {"SWEEP", F_PCT, 0, 127, 74, 0, 0},
        {"TUBE", F_PCT, 0, 127, 88, 0, 0},
        {"NEURO", F_PCT, 0, 127, 76, 0, 0},

        {"WEIGHT", F_PCT, 0, 127, 64, 0, 0},
        {"RAND", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = DARKANJL_PRESETS,
    .npresets = NELEM(DARKANJL_PRESETS),
    .note_on = kiasmos_note_on,
    .render = darkanjl_render,
    .knob = {P_E0, P_E1, P_E2, P_E3},
    .poly = 4,
};

static void bass_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t inc = m->inc, i, p0 = v->ph[0], p1 = v->ph[1], p2 = v->ph[2];
    int32_t lp = v->s[0], bp = v->s[1], penv = v->s[2];
    int32_t sub_amt = p[P_E0] * 258, wave_mix = p[P_E1] * 258;
    int32_t base_cut = 1400 + clamp((p[P_E2] << 7) + (m->cutoff >> 1), 0, 18000);
    int32_t res = p[P_E3] * 220;
    int32_t env_amt = p[P_E4] * 140;
    int32_t grit = 4096 + p[P_E5] * 110;
    int32_t harp = p[P_E6] * 258;
    uint32_t det = (uint32_t)(p[P_E6] * 4200u + 1800u);
    int is_bounce = (p[P_E1] == 82 && p[P_E3] == 86);
    for (i = 0; i < n; i++) {
        int32_t sub = sine_i(p2);
        int32_t saw = (int32_t)(p0 >> 16) - 32768;
        int32_t sqr = (p1 & 0x80000000u) ? 24000 : -24000;
        int32_t osc = saw + (((sqr - saw) * wave_mix) >> 15);
        int32_t drift = (sine_i(p2 >> 1) * harp) >> 16;
        int32_t b_drop = is_bounce ? ((int32_t)((inc >> 2) * (uint32_t)penv) >> 14) : 0;
        int32_t h3 = (sine_i((p0 * 3u) + (uint32_t)drift) * ((harp * penv) >> 15)) >> 15;
        int32_t cut = clamp(base_cut + ((env_amt * penv) >> 15), 1100, 22000);
        int32_t fb = res ? (((lp - bp) * res) >> 15) : 0;
        int32_t raw, mix;
        penv -= is_bounce ? (penv >> 8) : (penv >> 9);
        raw = soft_knee(((osc + h3) * grit) >> 12, 22000);
        lp += (((raw + fb) - lp) * cut) >> 15;
        bp += ((lp - bp) * (cut >> 1)) >> 15;
        mix = lp + ((sub * sub_amt) >> 15);
        p0 += inc + (uint32_t)b_drop + (uint32_t)(drift >> 2);
        p1 += inc + (uint32_t)b_drop - det;
        p2 += (inc >> 1) + (uint32_t)(b_drop >> 1) - (uint32_t)(drift >> 3);
        out[i] += voice_amp(soft_knee(mix, 28000), m, i);
    }
    v->ph[0] = p0; v->ph[1] = p1; v->ph[2] = p2;
    v->s[0] = lp; v->s[1] = bp; v->s[2] = penv;
}

static const preset_t BASS_PRESETS[] = {
    /* 1..4: Short Acoustic & Percussive Plucks */
    {"UPRIGHT",    {108, 18, 42, 16, 54, 18, 12, 0}, {2, 34, 0, 18}, 0, 0, FX(0, 14, 6, 18), PAT(1)},
    {"PLUCK",      {96, 36, 48, 28, 78, 24, 8, 0},  {0, 28, 0, 14}, 0, 0, FX(0, 10, 8, 14), PAT(1)},
    {"SLAP",       {88, 64, 68, 52, 92, 42, 16, 0}, {0, 32, 0, 16}, 0, 0, FX(0, 12, 10, 16), PAT(1)},
    {"BOUNCE",     {114, 82, 58, 86, 104, 44, 18, 0},{0, 30, 0, 14}, 0, 0, FX(0, 16, 12, 20), PAT(1)},
    /* 5..10: Snappy & Expressive Synth Basses */
    {"FRETLESS",   {102, 26, 54, 34, 48, 22, 18, 0},{10, 56, 52, 34}, 24, 0, FX(0, 22, 14, 26), PAT(1)},
    {"SH101",      {114, 58, 52, 46, 86, 32, 6, 0}, {0, 44, 38, 20}, 0, 0, FX(0, 12, 8, 16), PAT(1)},
    {"ACID303",    {84, 44, 46, 114, 112, 62, 4, 0},{0, 38, 24, 16}, 18, 0, FX(0, 14, 18, 22), PAT(1)},
    {"MOOG",       {118, 48, 58, 42, 76, 46, 14, 0},{2, 54, 68, 28}, 12, 0, FX(0, 16, 10, 20), PAT(1)},
    {"JUNO",       {112, 86, 60, 26, 58, 20, 22, 0},{4, 60, 84, 36}, 0, 0, FX(0, 34, 12, 24), PAT(1)},
    {"BRASS",      {106, 38, 66, 38, 72, 36, 26, 0},{14, 66, 92, 42}, 0, 0, FX(0, 28, 14, 28), PAT(1)},
    /* 11..16: Heavy Long-Sustain & Signature Original */
    {"SUB808",     {127, 8, 34, 10, 40, 28, 4, 0},  {2, 84, 116, 48}, 16, 0, FX(0, 10, 6, 14), PAT(1)},
    {"NEURO",      {116, 32, 54, 44, 52, 68, 64, 0},{8, 88, 122, 52}, 22, 0, FX(0, 26, 16, 26), PAT(4)},
    {"HOOVER",     {114, 76, 64, 54, 64, 74, 78, 0},{12, 90, 124, 56}, 28, 0, FX(0, 32, 20, 30), PAT(4)},
    {"WOBBLE",     {122, 52, 48, 88, 84, 64, 38, 0},{6, 92, 126, 54}, 0, 0, FX(0, 18, 16, 24), PAT(4)},
    {"INDUSTRIAL", {118, 68, 62, 66, 74, 114, 44, 0},{4, 94, 126, 56}, 0, 0, FX(0, 20, 18, 28), PAT(4)},
    {"SUBHARP",    {127, 22, 52, 36, 68, 34, 118, 0},{6, 104, 127, 72}, 14, 0, FX(0, 34, 22, 42), PAT(4)},
};

static const engine_t ENG_BASS = {
    .name = "BASS",
    .page_title = {"SUB", "GRIT"},
    .edit = {
        {"SUB", F_PCT, 0, 127, 112, 0, 0},
        {"WAVE", F_PCT, 0, 127, 48, 0, 0},
        {"CUT", F_PCT, 0, 127, 54, 0, 0},
        {"RES", F_PCT, 0, 127, 44, 0, 0},
        {"ENV", F_PCT, 0, 127, 72, 0, 0},
        {"GRIT", F_PCT, 0, 127, 36, 0, 0},
        {"HARP", F_PCT, 0, 127, 24, 0, 0},
        {"RAND", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = BASS_PRESETS,
    .npresets = NELEM(BASS_PRESETS),
    .note_on = kiasmos_note_on,
    .render = bass_render,
    .knob = {P_E0, P_E1, P_E2, P_E3},
    .poly = 4,
};

/* the editor protocol, user presets and projects store these indices: append, never reorder */
static const engine_t *const ENGINES[NENGINES] = {
    &ENG_ANALOG,                 /* 0 */
#if FELUCCA_FM4
    &ENG_DIGITAL,                /* 1 (ENGI_DIGITAL) */
#else
    &ENG_FM4_GONE,               /* 1: reserved (DIGITAL, retired: its sounds convert to FM6, fm4_convert.c) */
#endif
    &ENG_PHASE,                  /* 2 */
    &ENG_LOFI,                   /* 3 */
    &ENG_SAMPLE,                 /* 4 */
    &ENG_FORMANT,                /* 5 VOICE (eng_formant.c: "voice" is a sounding note in voice.c) */
    &ENG_TRIO,                   /* 6 */
    &ENG_WHEEL,                  /* 7 */
    &ENG_GRAIN,                  /* 8 */
    &ENG_PHYS,                   /* 9 (ENGI_PHYS) */
    &ENG_DRUM,                   /* 10 (ENGI_DRUM) */
    &ENG_NOISE,                  /* 11 */
    &ENG_FM6,                    /* 12 (ENGI_FM6) */
#if FELUCCA_SLICE
    &ENG_SLICE,                  /* 13 (FELUCCA_SLICE=0 builds without it) */
#endif
#if FELUCCA_ADPCM
    &ENG_ADPCM,                  /* 14 (ENGI_ADPCM; FELUCCA_ADPCM=0 builds without it) */
#endif
    &ENG_KIASMOS,                /* 15 */
    &ENG_LIGHTANJL,              /* 16 */
    &ENG_DARKANJL,               /* 17 */
    &ENG_BASS,                   /* 18 */
};

/* a track's engine number as an index (the audio paths: a compare, cheaper than % NENGINES; a bad number: 0) */
static inline uint32_t eng_idx(uint32_t e) { return e < NENGINES ? e : 0u; }

/* part t's engine memory goes to its engine (t->engine; voice.c engine_block, once a block: on a switch, after
 * the old engine's fade, before any note on the new one): zeroed (its engine_t.mem bytes) when another
 * engine's state is in it. An engine without memory leaves it as it is: a switch back finds its state. */
static void eng_mem_claim(const track_t *t)
{
    uint32_t p = (uint32_t)(t - trk), e, k, n;
    uint32_t *w;
    if (p >= NPART)
        return;
    e = eng_idx(t->engine);
    n = ENGINES[e]->mem;
    if (!n || eng_mem_owner[p] == e + 1u)
        return;
    w = (uint32_t *)ENG_MEM(p);
    for (k = 0; k < (n + 3u) / 4u; k++)
        w[k] = 0;
    eng_mem_owner[p] = (uint8_t)(e + 1u);
}

/* the sample source a track's sound plays that has no data (SAMPLE's SET, GRAIN's SRC, SLICE's SRC: an empty or
 * invalid user slot, a set or PIANO this build lacks): its name (it plays a sine: eng_sample.c smp_sine), 0 = none;
 * *code a small number for it (1.., per engine and source) so the UI says it once (ui_input.c sample_notice) */
static uint8_t snd_said[NTRK];   /* per track: the code last said, 0 = none (a project load clears them: said again) */
static const char *snd_missing(const track_t *t, uint32_t *code)
{
    const engine_t *e = ENGINES[eng_idx(t->eng_req)];
    uint32_t si = (uint32_t)t->p[P_E0] % SMP_NALL;


#if FELUCCA_SLICE
    if (e == &ENG_SLICE) {
        si = slc_src_of(t->p);
        *code = 64u + si;
        return slc_get(si) ? 0 : N_SLC_SRC[si];
    }
#endif
    if (e != &ENG_SAMPLE && e != &ENG_GRAIN)
        return 0;
    *code = (e == &ENG_GRAIN ? 32u : 1u) + si % 32u;
    return smp_set_missing(si) ? SMP_ALL_NAMES[si] : 0;
}

/* 1-for-1 Category PRESETS order: DRUMS -> BASS -> MELODY -> HARMONY -> TEXTURES -> DRONES -> USER */
static const uint8_t ENGINE_ORDER[NENG_SHOWN] = {
    10,                                  /* 1. DRUMS: DRUM */
    0,                                   /* 2. BASS: ANALOG */
    15 + FELUCCA_SLICE + FELUCCA_ADPCM,  /* 2. BASS: DARKANJL */
    12,                                  /* 3. MELODY: FM6 */
#if FELUCCA_FM4
    1,                                   /* DIGITAL */
#endif
    2, 6, 7,                             /* PHASE TRIO WHEEL */
    3, 4, 5,                             /* 4. HARMONY: LOFI SAMPLE VOICE */
    13 + FELUCCA_SLICE + FELUCCA_ADPCM,  /* 4. HARMONY: KIASMOS */
    14 + FELUCCA_SLICE + FELUCCA_ADPCM,  /* 4. HARMONY: LIGHTANJL */
    8, 11,                               /* 5. TEXTURES: GRAIN NOISE */
    9,                                   /* 6. DRONES: PHYS */
#if FELUCCA_SLICE
    13,                                  /* SLICE */
#endif
#if FELUCCA_ADPCM
    14,                                  /* ADPCM */
#endif
};

/* the engines one can pick (engine 1 only with FELUCCA_FM4), in ENGINE_ORDER: eng_ok(e), the n-th of them
 * eng_vis(n), e's place among them eng_rank(e), the next / previous one eng_step(e, dir) (wraps) */
static int eng_ok(uint32_t e) { return e < NENGINES && (FELUCCA_FM4 || e != ENGI_DIGITAL); }
static uint32_t eng_vis(uint32_t n) { return ENGINE_ORDER[n % NENG_SHOWN]; }
static uint32_t eng_rank(uint32_t e)

{
    uint32_t n;
    if (!eng_ok(e))
        e = ENGI_FM6;                            /* (DIGITAL without FELUCCA_FM4: its sounds play as FM6) */

    for (n = 0; n < NENG_SHOWN && ENGINE_ORDER[n] != e; n++)
        ;
    return n < NENG_SHOWN ? n : 0u;

}
static uint32_t eng_step(uint32_t e, int32_t dir)
{
    return eng_vis((eng_rank(e % NENGINES) + (dir > 0 ? 1u : NENG_SHOWN - 1u)) % NENG_SHOWN);
}

/* factory sequence patterns: SAVE > PHRASES loads one into the selected track (ui.c pat_load); a preset
 * only suggests one with PAT(n), loading a sound never touches the steps. Absolute notes, loaded as they
 * are (DRUM plays them as GM drums, SLICE as slices; SCL TRANS and OCT transpose): 0 = rest;
 * flags 1 = accent, 2 = slide, 4 = tie (holds the previous note). Names: at most 8 characters */
#define T_ 4
static const struct {
    const char *name;
    uint8_t note[16], flags[16];
} PATTERNS[] = {
    {"ACID", {45, 45, 57, 45, 0, 48, 45, 55, 45, 0, 57, 52, 45, 48, 0, 50},          /* 1 */
     {1, 0, 2, 0, 0, 0, 1, 2, 0, 0, 1, 0, 0, 2, 0, 1}},
    {"OFFBEAT", {0, 36, 0, 36, 0, 36, 0, 48, 0, 36, 0, 36, 0, 39, 0, 43},          /* 2 bass */
     {0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0}},
    {"MELODY", {60, 0, 67, 0, 72, 67, 0, 64, 62, 0, 69, 0, 74, 69, 0, 67},         /* 3 pluck */
     {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}},
    {"LEAD", {72, 0, 0, 74, 0, 0, 76, 0, 79, 0, 76, 0, 74, 0, 0, 0},               /* 4 */
     {1, T_, 0, 2, T_, 0, 0, 0, 1, 0, 2, 0, 0, T_, T_, 0}},
    {"PAD", {60, 0, 0, 0, 0, 0, 0, 0, 57, 0, 0, 0, 55, 0, 0, 0},                   /* 5 long notes */
     {0, T_, T_, T_, T_, T_, T_, 0, 0, T_, T_, 0, 0, T_, T_, 0}},
    {"KEYS", {0, 0, 60, 0, 0, 63, 0, 0, 0, 0, 60, 0, 0, 65, 0, 63},                /* 6 offbeat stabs */
     {0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0}},
    {"BELL", {72, 0, 0, 79, 0, 0, 84, 0, 0, 0, 76, 0, 0, 0, 0, 0},                 /* 7 sparse */
     {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
    {"SUB", {36, 0, 0, 0, 0, 0, 0, 36, 0, 0, 34, 0, 0, 0, 0, 0},                   /* 8 low, held */
     {1, T_, T_, T_, 0, 0, 0, 0, 0, 0, 0, T_, T_, T_, 0, 0}},
    /* SLICE (eng_slice.c): note = C4 + slice */
    {"CHOP", {60, 61, 62, 67, 64, 65, 60, 69, 68, 70, 62, 67, 72, 72, 74, 64},     /* 9 16 slices re-ordered */
     {1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0}},
    {"STUTTER", {60, 60, 61, 61, 62, 0, 63, 63, 64, 65, 65, 0, 66, 66, 66, 67},    /* 10 8 slices, repeats */
     {1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0}},
    {"SLICES", {60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75},   /* 11 in order */
     {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}},
    /* DRUM (General MIDI: 36 kick, 38 snare, 42 closed / 46 open hi-hat) */
    {"BEAT", {36, 42, 42, 42, 38, 42, 36, 42, 36, 42, 42, 36, 38, 42, 46, 42},     /* 12 */
     {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}},
    /* 16ths up a C minor arpeggio, twice: the line the ARP presets (RAVE, ARP 8BIT, ARP LEAD) suggest
     * now that the arpeggiator is the track's and a preset no longer switches it on */
    {"ARP", {48, 51, 55, 60, 63, 67, 72, 75, 48, 51, 55, 60, 63, 67, 72, 75},       /* 13 */
     {1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0}},
};
#undef T_
#define NPATTERNS (sizeof PATTERNS / sizeof PATTERNS[0])

/* the parts at power-on (engine, preset, PATTERNS[n - 1] in the sequencer, 0 = empty: all are): bass, pad, lead, drums, vocal */
static const uint8_t TRK_DEF[NPART][3] = {{0, 4, 0}, {ENGI_FM6, 4, 0}, {3, 0, 0}, {ENGI_DRUM, 0, 0}, {5, 0, 0}};
static uint32_t trk_def_engine(uint32_t i) { return TRK_DEF[i % NPART][0]; }


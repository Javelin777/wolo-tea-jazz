/* SPDX-License-Identifier: GPL-3.0-only
 *
 * WOLO TEA JAZZ - a jazz-chord tea house for the VIBE Box / VIBE FM.
 * Copyright (C) 2026 WOLO LAB
 *
 * Sixteen hand-voiced jazz chords (ii - V - I - vi in C, D, Eb and F) live
 * on the touch screen as tiles, on the 16 RGB pads, and under MIDI notes.
 * Tap a chord and the house band wakes up: walking bass, ride hats and
 * Rhodes-style comping with swing. Encoders pour the tea: filter, tempo,
 * dotted-eighth delay and how busy the comping gets. The 480x320 display
 * is the tea house (red curtains, lanterns, steam over the cup, the chord
 * in big letters); the stage second screen shows the same room wide, with
 * the chord tones floating on a staff.
 *
 * Everything is playable with no pads and no keys (the VIBE Box way):
 * touch tiles, F1-F6, K1-K4 and the encoders do it all.
 *
 * Sample credits: Rhodes samples from jRhodes3d (1977 Rhodes Mark I
 * Stage 73) by Jeffrey Learman, CC BY 4.0 -
 * https://github.com/sfzinstruments/jlearman.jRhodes3d
 * Upright bass pizz: VSCO-2-CE (Versilian Studios), CC0.
 * Brush drums: Karoryfer Swirly Drums, CC0.
 */
#include "vibe.h"
#include "vibe_gfx.h"
#include "vibe_dsp.h"
#include "samples.h"   /* real sampled Rhodes / upright bass / brush drums */

VIBE_PARALLEL_AUDIO;

/* ---------------------------------------------------------------- chords */
typedef struct {
  const char *name;
  int8_t bass;          /* walking-bass root, MIDI */
  int8_t notes[5];      /* the voicing that rings */
  uint32_t colour;
} chord_t;

#define C_II 0x2EC4B6u  /* teal   - the ii  */
#define C_V  0xFFB703u  /* amber  - the V   */
#define C_I  0xEF476Fu  /* rose   - the I   */
#define C_VI 0x9B5DE5u  /* violet - the vi  */

static const chord_t CHORDS[16] = {
  /* key of C */  { "Dm9",    38, { 53, 57, 60, 64, 69 }, C_II },
                  { "G13",    43, { 53, 57, 59, 64, 69 }, C_V  },
                  { "Cmaj9",  36, { 52, 55, 59, 62, 67 }, C_I  },
                  { "Am9",    33, { 47, 52, 55, 59, 64 }, C_VI },
  /* key of D */  { "Em9",    40, { 55, 59, 62, 66, 71 }, C_II },
                  { "A13",    45, { 55, 59, 61, 66, 71 }, C_V  },
                  { "Dmaj9",  38, { 54, 57, 61, 64, 69 }, C_I  },
                  { "Bm9",    35, { 50, 54, 57, 61, 66 }, C_VI },
  /* key of Eb */ { "Fm9",    41, { 51, 56, 60, 63, 67 }, C_II },
                  { "Bb13",   46, { 50, 53, 56, 60, 67 }, C_V  },
                  { "Ebmaj9", 39, { 55, 58, 62, 65, 70 }, C_I  },
                  { "Cm9",    36, { 51, 55, 58, 62, 67 }, C_VI },
  /* key of F */  { "Gm9",    43, { 53, 58, 62, 65, 69 }, C_II },
                  { "C13",    48, { 52, 58, 62, 64, 69 }, C_V  },
                  { "Fmaj9",  41, { 52, 57, 60, 64, 67 }, C_I  },
                  { "E7+5",   40, { 44, 50, 56, 60, 64 }, C_VI },
};
/* auto progressions: rows of the grid, Fmaj borrows Dm9 as its vi */
static const int8_t PROGS[4][4] = { {0,1,2,3}, {4,5,6,7}, {8,9,10,11}, {12,13,14,0} };
static const char *const PROG_NAMES[4] = { "KEY C", "KEY D", "KEY Eb", "KEY F" };

/* ----------------------------------------------------------------- state */
static float sr = 48000.0f;
static int cur = 2;                 /* current chord: start on Cmaj9 */
static int prog = 0, prog_pos = 2;
static int playing, auto_mode, help;
static int bass_on = 1, drums_on = 1, midi_out_on = 1;
static int leds_dirty = 1;
static float cutoff = 0.82f, tempo = 92.0f, delay_mix = 0.28f, density = 0.45f;
static float swing = 0.18f, volume = 0.8f;
static int transpose = 0;
static float level;                 /* for the stage meter */
/* musical energy per living being, set by strikes, decayed by drawing */
static float heat_bass, heat_drum, heat_chord, heat_lead, chord_pulse;
static float dyn_arc = 1.0f;        /* chorus dynamics arc */

/* ---------------------------------------------------------------- voices */
#define NVOICE 28
/* kind: 0 chord (Rhodes tine model), 1 bass (Karplus-Strong pluck),
   2 lead (vibraphone-ish FM), 3 ride cymbal, 4 brush snare */
#define KS_LEN 1024
typedef struct {
  float phase, freq, amp, decay, pan;
  float bark, bark_decay;      /* Rhodes tine attack brightness */
  float vel;
  float ks[KS_LEN]; int ks_len, ks_pos; float ks_fb;
  float lp;                    /* per-voice tone state */
  const int16_t *smp; int smp_len; float smp_pos, smp_rate;
  int kind;
} voice_t;
static voice_t voices[NVOICE];
static int voice_next;
static vd_noise noise_src = { 0x2545F491u };
static uint32_t rng_state = 0x9E3779B9u;

static float frand(void) {
  rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
  return (float)(rng_state >> 8) * (1.0f / 16777216.0f);
}

static void strike(int kind, int midi, float amp, float decay_s, float pan) {
  if (kind == 0) { heat_chord = amp * 4.0f > heat_chord ? amp * 4.0f : heat_chord; chord_pulse = 1.0f; }
  else if (kind == 1) heat_bass = 1.0f;
  else if (kind == 2) heat_lead = 1.0f;
  else heat_drum = amp * 4.0f > heat_drum ? amp * 4.0f : heat_drum;
  voice_t *v = &voices[voice_next];
  voice_next = (voice_next + 1) % NVOICE;
  v->kind = kind;
  v->phase = 0.0f;
  v->freq = vd_mtof((float)(midi + transpose));
  v->amp = amp;
  v->decay = vd_coef(decay_s, sr);
  v->pan = pan;
  v->vel = amp > 0.2f ? 1.0f : amp * 5.0f;
  v->bark = 0.6f + 2.2f * v->vel;                 /* harder hit, more bark */
  v->bark_decay = vd_coef(0.16f, sr);
  v->lp = 0.0f;
  /* pick a real sample: nearest root, velocity layer / round robin */
  static int rr;
  rr++;
  const smp_t *t = 0;
  int note = midi + transpose;
  if (kind == 0 || kind == 2) {
    const smp_t *tab = (amp > 0.115f) ? RHODES_HARD : RHODES_SOFT;
    t = &tab[0];
    for (int i = 1; i < 8; i++) {
      int d = note - tab[i].root; if (d < 0) d = -d;
      int bd = note - t->root; if (bd < 0) bd = -bd;
      if (d < bd) t = &tab[i];
    }
  } else if (kind == 1) {
    const smp_t *tab = BASS_RR[rr & 1];
    t = &tab[0];
    for (int i = 1; i < 4; i++) {
      int d = note - tab[i].root; if (d < 0) d = -d;
      int bd = note - t->root; if (bd < 0) bd = -bd;
      if (d < bd) t = &tab[i];
    }
  } else if (kind == 3) t = (amp > 0.07f) ? &SMP_RIDE_MED_T : ((rr & 1) ? &SMP_RIDE_SOFT_T : &SMP_RIDE_SOFT2_T);
  else if (kind == 4) t = (amp > 0.13f) ? &SMP_SNARE_MED_T : ((rr & 1) ? &SMP_SNARE_SOFT_T : &SMP_SNARE_SOFT2_T);
  else if (kind == 5) t = (rr & 1) ? &SMP_KICK_T : &SMP_KICK2_T;
  else if (kind == 6) t = &SMP_HATFOOT_T;
  else if (kind == 7) t = &SMP_CRASH_T;
  if (t) {
    v->smp = t->data; v->smp_len = t->len; v->smp_pos = 0.0f;
    float semis = (kind <= 2) ? (float)(note - t->root) : 0.0f;
    v->smp_rate = vd_exp2(semis / 12.0f) * SMP_SR / sr;
    /* samples carry their own decay: envelope only shapes the tail */
    v->decay = vd_coef(decay_s * 2.6f + 0.4f, sr);
  } else { v->smp = 0; v->smp_len = 0; }
}

/* pending strikes: strummed comping, notes land a few ms apart */
#define NPEND 40
typedef struct { int kind, midi, delay; float amp, decay_s, pan; } pend_t;
static pend_t pend[NPEND];
static int pend_n;
static void strike_later(int kind, int midi, float amp, float decay_s, float pan, int delay_samples) {
  if (delay_samples <= 0 || pend_n >= NPEND) { strike(kind, midi, amp, decay_s, pan); return; }
  pend[pend_n].kind = kind; pend[pend_n].midi = midi;
  pend[pend_n].amp = amp; pend[pend_n].decay_s = decay_s;
  pend[pend_n].pan = pan; pend[pend_n].delay = delay_samples;
  pend_n++;
}

/* ------------------------------------------------------------ MIDI out   */
static void midi_note(int channel, int note, int vel) {
  if (!midi_out_on) return;
  if (vel > 0) vibe_midi_send((uint8_t)(0x90 | channel), (uint8_t)note, (uint8_t)vel);
  else         vibe_midi_send((uint8_t)(0x80 | channel), (uint8_t)note, 0);
}
static int midi_chord_notes[5], midi_chord_n;
static void midi_chord_off(void) {
  for (int i = 0; i < midi_chord_n; i++) midi_note(0, midi_chord_notes[i], 0);
  midi_chord_n = 0;
}

/* ------------------------------------------------------------ the chord  */
static void play_chord(int idx, float vel, float decay_s) {
  cur = idx;
  const chord_t *c = &CHORDS[idx];
  midi_chord_off();
  for (int i = 0; i < 5; i++) {
    float pan = -0.5f + 0.25f * (float)i;
    float human = 0.88f + 0.24f * frand();
    strike_later(0, c->notes[i], vel * (0.17f - 0.012f * (float)i) * human,
                 decay_s, pan, (int)(i * sr * (0.006f + 0.010f * frand())));
    midi_chord_notes[i] = c->notes[i] + transpose;
    midi_note(0, midi_chord_notes[i], 40 + (int)(vel * 60.0f));
  }
  midi_chord_n = 5;
  leds_dirty = 1;
}

/* ------------------------------------------------------------- scheduler */
static float step_countdown;        /* samples until the next eighth */
static int step;                    /* eighth-note index in the bar pair */
static int bass_midi_last = -1;

static void on_step(void) {
  const chord_t *c = &CHORDS[cur];
  int in_bar = step & 7;
  int bar = (step >> 3) & 3;                 /* bar inside the 4-bar phrase */
  int chorus_bar = (step >> 3) & 7;          /* bar inside the 8-bar chorus */
  /* Suno-style dynamics arc: phrases breathe, choruses swell and settle */
  dyn_arc = 0.82f + 0.16f * vd_sin((float)chorus_bar * 0.0625f)
          + 0.10f * vd_sin((float)bar * 0.125f + 0.3f);
  if (chorus_bar == 7) dyn_arc += 0.10f;     /* push into the turnaround */
  /* auto progression: a fresh chord every two bars */
  if (auto_mode && step > 0 && (step % 16) == 0) {
    prog_pos = (prog_pos + 1) & 3;
    play_chord(PROGS[prog][prog_pos], 0.55f, 1.8f);
    c = &CHORDS[cur];
  }
  /* walking bass on the quarters, laid back a touch like a real player */
  if (bass_on && (in_bar & 1) == 0) {
    static const int8_t walk[4] = { 0, 7, 12, 10 };
    static const int8_t walk2[4] = { 0, 4, 7, 11 };
    int q = in_bar / 2;
    int note = c->bass + (((step >> 3) & 1) ? walk2[q] : walk[q]);
    if (q == 3 && auto_mode) {      /* chromatic approach to the next root */
      int nxt = CHORDS[PROGS[prog][(prog_pos + 1) & 3]].bass;
      note = nxt + 12 - 1;
      if (note > c->bass + 14) note -= 12;
    }
    if (bass_midi_last >= 0) midi_note(1, bass_midi_last, 0);
    float bvel = (0.30f + 0.08f * frand() + (q == 0 ? 0.05f : 0.0f) + (q == 2 ? 0.02f : 0.0f)) * dyn_arc;
    strike_later(1, note, bvel, 0.5f, 0.0f, (int)(sr * 0.002f * frand())); /* bass pushes ahead */
    bass_midi_last = note + transpose;
    midi_note(1, bass_midi_last, 96);
  }
  /* brush kit: ride pattern, feathered kick, hat foot on 2 and 4 */
  if (drums_on) {
    float a = (in_bar & 1) ? 0.09f : 0.16f;
    if (in_bar == 7) a = 0.20f;
    a *= 0.85f + 0.3f * frand();
    a *= dyn_arc;
    strike_later(3, 0, a, 0.6f, 0.3f, (int)(sr * (0.004f + 0.005f * frand()))); /* ride sits in the pocket */
    if (in_bar == 2 || in_bar == 6) {                      /* brush + hat foot */
      strike_later(4, 0, (0.20f + 0.08f * frand()) * dyn_arc, 0.3f, -0.15f,
                   (int)(sr * (0.010f + 0.008f * frand()))); /* brush snare laid back */
      strike_later(6, 0, 0.16f, 0.2f, 0.35f, (int)(sr * 0.004f * frand()));
    }
    if ((in_bar & 1) == 0)                                 /* feathered kick */
      strike_later(5, 0, 0.16f + 0.05f * frand(), 0.3f, 0.0f,
                   (int)(sr * 0.003f * frand()));
    if (auto_mode && step > 0 && (step % 64) == 0)         /* crash into a new chorus */
      strike(7, 0, 0.22f, 1.2f, 0.25f);
    /* brush fill in the last bar of the phrase, crescendo into the change */
    if (bar == 3 && in_bar >= 4 && frand() < 0.85f)
      strike_later(4, 0, (0.10f + 0.035f * (float)(in_bar - 3)) * dyn_arc, 0.25f, -0.1f,
                   (int)(sr * (0.006f + 0.006f * frand())));
    if (bar == 3 && in_bar == 7 && frand() < 0.5f)         /* pickup sweep */
      strike_later(4, 0, 0.26f * dyn_arc, 0.35f, -0.1f, (int)(sr * 0.012f));
  }
  /* comping: rhythm figures rotate bar to bar, density decides */
  {
    static const int8_t FIG[4][3] = { {0,3,6}, {0,6,-1}, {3,6,-1}, {0,3,-1} };
    const int8_t *fig = FIG[(step >> 3) & 3];
    int lay_out = (chorus_bar == 5 && bar == 1);   /* the band breathes: one bar of space */
    for (int i = 0; i < 3; i++)
      if (!lay_out && fig[i] == in_bar && frand() < density + 0.25f)
        play_chord(cur, (0.36f + 0.36f * frand()) * dyn_arc, 0.8f);
    /* anticipation: comping leans into the next chord on the "and of 4" */
    if (auto_mode && in_bar == 7 && (step % 16) == 15 && frand() < 0.55f)
      play_chord(PROGS[prog][(prog_pos + 1) & 3], 0.42f * dyn_arc, 1.0f);
  }
  step++;
}

/* ------------------------------------------------------------------ init */
static const vibe_param PARAMS[] = {
  { "cutoff",  "Cutoff",  0, 1,   0.82f, "",    0, 0 },
  { "tempo",   "Tempo",   60, 160, 92,   "BPM", 0, 0 },
  { "delay",   "Delay",   0, 1,   0.28f, "",    0, 0 },
  { "density", "Comping", 0, 1,   0.45f, "",    0, 0 },
};
static uint16_t stage_fb[960 * 540];

void vibe_on_init(float sample_rate) {
  sr = sample_rate;
  vibe_params(PARAMS, 4);
  vibe_stage(stage_fb, 960, 540, 0x160E12, 0);
  vibe_label(VB_F1, "KEY C"); vibe_label(VB_F2, "KEY D");
  vibe_label(VB_F3, "KEY Eb"); vibe_label(VB_F4, "KEY F");
  vibe_label(VB_F5, "AUTO");  vibe_label(VB_F6, "PLAY");
  vibe_log("WOLO TEA JAZZ 1.3 - thermal tea house, living beings");
}

/* ---------------------------------------------------------------- events */
static const char *const HELP[] = {
  "TILES/PADS", "16 jazz chords ii-V-I-vi",
  "PLAY", "house band: bass, hats, comping",
  "F1-F4", "auto progression in C D Eb F",
  "F5 / K1", "auto chord changes on/off",
  "ENC 1-4", "filter tempo delay comping",
  "ENC A/B", "transpose / volume",
  "DATA", "swing",
  "K2 K3 K4", "bass drums MIDI-out on/off",
  "KEYS/MIDI", "play a melody over the top",
  "HOME", "this overview",
};

static void set_playing(int on) {
  playing = on;
  if (on) { step = 0; step_countdown = 0; }
  else if (bass_midi_last >= 0) { midi_note(1, bass_midi_last, 0); bass_midi_last = -1; }
}

void vibe_on_event(const vibe_event *e) {
  if (e->type == VIBE_EV_PAD && e->down && e->id < 16)
    play_chord(e->id, 0.35f + 0.65f * e->value, 2.4f);

  if (e->type == VIBE_EV_KEY && e->down)
    strike(2, 60 + e->id, 0.10f + 0.20f * e->value, 1.2f, 0.0f);

  if (e->type == VIBE_EV_MIDI && (e->midi[0] & 0xF0) == 0x90 && e->midi[2] > 0)
    strike(2, e->midi[1], 0.08f + 0.22f * (float)e->midi[2] / 127.0f, 1.2f, 0.0f);

  if (e->type == VIBE_EV_TOUCH && e->id == VIBE_TOUCH_DOWN && !help) {
    int x = VIBE_TOUCH_X(e), y = VIBE_TOUCH_Y(e);
    /* the 4x4 chord tiles */
    if (y >= 196 && y < 268 && x >= 8 && x < 472) {
      int col = (x - 8) / 58, row = (y - 196) / 38;
      if (col < 8 && row < 2) play_chord(row * 8 + col, 0.85f, 2.4f);
    }
  }

  if (e->type == VIBE_EV_ENCODER) {
    float d = e->value;
    switch (e->id) {
      case VE_1: cutoff  = vd_clamp(cutoff + d * 0.02f, 0, 1);  vibe_param_set(0, cutoff); break;
      case VE_2: tempo   = vd_clamp(tempo + d * 1.0f, 60, 160); vibe_param_set(1, tempo); break;
      case VE_3: delay_mix = vd_clamp(delay_mix + d * 0.02f, 0, 1); vibe_param_set(2, delay_mix); break;
      case VE_4: density = vd_clamp(density + d * 0.02f, 0, 1); vibe_param_set(3, density); break;
      case VE_A: transpose = (int)vd_clamp((float)transpose + (d > 0 ? 1 : -1), -6, 6); break;
      case VE_B: volume  = vd_clamp(volume + d * 0.02f, 0, 1); break;
      case VE_DATA: swing = vd_clamp(swing + d * 0.01f, 0, 0.4f); break;
      default: break;
    }
  }

  if (e->type == VIBE_EV_PARAM) {
    switch (e->id) {
      case 0: cutoff = e->value; break;
      case 1: tempo = e->value; break;
      case 2: delay_mix = e->value; break;
      case 3: density = e->value; break;
      default: break;
    }
  }

  if (e->type == VIBE_EV_BUTTON && e->down) {
    switch (e->id) {
      case VB_HOME: help = !help; break;
      case VB_RETURN: help = 0; break;
      case VB_PLAY: set_playing(!playing); break;
      case VB_STOP: set_playing(0); auto_mode = 0; break;
      case VB_F1: case VB_F2: case VB_F3: case VB_F4:
        prog = e->id - VB_F1; prog_pos = 0; auto_mode = 1;
        play_chord(PROGS[prog][0], 0.8f, 2.0f);
        if (!playing) set_playing(1);
        break;
      case VB_F5: case VB_K1:
        auto_mode = !auto_mode;
        if (auto_mode && !playing) set_playing(1);
        break;
      case VB_F6: set_playing(!playing); break;
      case VB_K2: bass_on = !bass_on; break;
      case VB_K3: drums_on = !drums_on; break;
      case VB_K4: midi_out_on = !midi_out_on; if (!midi_out_on) midi_chord_off(); break;
      case VB_OCT_DOWN: transpose = (int)vd_clamp((float)transpose - 1, -6, 6); break;
      case VB_OCT_UP:   transpose = (int)vd_clamp((float)transpose + 1, -6, 6); break;
      default: break;
    }
  }
}

/* ----------------------------------------------------------------- audio */
#define DELAY_LEN 96000
static float delay_buf[DELAY_LEN];
static int delay_pos;
static float lp_state;
static float trem_phase;

/* Schroeder reverb: 4 combs + 2 allpass per side, tea-room sized */
#define NCOMB 4
static const int COMB_LEN[NCOMB] = { 1557, 1617, 1491, 1422 };
static float comb_buf[2][NCOMB][1700];
static int comb_pos[2][NCOMB];
static float comb_lp[2][NCOMB];
static const int AP_LEN[2] = { 225, 556 };
static float ap_buf[2][2][600];
static int ap_pos[2][2];

static float reverb_side(int side, float in) {
  float sum = 0.0f;
  for (int c = 0; c < NCOMB; c++) {
    int p = comb_pos[side][c];
    float y = comb_buf[side][c][p];
    comb_lp[side][c] += (y - comb_lp[side][c]) * 0.28f;   /* damped tail */
    comb_buf[side][c][p] = in + comb_lp[side][c] * 0.78f;
    comb_pos[side][c] = (p + 1) % COMB_LEN[c];
    sum += y;
  }
  sum *= 0.25f;
  for (int a = 0; a < 2; a++) {
    int p = ap_pos[side][a];
    float buf = ap_buf[side][a][p];
    float y = buf - sum * 0.5f;
    ap_buf[side][a][p] = sum + buf * 0.5f;
    ap_pos[side][a] = (p + 1) % AP_LEN[a];
    sum = y;
  }
  return sum;
}

/* ride cymbal partials: inharmonic metal, Hz */
static const float RIDE_F[6] = { 412.0f, 587.0f, 845.0f, 1230.0f, 1890.0f, 2740.0f };
static const float RIDE_A[6] = { 0.30f, 0.42f, 0.36f, 0.26f, 0.17f, 0.10f };

void vibe_on_audio(const float *in, float *out_l, float *out_r, int frames) {
  (void)in;
  float eighth = sr * 30.0f / tempo;
  float k = 0.05f + cutoff * cutoff * 0.90f;
  int delay_off = (int)(eighth * 1.5f);
  if (delay_off > DELAY_LEN - 1) delay_off = DELAY_LEN - 1;
  if (delay_off < 1) delay_off = 1;

  for (int i = 0; i < frames; i++) {
    if (playing) {
      step_countdown -= 1.0f;
      if (step_countdown <= 0) {
        on_step();
        float base = eighth;
        step_countdown += (step & 1) ? base * (1.0f - swing) : base * (1.0f + swing);
      }
    }
    for (int pi = pend_n - 1; pi >= 0; pi--) {
      if (--pend[pi].delay <= 0) {
        strike(pend[pi].kind, pend[pi].midi, pend[pi].amp, pend[pi].decay_s, pend[pi].pan);
        pend[pi] = pend[--pend_n];
      }
    }
    trem_phase += 4.6f / sr;                     /* suitcase tremolo */
    if (trem_phase >= 1.0f) trem_phase -= 1.0f;
    float trem = vd_sin(trem_phase);

    float mix_l = 0, mix_r = 0;
    for (int vi = 0; vi < NVOICE; vi++) {
      voice_t *v = &voices[vi];
      if (v->amp < 0.0004f || !v->smp) continue;
      int idx = (int)v->smp_pos;
      if (idx >= v->smp_len - 1) { v->amp = 0; continue; }
      float frac = v->smp_pos - (float)idx;
      float s0 = (float)v->smp[idx] * (1.0f / 32768.0f);
      float s1 = (float)v->smp[idx + 1] * (1.0f / 32768.0f);
      float smp = (s0 + (s1 - s0) * frac) * v->amp;
      v->smp_pos += v->smp_rate;
      float pan = v->pan;
      if (v->kind == 0) pan += trem * 0.22f;   /* suitcase tremolo drift */
      v->amp *= v->decay;
      if (pan > 0.9f) pan = 0.9f; if (pan < -0.9f) pan = -0.9f;
      float gl = 0.5f - 0.5f * pan, gr = 0.5f + 0.5f * pan;
      mix_l += smp * gl; mix_r += smp * gr;
    }
    float mono = 0.5f * (mix_l + mix_r);
    lp_state += (mono - lp_state) * k;
    float dry = lp_state;
    int read = delay_pos - delay_off;
    if (read < 0) read += DELAY_LEN;
    float echo = delay_buf[read];
    delay_buf[delay_pos] = dry + echo * 0.34f;
    delay_pos = (delay_pos + 1) % DELAY_LEN;
    float bal = (mix_r - mix_l) * 0.42f;
    float verb_l = reverb_side(0, dry - bal);
    float verb_r = reverb_side(1, dry + bal);
    float wet_l = dry - bal + echo * delay_mix * 0.55f + verb_l * 0.38f;
    float wet_r = dry + bal + echo * delay_mix * 0.55f + verb_r * 0.38f;
    float l = vd_tanh(wet_l * volume * 2.1f) * 0.85f;
    float r = vd_tanh(wet_r * volume * 2.1f) * 0.85f;
    out_l[i] = l; out_r[i] = r;
    float a = l < 0 ? -l : l;
    level = a > level ? a : level * 0.9995f;
  }
}

/* ---------------------------------------------------------------- drawing */
/* v1.3: the tea house is alive. Each part of the band is a living being
   painted in thermal colours - the bass is a warm pond-creature pulsing
   under the table, the chords are koi circling in tea-steam, the drums
   are fireflies, the melody leaves a trail of sparks. Heat follows the
   music: strikes feed the beings, time cools them. */
#define INK    0xF3E9D2u
#define DIM    0xB8A488u
#define WALL   0x140A14u
#define GOLD   0xE8B34Bu

static float now_s(void) { return (float)((double)vibe_frames() / (double)sr); }
static float last_draw_t;
static void cool_beings(float t) {
  float dt = t - last_draw_t; last_draw_t = t;
  if (dt < 0 || dt > 0.5f) dt = 0.016f;
  float k = 1.0f - dt * 1.9f; if (k < 0) k = 0;
  heat_bass *= k; heat_drum *= k; heat_lead *= k;
  heat_chord *= (1.0f - dt * 1.1f); chord_pulse *= (1.0f - dt * 2.6f);
  if (heat_chord < 0) heat_chord = 0; if (chord_pulse < 0) chord_pulse = 0;
}

/* thermal palette: cold violet -> magenta -> red -> orange -> gold -> white */
static uint32_t heat_col(float v) {
  if (v < 0) v = 0; if (v > 1) v = 1;
  static const uint32_t stops[6] = { 0x1B0B33, 0x5E145E, 0xB01E4A, 0xE4572E, 0xF2A541, 0xFFF3C4 };
  float x = v * 5.0f; int i = (int)x; if (i > 4) i = 4;
  return vg_mix(stops[i], stops[i + 1], x - (float)i);
}
static float hash1(int i) { uint32_t h = (uint32_t)i * 2654435761u; h ^= h >> 13; return (float)(h & 0xFFFF) / 65535.0f; }

/* a living thermal blob: concentric heat rings, wobbling outline */
static void being(float cx, float cy, float r, float heat, float t, float seed) {
  for (int ring = 5; ring >= 0; ring--) {
    float rr = r * (0.35f + 0.13f * ring) * (1.0f + 0.06f * vd_sin(t * 0.9f + seed + ring * 0.14f));
    float v = heat * (1.05f - 0.16f * ring) + 0.08f;
    vg_circle(cx + vd_sin(t * 0.4f + seed) * r * 0.08f,
              cy + vd_sin(t * 0.53f + seed + 0.3f) * r * 0.06f, rr, heat_col(v));
  }
}

/* a koi: segmented body swimming a sine path, thermal by pitch */
static void koi(float cx, float cy, float len, float t, float seed, float heat, float dir) {
  for (int seg = 6; seg >= 0; seg--) {
    float u = (float)seg / 6.0f;
    float x = cx + dir * (u - 0.5f) * len;
    float y = cy + vd_sin(t * 1.1f + seed + u * 0.55f) * len * 0.16f;
    float r = len * (0.16f - 0.11f * u) * (1.0f + heat * 0.35f);
    vg_circle(x, y, r, heat_col(0.25f + heat * 0.65f - u * 0.18f));
  }
  float tx = cx - dir * len * 0.62f;
  float ty = cy + vd_sin(t * 1.1f + seed + 0.55f) * len * 0.16f;
  vg_tri(tx, ty, tx - dir * len * 0.22f, ty - len * 0.16f, tx - dir * len * 0.22f, ty + len * 0.16f,
         heat_col(0.2f + heat * 0.4f));
  vg_circle(cx + dir * len * 0.42f, cy + vd_sin(t * 1.1f + seed) * len * 0.16f - len * 0.05f,
            len * 0.035f + 1.0f, 0x140A14);
}

/* fireflies / sparks: drum and melody energy made visible */
static void sparks(float cx, float cy, float rad, float heat, float t, int n, float seed) {
  if (heat < 0.04f) return;
  for (int i = 0; i < n; i++) {
    float a = hash1(i * 7 + (int)(seed * 100)) + t * (0.05f + 0.1f * hash1(i + 31));
    float rr = rad * (0.3f + 0.7f * hash1(i * 3 + 5)) * (0.7f + heat * 0.5f);
    float x = cx + vd_sin(a) * rr;
    float y = cy + vd_sin(a + 0.25f) * rr * 0.62f - heat * 14.0f * hash1(i + 9);
    float tw = 0.5f + 0.5f * vd_sin(t * 2.2f + hash1(i) * 1.0f);
    vg_circle(x, y, 1.6f + 2.6f * heat * tw, heat_col(0.45f + 0.55f * heat * tw));
  }
}

/* tea-steam vortex: spiral of warm dots above the cup */
static void steam_vortex(float cx, float cy, float s, float t, float heat) {
  for (int i = 0; i < 46; i++) {
    float u = (float)i / 46.0f;
    float a = u * 1.6f + t * (0.22f + heat * 0.35f) + hash1(i) * 0.05f;
    float rr = (6.0f + u * 46.0f) * s * (0.8f + heat * 0.45f);
    float x = cx + vd_sin(a) * rr;
    float y = cy - u * 74.0f * s + vd_sin(a + 0.25f) * rr * 0.30f;
    vg_circle(x, y, (1.4f + 3.2f * u) * s, heat_col(0.18f + heat * 0.6f * (1.0f - u) + u * 0.12f));
  }
}

static void thermal_sky(int w, int h, float t, uint32_t tint) {
  for (int y = 0; y < h; y += 6) {
    float u = (float)y / (float)h;
    float wave = 0.5f + 0.5f * vd_sin(t * 0.07f + u * 0.8f);
    uint32_t c = vg_mix(heat_col(0.06f + 0.20f * wave * (1.0f - u)), tint, 0.16f);
    vg_rect(0, y, w, 6, vg_mix(c, WALL, u * 0.55f));
  }
  /* drifting heat nebulae */
  for (int i = 0; i < 4; i++) {
    float cx = w * (0.18f + 0.22f * i) + vd_sin(t * 0.05f + i * 0.31f) * w * 0.05f;
    float cy = h * (0.30f + 0.13f * hash1(i + 77)) + vd_sin(t * 0.08f + i) * 12.0f;
    being(cx, cy, h * 0.30f, 0.16f + 0.20f * heat_chord, t, i * 0.37f);
  }
}

static void curtains_wave(int w, int h, int cw, float t) {
  for (int side = 0; side < 2; side++) {
    for (int x = 0; x < cw; x += 5) {
      float sway = vd_sin(t * 0.35f + x * 0.02f + side * 0.5f) * 3.0f;
      float v = 0.30f + 0.35f * (0.5f + 0.5f * vd_sin(x * 0.09f + t * 0.2f)) + heat_drum * 0.15f;
      int xx = side ? w - cw + x + (int)sway : x + (int)sway;
      vg_rect(xx, 0, 5, h, vg_mix(heat_col(v), 0x5E1220, 0.45f));
    }
    vg_rect(side ? w - cw - 3 : cw + 2, 0, 3, h, GOLD);
  }
  vg_rect(0, 0, w, 7, 0x3D0A18);
  for (int x = 0; x < w; x += 24)
    vg_circle((float)x + 12, 7 + vd_sin(t * 0.4f + x * 0.01f) * 2.0f, 9, vg_mix(heat_col(0.42f), 0x5E1220, 0.4f));
}

static void lantern_live(float cx, float cy, float r, float t, float seed, float beat) {
  float sway = vd_sin(t * 0.11f + seed) * r * 0.4f;
  float breathe = 1.0f + 0.10f * vd_sin(t * 0.45f + seed) + beat * 0.16f + heat_drum * 0.10f;
  float rr = r * breathe;
  vg_line(cx, 0, cx + sway, cy - rr, 2, 0x3A2A1E);
  being(cx + sway, cy, rr * 1.9f, 0.38f + beat * 0.4f + heat_drum * 0.25f, t, seed);
  vg_rect((int)(cx + sway - rr * 0.4f), (int)(cy - rr - 3), (int)(rr * 0.8f), 4, GOLD);
  vg_rect((int)(cx + sway - rr * 0.4f), (int)(cy + rr), (int)(rr * 0.8f), 4, GOLD);
  vg_line(cx + sway, cy + rr + 4, cx + sway + vd_sin(t * 0.6f + seed) * 4.0f, cy + rr + rr * 0.8f, 2, GOLD);
}

static void tea_cup_live(float cx, float cy, float s, float t) {
  steam_vortex(cx, cy - 6 * s, s, t, 0.25f + heat_chord);
  vg_rect((int)(cx - 52 * s), (int)(cy + 16 * s), (int)(104 * s), (int)(6 * s), 0x4A2E1B);
  vg_rect((int)(cx - 44 * s), (int)(cy + 22 * s), (int)(6 * s), (int)(26 * s), 0x38220F);
  vg_rect((int)(cx + 38 * s), (int)(cy + 22 * s), (int)(6 * s), (int)(26 * s), 0x38220F);
  vg_circle(cx, cy + 15 * s, 30 * s, 0x2B1A10);
  vg_tri(cx - 24 * s, cy, cx + 24 * s, cy, cx + 14 * s, cy + 15 * s, 0xEFE3CE);
  vg_tri(cx - 24 * s, cy, cx - 14 * s, cy + 15 * s, cx + 14 * s, cy + 15 * s, 0xEFE3CE);
  vg_rect((int)(cx - 24 * s), (int)(cy - 3 * s), (int)(48 * s), (int)(5 * s), heat_col(0.55f + heat_chord * 0.4f));
  /* the bass being glows under the table, pulsing on the quarters */
  being(cx, cy + 40 * s, (20.0f + heat_bass * 18.0f) * s, 0.25f + heat_bass * 0.75f, t, 0.71f);
}

static void tiles(int x0, int y0, int tw, int th, int gap, int font, float t) {
  for (int i = 0; i < 16; i++) {
    int col = i & 3, row = i >> 2;
    col = (i & 3) + ((row & 1) ? 4 : 0);
    row = row >> 1;
    int x = x0 + col * (tw + gap), y = y0 + row * (th + gap);
    int active = i == cur;
    if (active) {
      float v = 0.55f + chord_pulse * 0.45f;
      vg_round(x, y, tw, th, 6, heat_col(v));
      vg_frame(x - 2, y - 2, tw + 4, th + 4, 2, heat_col(0.75f + chord_pulse * 0.25f));
    } else {
      float idle = 0.10f + 0.07f * vd_sin(t * 0.3f + i * 0.11f);
      vg_round(x, y, tw, th, 6, vg_mix(heat_col(idle), CHORDS[i].colour, 0.30f));
      vg_frame(x, y, tw, th, 1, vg_mix(CHORDS[i].colour, WALL, 0.35f));
    }
    vg_text(CHORDS[i].name, x + tw / 2, y + th / 2 - 8, font, active ? 0x1D0A14 : INK, VG_CENTER);
  }
}

static void update_leds(void) {
  if (!leds_dirty) return;
  leds_dirty = 0;
  for (int i = 0; i < 16; i++)
    vibe_led_pad(i, CHORDS[i].colour, i == cur ? 1.0f : 0.16f);
}

void vibe_on_draw(uint16_t *fb) {
  (void)fb;
  float t = now_s();
  cool_beings(t);
  update_leds();
  if (help) { vg_clear(WALL); vg_controls("WOLO TEA JAZZ", HELP, (int)(sizeof HELP / sizeof HELP[0] / 2)); return; }
  float beat_ph = t * tempo / 60.0f;
  float beat = playing ? (1.0f - (beat_ph - (int)beat_ph)) : 0.25f;
  thermal_sky(480, 320, t, CHORDS[cur].colour);
  curtains_wave(480, 200, 40, t);
  lantern_live(76, 66, 14, t, 0.0f, beat);
  lantern_live(404, 66, 14, t, 0.37f, beat);
  vg_text("WOLO TEA JAZZ", 240, 14, VG_MED, GOLD, VG_CENTER);
  char buf[24];
  vg_text(vg_itoa((int)(tempo + 0.5f), buf), 436, 14, VG_MED, DIM, VG_RIGHT);
  vg_text("BPM", 436, 32, VG_SMALL, DIM, VG_RIGHT);
  if (playing) vg_circle(52, 20, 5, heat_col(0.6f + beat * 0.4f));
  if (auto_mode) vg_text(PROG_NAMES[prog], 86, 14, VG_SMALL, GOLD, VG_LEFT);
  /* chord koi: five chord tones swimming across the room */
  for (int i = 0; i < 5; i++) {
    float lane = 116.0f + i * 14.0f;
    float speed = 0.030f + 0.008f * i + heat_chord * 0.02f;
    float u = hash1(i * 13 + 3) + t * speed * ((i & 1) ? -1.0f : 1.0f);
    u = u - (int)u; if (u < 0) u += 1.0f;
    float x = 70.0f + u * 340.0f;
    koi(x, lane, 34.0f + heat_chord * 14.0f, t, i * 0.23f,
        0.3f + heat_chord * 0.7f, (i & 1) ? -1.0f : 1.0f);
  }
  sparks(240, 120, 150, heat_drum, t, 26, 0.13f);
  sparks(240, 100, 110, heat_lead, t, 18, 0.57f);
  /* the chord name, glowing with heat */
  vg_text(CHORDS[cur].name, 242, 56, VG_BIG | VG_X2, heat_col(0.35f + chord_pulse * 0.4f), VG_CENTER);
  vg_text(CHORDS[cur].name, 240, 54, VG_BIG | VG_X2,
          vg_mix(CHORDS[cur].colour, heat_col(0.8f), chord_pulse * 0.6f), VG_CENTER);
  vg_text(playing ? (auto_mode ? "the house band is alive" : "walking bass + brushes + comping")
                  : "tap a chord - PLAY wakes the band",
          240, 184, VG_SMALL, DIM, VG_CENTER);
  tea_cup_live(240, 146, 0.62f, t);
  tiles(8, 198, 54, 32, 4, VG_SMALL, t);
  const char *names[4] = { "FILTER", "TEMPO", "DELAY", "COMP" };
  float vals[4] = { cutoff, (tempo - 60) / 100.0f, delay_mix, density };
  for (int i = 0; i < 4; i++) {
    int x = 14 + i * 118;
    vg_text(names[i], x, 268, VG_SMALL, DIM, VG_LEFT);
    vg_rect(x + 52, 271, 52, 5, 0x2A1420);
    vg_rect(x + 52, 271, (int)(52 * vals[i]), 5, heat_col(0.45f + vals[i] * 0.5f));
    vibe_led_ring(VE_1 + i, vals[i], 0);
  }
  const char *f[6] = { "KEY C", "KEY D", "KEY Eb", "KEY F", "AUTO", "PLAY" };
  for (int i = 0; i < 6; i++) {
    int x = i * 80;
    int on = (i < 4 && auto_mode && prog == i) || (i == 4 && auto_mode) || (i == 5 && playing);
    vg_rect(x + 2, 284, 76, 34, on ? heat_col(0.55f + beat * 0.25f) : 0x20101C);
    vg_text(f[i], x + 40, 293, VG_BOLD, on ? INK : DIM, VG_CENTER);
  }
}

/* ------------------------------------------------------------------ stage */
void vibe_on_stage(uint16_t *fb, int w, int h) {
  (void)fb; (void)h;
  float t = now_s();
  cool_beings(t);
  float beat_ph = t * tempo / 60.0f;
  float beat = playing ? (1.0f - (beat_ph - (int)beat_ph)) : 0.25f;
  thermal_sky(w, 540, t, CHORDS[cur].colour);
  curtains_wave(w, 430, 86, t);
  lantern_live(185, 100, 32, t, 0.0f, beat);
  lantern_live(w - 185, 100, 32, t, 0.37f, beat);
  lantern_live(w / 2 - 200, 76, 22, t, 0.61f, beat);
  lantern_live(w / 2 + 200, 76, 22, t, 0.83f, beat);
  vg_text("WOLO TEA JAZZ", w / 2, 24, VG_BIG | VG_X2, GOLD, VG_CENTER);
  vg_text("a living jazz-chord tea house - ii V I, served warm", w / 2, 76, VG_MED | VG_X2, DIM, VG_CENTER);
  vg_text(CHORDS[cur].name, w / 2 + 3, 124, VG_BIG | VG_X2, heat_col(0.4f + chord_pulse * 0.4f), VG_CENTER);
  vg_text(CHORDS[cur].name, w / 2, 121, VG_BIG | VG_X2,
          vg_mix(CHORDS[cur].colour, heat_col(0.85f), chord_pulse * 0.6f), VG_CENTER);
  /* the pond: chord-tone koi circling the cup, bass being below */
  being(w / 2, 330, 120.0f + heat_bass * 46.0f, 0.22f + heat_bass * 0.7f, t, 0.71f);
  for (int i = 0; i < 5; i++) {
    float a = t * (0.06f + heat_chord * 0.05f) + i * 0.2f;
    float cx = w / 2 + vd_sin(a) * 250.0f;
    float cy = 300.0f + vd_sin(a + 0.25f) * 74.0f;
    float dir = vd_sin(a + 0.25f) > 0 ? 1.0f : -1.0f;
    koi(cx, cy, 74.0f + heat_chord * 26.0f, t, i * 0.23f, 0.3f + heat_chord * 0.7f, dir);
  }
  sparks(w / 2, 260, 320, heat_drum, t, 44, 0.13f);
  sparks(w / 2, 220, 240, heat_lead, t, 30, 0.57f);
  tea_cup_live(w / 2, 368, 1.05f, t);
  /* thermal level columns */
  int segs = (int)(level * 30.0f); if (segs > 10) segs = 10;
  for (int i = 0; i < 10; i++) {
    uint32_t c = i < segs ? heat_col(0.25f + i * 0.075f) : 0x241222;
    vg_circle(50, 470 - i * 34, 9, c);
    vg_circle(w - 50, 470 - i * 34, 9, c);
  }
  tiles(120, 454, 82, 34, 6, VG_MED, t);
}

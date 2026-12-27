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
 */
#include "vibe.h"
#include "vibe_gfx.h"
#include "vibe_dsp.h"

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
static float cutoff = 0.72f, tempo = 92.0f, delay_mix = 0.28f, density = 0.45f;
static float swing = 0.18f, volume = 0.8f;
static int transpose = 0;
static float level;                 /* for the stage meter */

/* ---------------------------------------------------------------- voices */
#define NVOICE 24
typedef struct { float phase, freq, amp, decay, pan; int kind; } voice_t;
/* kind: 0 chord (Rhodes-ish), 1 bass, 2 lead, 3 hat */
static voice_t voices[NVOICE];
static int voice_next;
static vd_noise noise_src = { 0x2545F491u };
static uint32_t rng_state = 0x9E3779B9u;

static float frand(void) {
  rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
  return (float)(rng_state >> 8) * (1.0f / 16777216.0f);
}

static void strike(int kind, int midi, float amp, float decay_s, float pan) {
  voice_t *v = &voices[voice_next];
  voice_next = (voice_next + 1) % NVOICE;
  v->kind = kind;
  v->phase = 0.0f;
  v->freq = vd_mtof((float)(midi + transpose));
  v->amp = amp;
  v->decay = vd_coef(decay_s, sr);
  v->pan = pan;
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
    strike(0, c->notes[i], vel * (0.16f - 0.012f * (float)i), decay_s, pan);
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
  /* auto progression: a fresh chord every two bars */
  if (auto_mode && step > 0 && (step % 16) == 0) {
    prog_pos = (prog_pos + 1) & 3;
    play_chord(PROGS[prog][prog_pos], 0.55f, 1.8f);
    c = &CHORDS[cur];
  }
  /* walking bass on the quarters */
  if (bass_on && (in_bar & 1) == 0) {
    static const int8_t walk[4] = { 0, 7, 12, 10 };
    int q = in_bar / 2;
    int note = c->bass + walk[q];
    if (q == 3 && auto_mode) {      /* chromatic approach to the next root */
      int nxt = CHORDS[PROGS[prog][(prog_pos + 1) & 3]].bass;
      note = nxt + 12 - 1;
      if (note > c->bass + 14) note -= 12;
    }
    if (bass_midi_last >= 0) midi_note(1, bass_midi_last, 0);
    strike(1, note, 0.34f, 0.42f, 0.0f);
    bass_midi_last = note + transpose;
    midi_note(1, bass_midi_last, 96);
  }
  /* ride hats: every eighth, offbeats softer, the "and of 4" lifts */
  if (drums_on) {
    float a = (in_bar & 1) ? 0.05f : 0.10f;
    if (in_bar == 7) a = 0.13f;
    strike(3, 0, a, in_bar == 7 ? 0.16f : 0.05f, 0.25f);
  }
  /* comping: Charleston-ish spots, density decides */
  if ((in_bar == 0 || in_bar == 3 || in_bar == 6) && frand() < density)
    play_chord(cur, 0.4f + 0.3f * frand(), 0.7f);
  step++;
}

/* ------------------------------------------------------------------ init */
static const vibe_param PARAMS[] = {
  { "cutoff",  "Cutoff",  0, 1,   0.72f, "",    0, 0 },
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
  vibe_log("WOLO TEA JAZZ - the kettle is on");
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

void vibe_on_audio(const float *in, float *out_l, float *out_r, int frames) {
  (void)in;
  float eighth = sr * 30.0f / tempo;                    /* samples per 8th */
  float k = 0.01f + cutoff * cutoff * 0.45f;            /* one-pole lowpass */
  int delay_off = (int)(eighth * 1.5f);                 /* dotted eighth */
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
    float mix_l = 0, mix_r = 0;
    for (int vi = 0; vi < NVOICE; vi++) {
      voice_t *v = &voices[vi];
      if (v->amp < 0.0004f) continue;
      float s;
      if (v->kind == 3) {                               /* hat: bright noise */
        float nz = vd_noise_next(&noise_src);
        s = nz * v->amp;
      } else {
        v->phase += v->freq / sr;
        if (v->phase >= 1.0f) v->phase -= 1.0f;
        float p = v->phase;
        if (v->kind == 0)       /* Rhodes-ish: fundamental + bell partial */
          s = (vd_sin(p) + 0.35f * vd_sin(p * 2.0f) + 0.12f * vd_sin(p * 3.01f)) * v->amp;
        else if (v->kind == 1)  /* bass: round, a little edge */
          s = (vd_sin(p) + 0.18f * vd_sin(p * 2.0f)) * v->amp;
        else                    /* lead: soft and vocal */
          s = (vd_sin(p) + 0.25f * vd_sin(p * 2.0f)) * v->amp;
      }
      v->amp *= v->decay;
      float gl = 0.5f - 0.5f * v->pan, gr = 0.5f + 0.5f * v->pan;
      mix_l += s * gl; mix_r += s * gr;
    }
    float mono = 0.5f * (mix_l + mix_r);
    lp_state += (mono - lp_state) * k;
    float dry = lp_state;
    int read = delay_pos - delay_off;
    if (read < 0) read += DELAY_LEN;
    float echo = delay_buf[read];
    delay_buf[delay_pos] = dry + echo * 0.38f;
    delay_pos = (delay_pos + 1) % DELAY_LEN;
    float wet = dry + echo * delay_mix * 0.7f;
    float bal = (mix_r - mix_l) * 0.35f;               /* keep a little width */
    float l = vd_tanh((wet - bal) * volume * 1.4f) * 0.8f;
    float r = vd_tanh((wet + bal) * volume * 1.4f) * 0.8f;
    out_l[i] = l; out_r[i] = r;
    float a = l < 0 ? -l : l;
    level = a > level ? a : level * 0.9995f;
  }
}

/* ---------------------------------------------------------------- drawing */
#define INK    0xF3E9D2u
#define DIM    0x9A8B78u
#define WALL   0x1D1410u
#define CURTAIN 0x8E1F2Fu
#define CURTAIN_D 0x5E1220u
#define GOLD   0xE8B34Bu

static float now_s(void) { return (float)((double)vibe_frames() / (double)sr); }

static void curtains(int w, int h, int cw) {
  for (int side = 0; side < 2; side++) {
    int x0 = side ? w - cw : 0;
    for (int x = 0; x < cw; x += 6) {
      uint32_t c = ((x / 6) & 1) ? CURTAIN : CURTAIN_D;
      vg_rect(x0 + x, 0, 6, h, c);
    }
    vg_rect(side ? w - cw - 3 : cw, 0, 3, h, GOLD);   /* gold trim */
  }
  vg_rect(0, 0, w, 8, CURTAIN_D);                     /* valance */
  for (int x = 0; x < w; x += 24) vg_circle((float)x + 12, 8, 9, CURTAIN);
}

static void lantern(float cx, float cy, float r, float t, float seed) {
  float sway = vd_sin(t * 0.11f + seed) * r * 0.35f;
  vg_line(cx, 0, cx + sway, cy - r, 2, 0x3A2A1E);
  vg_circle(cx + sway, cy, r, 0xC93B2E);
  vg_circle(cx + sway, cy, r * 0.72f, 0xE4572E);
  vg_circle(cx + sway, cy, r * 0.42f, 0xF2A541);
  vg_rect((int)(cx + sway - r * 0.4f), (int)(cy - r - 3), (int)(r * 0.8f), 4, GOLD);
  vg_rect((int)(cx + sway - r * 0.4f), (int)(cy + r), (int)(r * 0.8f), 4, GOLD);
  vg_line(cx + sway, cy + r + 4, cx + sway, cy + r + r * 0.7f, 2, GOLD);
}

static void tea_cup(float cx, float cy, float s, float t) {
  /* table */
  vg_rect((int)(cx - 52 * s), (int)(cy + 16 * s), (int)(104 * s), (int)(6 * s), 0x4A2E1B);
  vg_rect((int)(cx - 44 * s), (int)(cy + 22 * s), (int)(6 * s), (int)(26 * s), 0x38220F);
  vg_rect((int)(cx + 38 * s), (int)(cy + 22 * s), (int)(6 * s), (int)(26 * s), 0x38220F);
  /* cup + saucer */
  vg_circle(cx, cy + 15 * s, 30 * s, 0x2B1A10);
  vg_tri(cx - 24 * s, cy, cx + 24 * s, cy, cx + 14 * s, cy + 15 * s, 0xEFE3CE);
  vg_tri(cx - 24 * s, cy, cx - 14 * s, cy + 15 * s, cx + 14 * s, cy + 15 * s, 0xEFE3CE);
  vg_rect((int)(cx - 24 * s), (int)(cy - 3 * s), (int)(48 * s), (int)(5 * s), 0xB5651D);
  /* steam: three wavy strands */
  for (int strand = -1; strand <= 1; strand++) {
    float px = cx + strand * 11 * s, py = cy - 8 * s;
    for (int i = 1; i <= 10; i++) {
      float yy = cy - 8 * s - i * 5.5f * s;
      float xx = cx + strand * 11 * s +
                 vd_sin(t * 0.35f + i * 0.09f + strand * 0.22f) * 6.0f * s * (0.4f + i * 0.08f);
      vg_line(px, py, xx, yy, 2.2f * s, vg_mix(0x8A7A66, WALL, i / 13.0f));
      px = xx; py = yy;
    }
  }
}

static void tiles(int x0, int y0, int tw, int th, int gap, int font) {
  for (int i = 0; i < 16; i++) {
    int col = i & 3, row = i >> 2;
    /* display shows two rows of eight: remap so rows of the grid stay keys */
    col = (i & 3) + ((row & 1) ? 4 : 0);
    row = row >> 1;
    int x = x0 + col * (tw + gap), y = y0 + row * (th + gap);
    int active = i == cur;
    vg_round(x, y, tw, th, 6, active ? CHORDS[i].colour : 0x2A1E16);
    if (!active) vg_frame(x, y, tw, th, 1, vg_mix(CHORDS[i].colour, WALL, 0.45f));
    vg_text(CHORDS[i].name, x + tw / 2, y + th / 2 - 8, font,
            active ? 0x1D1410 : INK, VG_CENTER);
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
  update_leds();
  vg_clear(WALL);
  if (help) { vg_controls("WOLO TEA JAZZ", HELP, (int)(sizeof HELP / sizeof HELP[0] / 2)); return; }
  curtains(480, 196, 44);
  lantern(86, 52, 17, t, 0.0f);
  lantern(394, 52, 17, t, 0.37f);
  vg_text("WOLO TEA JAZZ", 240, 16, VG_MED, GOLD, VG_CENTER);
  char buf[24];
  vg_text(vg_itoa((int)(tempo + 0.5f), buf), 452, 16, VG_MED, DIM, VG_RIGHT);
  vg_text("BPM", 452, 34, VG_SMALL, DIM, VG_RIGHT);
  if (playing) vg_circle(66, 24, 5, 0x7BD88F);
  if (auto_mode) vg_text(PROG_NAMES[prog], 66, 36, VG_SMALL, GOLD, VG_CENTER);
  /* the chord, big */
  vg_text(CHORDS[cur].name, 240, 58, VG_BIG | VG_X2, CHORDS[cur].colour, VG_CENTER);
  vg_text(playing ? (auto_mode ? "the house band is playing" : "walking bass + ride + comping")
                  : "tap a chord - PLAY wakes the band",
          240, 108, VG_SMALL, DIM, VG_CENTER);
  tea_cup(240, 148, 0.72f, t);
  /* chord tiles (touch) */
  tiles(8, 196, 54, 34, 4, VG_SMALL);
  /* encoder strip */
  const char *names[4] = { "FILTER", "TEMPO", "DELAY", "COMP" };
  float vals[4] = { cutoff, (tempo - 60) / 100.0f, delay_mix, density };
  for (int i = 0; i < 4; i++) {
    int x = 14 + i * 118;
    vg_text(names[i], x, 270, VG_SMALL, DIM, VG_LEFT);
    vg_rect(x + 52, 273, 52, 5, 0x2A1E16);
    vg_rect(x + 52, 273, (int)(52 * vals[i]), 5, GOLD);
    vibe_led_ring(VE_1 + i, vals[i], 0);
  }
  /* soft-key strip */
  const char *f[6] = { "KEY C", "KEY D", "KEY Eb", "KEY F", "AUTO", "PLAY" };
  for (int i = 0; i < 6; i++) {
    int x = i * 80;
    int on = (i < 4 && auto_mode && prog == i) || (i == 4 && auto_mode) || (i == 5 && playing);
    vg_rect(x + 2, 284, 76, 34, on ? 0x8E1F2F : 0x241812);
    vg_text(f[i], x + 40, 293, VG_BOLD, on ? INK : DIM, VG_CENTER);
  }
}

/* ------------------------------------------------------------------ stage */
void vibe_on_stage(uint16_t *fb, int w, int h) {
  (void)fb;
  float t = now_s();
  vg_clear(WALL);
  curtains(w, 400, 92);
  lantern(190, 96, 34, t, 0.0f);
  lantern(w - 190, 96, 34, t, 0.37f);
  lantern(w / 2 - 190, 74, 24, t, 0.61f);
  lantern(w / 2 + 190, 74, 24, t, 0.83f);
  vg_text("WOLO TEA JAZZ", w / 2, 26, VG_BIG | VG_X2, GOLD, VG_CENTER);
  vg_text("a jazz-chord tea house - ii V I, served warm", w / 2, 78, VG_MED | VG_X2, DIM, VG_CENTER);
  vg_text(CHORDS[cur].name, w / 2, 128, VG_BIG | VG_X2, CHORDS[cur].colour, VG_CENTER);
  /* staff with the chord tones floating on it */
  int sy = 250;
  for (int i = 0; i < 5; i++) vg_rect(150, sy + i * 16, w - 300, 2, 0x4A3826);
  for (int i = 0; i < 5; i++) {
    int note = CHORDS[cur].notes[i];
    float bob = vd_sin(t * 0.5f + i * 0.13f) * 4.0f;
    float x = 230.0f + i * ((w - 460) / 4.0f);
    float y = sy + 64 - (note - 50) * 4.0f + bob;
    vg_circle(x, y, 13, CHORDS[cur].colour);
    vg_circle(x, y, 6, INK);
  }
  tea_cup(w / 2, 372, 1.15f, t);
  /* level lanterns at the sides */
  int segs = (int)(level * 3.0f * 10);
  if (segs > 10) segs = 10;
  for (int i = 0; i < 10; i++) {
    uint32_t c = i < segs ? GOLD : 0x2A1E16;
    vg_circle(52, 470 - i * 34, 9, c);
    vg_circle(w - 52, 470 - i * 34, 9, c);
  }
  tiles(120, 452, 82, 36, 6, VG_MED);
  (void)h;
}

/* gui_sfx.c - sound effects, synthesized at start-up
 *
 * No audio files. Every effect is built from a handful of instrument models that suit a
 * Warring States setting instead of arcade beeps:
 *   pluck()  plucked silk string (guzheng / guqin), Karplus-Strong
 *   bell()   bronze chime bell (bianzhong), inharmonic partials
 *   drum()   war drum, a pitch-dropping membrane plus a thump of noise
 *   gong()   gong, many inharmonic partials that bloom and glide
 *   wood()   wooden clapper (bangzi / muyu)
 *   clash()  bronze blades meeting (sword, ge, halberd)
 *   shing()  a blade drawn or scraped
 *   armour() / tramp()  armour shaking, boots and hooves
 *   horn()   war horn
 *   swish()  band-passed noise: wind, banners, paper
 * The battle events (orders, marching, fighting, capture, alarms) lean on drums, blades and
 * horns so the board sounds like a battlefield; the quiet diplomatic ones (secret line,
 * messages, cards) stay with strings and chimes.
 * Melodies use the pentatonic scale (gong shang jue zhi yu = C D E G A). Each effect gets a
 * short room reverb and is normalized to its own peak so loud and quiet events stay balanced.
 * Without an audio device the window simply stays silent.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"

#define SR   44100
#define TAU  6.2831853f
#define TAIL 0.30f /* seconds of reverb tail added to every effect */

/* pentatonic notes, Hz */
#define C4 261.63f
#define D4 293.66f
#define E4 329.63f
#define G4 392.00f
#define A4 440.00f
#define C5 523.25f
#define D5 587.33f
#define E5 659.26f
#define G5 783.99f
#define A5 880.00f
#define C6 1046.50f
#define D6 1174.66f
#define E6 1318.51f

typedef struct {
    float *s;
    int n;
} Buf;

static Sound snd[SFX_N];
static bool ready;
static double last_play[SFX_N];

/* deterministic noise: the same sounds on every machine and every run */
static unsigned rng = 0x5eed1234u;
static float rnd(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (float)(rng >> 8) / 8388608.0f - 1.0f; /* [-1, 1) */
}

static void add(Buf *b, int i, float x)
{
    if (i >= 0 && i < b->n)
        b->s[i] += x;
}

/* plucked string; decay = seconds to fall by 1/e, bright in (0,1] colours the pluck */
static void pluck(Buf *b, float t0, float f, float vol, float decay, float bright)
{
    /* the in-place loop is p - 0.5 samples long (the averaging filter reads one sample ahead);
     * an all-pass adds the missing fraction so the string is in tune (Jaffe & Smith) */
    float period = (float)SR / f + 0.5f;
    int p = (int)(period - 0.1f);
    if (p < 2)
        p = 2;
    float frac = period - (float)p, ap = (1.0f - frac) / (1.0f + frac), ax = 0, ay = 0;
    float *d = calloc((size_t)p, sizeof *d);
    if (!d)
        return;
    float lp = 0, mean = 0;
    for (int i = 0; i < p; i++) {
        lp += bright * (rnd() - lp);
        d[i] = lp;
        mean += lp;
    }
    mean /= (float)p;
    float peak = 1e-6f;
    for (int i = 0; i < p; i++) {
        d[i] -= mean;
        peak = fmaxf(peak, fabsf(d[i]));
    }
    for (int i = 0; i < p; i++)
        d[i] /= peak;
    float loss = expf(-1.0f / (decay * SR));
    int start = (int)(t0 * SR), len = (int)(decay * 5 * SR);
    for (int i = 0, k = 0; i < len && start + i < b->n; i++) {
        float y = d[k];
        int k1 = k + 1 == p ? 0 : k + 1;
        float avg = loss * 0.5f * (d[k] + d[k1]);
        ay = ap * avg + ax - ap * ay;
        ax = avg;
        d[k] = ay;
        k = k1;
        float fade = (float)(len - i) / (SR * 0.02f);
        add(b, start + i, y * vol * (fade < 1 ? fade : 1));
    }
    free(d);
}

/* one decaying sine partial with a short attack */
static void partial(Buf *b, float t0, float f, float vol, float atk, float decay, float glide)
{
    int start = (int)(t0 * SR), len = (int)((atk + decay * 6) * SR);
    float ph = rnd() * 3.14159f;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float t = (float)i / SR;
        float ff = f * (1.0f + glide * (1.0f - expf(-t / 0.4f)));
        ph += TAU * ff / SR;
        float env = t < atk ? t / atk : expf(-(t - atk) / decay);
        add(b, start + i, sinf(ph) * vol * env);
    }
}

/* short burst of low-passed noise: the strike of a mallet or a pick */
static void strike(Buf *b, float t0, float vol, float bright, float decay)
{
    int start = (int)(t0 * SR), len = (int)(decay * 6 * SR);
    float lp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        lp += bright * (rnd() - lp);
        add(b, start + i, lp * vol * expf(-(float)i / (decay * SR)));
    }
}

static void bell(Buf *b, float t0, float f, float vol, float decay)
{
    static const float r[] = {1.0f, 2.32f, 3.73f, 4.91f, 6.72f};
    static const float a[] = {1.0f, 0.55f, 0.35f, 0.20f, 0.12f};
    for (int k = 0; k < 5; k++)
        partial(b, t0, f * r[k], vol * a[k], 0.002f, decay / (1.0f + 0.7f * (float)k), 0);
    partial(b, t0, f * 1.004f, vol * 0.35f, 0.002f, decay, 0); /* slow beating, like real bronze */
    strike(b, t0, vol * 0.25f, 0.5f, 0.004f);
}

static void drum(Buf *b, float t0, float f, float vol, float decay)
{
    int start = (int)(t0 * SR), len = (int)(decay * 6 * SR);
    float p1 = 0, p2 = 0, p3 = 0, lp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float t = (float)i / SR;
        float bend = 1.0f + 0.9f * expf(-t / 0.022f);
        p1 += TAU * f * bend / SR;
        p2 += TAU * f * 1.59f * bend / SR;
        p3 += TAU * f * 2.30f * bend / SR;
        lp += 0.25f * (rnd() - lp);
        /* the higher modes and the slap carry the drum on small speakers that drop the fundamental */
        float x = sinf(p1) * expf(-t / decay) + 0.35f * sinf(p2) * expf(-t / (decay * 0.5f)) +
                  0.22f * sinf(p3) * expf(-t / (decay * 0.3f)) + 1.6f * lp * expf(-t / 0.02f);
        add(b, start + i, x * vol);
    }
}

static void gong(Buf *b, float t0, float f, float vol, float decay, float glide)
{
    static const float r[] = {1.0f, 1.47f, 2.09f, 2.56f, 3.14f, 3.73f, 4.61f, 5.26f, 6.30f, 7.41f, 8.62f, 10.1f, 11.8f};
    for (int k = 0; k < 13; k++)
        partial(b, t0, f * r[k], vol / powf((float)k + 1, 0.45f), 0.004f + 0.02f * (float)k,
                decay / (1.0f + 0.18f * (float)k), glide);
    strike(b, t0, vol * 0.5f, 0.3f, 0.01f);
}

static void wood(Buf *b, float t0, float f, float vol)
{
    partial(b, t0, f, vol, 0.0008f, 0.028f, 0);
    partial(b, t0, f * 2.71f, vol * 0.35f, 0.0008f, 0.012f, 0);
    strike(b, t0, vol * 0.3f, 0.7f, 0.002f);
}

/* bronze blades meeting; pitch scales the blade: 1 = sword, below 1 = heavier ge / halberd */
static void clash(Buf *b, float t0, float pitch, float vol)
{
    static const float f[] = {2280, 3410, 4170, 5520, 6890, 8120, 9650};
    for (int k = 0; k < 7; k++)
        partial(b, t0, f[k] * pitch * (1.0f + 0.015f * rnd()), vol / (1.0f + 0.35f * (float)k), 0.0008f,
                0.22f / (1.0f + 0.3f * (float)k), 0);
    partial(b, t0, 1250 * pitch, vol * 0.5f, 0.0008f, 0.05f, 0); /* the body of the blow */
    strike(b, t0, vol * 1.1f, 0.95f, 0.010f);
}

/* a blade sliding along a blade, or out of its scabbard: rising scrape that ends ringing */
static void shing(Buf *b, float t0, float dur, float vol)
{
    int start = (int)(t0 * SR), len = (int)(dur * SR);
    float lo = 0, bp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float u = (float)i / (float)len;
        float fc = 2500 + 4500 * u;
        float k = 2.0f * sinf(3.14159f * fc / SR), q = 0.08f; /* narrow band: metallic */
        float hi = rnd() - lo - q * bp;
        bp += k * hi;
        lo += k * bp;
        add(b, start + i, bp * vol * 0.25f * u * u);
    }
    partial(b, t0 + dur * 0.92f, 4700, vol * 0.5f, 0.002f, 0.25f, 0);
    partial(b, t0 + dur * 0.92f, 6350, vol * 0.3f, 0.002f, 0.18f, 0);
}

/* chain and scale armour shaking: a scatter of tiny metal ticks */
static void armour(Buf *b, float t0, float dur, float vol)
{
    for (int i = 0; i < (int)(dur * 70); i++) {
        float t = t0 + dur * (0.5f + 0.5f * rnd());
        partial(b, t, 3500 + 2500 * (rnd() + 1), vol * (0.5f + 0.25f * rnd()), 0.0005f, 0.012f, 0);
    }
}

/* boots and hooves on earth: dull low thumps */
static void tramp(Buf *b, float t0, int steps, float gap, float vol)
{
    for (int i = 0; i < steps; i++) {
        float t = t0 + gap * (float)i + 0.02f * rnd();
        drum(b, t, 150 + 30 * rnd(), vol * 0.25f, 0.03f);
        strike(b, t, vol * 0.8f, 0.06f, 0.02f);
    }
}

/* war horn: a reedy tone that scoops up to pitch, with a slow vibrato and some breath */
static void horn(Buf *b, float t0, float dur, float f, float vol)
{
    int start = (int)(t0 * SR), len = (int)(dur * SR);
    float ph = 0, lp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float t = (float)i / SR;
        float ff = f * (1.0f - 0.06f * expf(-t / 0.07f)) * (1.0f + 0.004f * sinf(TAU * 5.2f * t) * fminf(t / 0.3f, 1));
        ph += TAU * ff / SR;
        if (ph > TAU)
            ph -= TAU;
        float env = fminf(t / 0.06f, 1) * fminf((float)(len - i) / (SR * 0.12f), 1);
        float bright = 0.4f + 0.6f * env; /* blown harder, more harmonics */
        float x = 0;
        for (int h = 1; h <= 14 && ff * (float)h < 9000; h++)
            x += sinf(ph * (float)h) / (float)h * powf(bright, (float)h * 0.35f);
        lp += 0.1f * (rnd() - lp);
        add(b, start + i, (x * 0.6f + lp * 0.4f * env) * vol * env);
    }
}

/* noise through a band-pass whose centre sweeps f0 -> f1, rising and falling over dur */
static void swish(Buf *b, float t0, float dur, float f0, float f1, float vol)
{
    int start = (int)(t0 * SR), len = (int)(dur * SR);
    float lo = 0, bp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float u = (float)i / (float)len;
        float fc = f0 + (f1 - f0) * u;
        float k = 2.0f * sinf(3.14159f * fc / SR), q = 0.35f;
        float hi = rnd() - lo - q * bp;
        bp += k * hi;
        lo += k * bp;
        add(b, start + i, bp * vol * sinf(3.14159f * u));
    }
}

/* ---------- the effects ---------- */

static void f_click(Buf *b) { wood(b, 0, 1450, 0.6f); }
static void f_select(Buf *b) /* a hand on the hilt: small metal tick */
{
    clash(b, 0, 1.25f, 0.18f);
    drum(b, 0, 180, 0.25f, 0.03f);
}
static void f_send(Buf *b) /* orders given: a sword drawn */
{
    shing(b, 0, 0.16f, 0.9f);
    drum(b, 0, 120, 0.35f, 0.05f);
}
static void f_depart(Buf *b) /* troops march out: two drum beats, armour and boots */
{
    drum(b, 0, 96, 0.9f, 0.12f);
    drum(b, 0.16f, 88, 0.75f, 0.14f);
    armour(b, 0.02f, 0.40f, 0.12f);
    tramp(b, 0.05f, 4, 0.09f, 0.5f);
}
static void f_arrive(Buf *b) /* they halt: boots stamp, a single drum */
{
    tramp(b, 0, 2, 0.07f, 0.5f);
    drum(b, 0.12f, 120, 0.6f, 0.09f);
    armour(b, 0.10f, 0.12f, 0.08f);
}
static void f_fight(Buf *b) /* blades meet: a drum and two clashes */
{
    drum(b, 0, 72, 1.0f, 0.18f);
    clash(b, 0.00f, 1.00f, 0.55f);
    clash(b, 0.11f, 0.85f, 0.35f);
}
static void f_capture(Buf *b) /* the city is ours: two drum beats and a bronze bell */
{
    drum(b, 0, 90, 0.8f, 0.10f);
    drum(b, 0.11f, 90, 0.9f, 0.12f);
    bell(b, 0.11f, C5, 0.35f, 0.35f);
}
static void f_spawn(Buf *b) { bell(b, 0, A5, 0.35f, 0.15f); }
static void f_pickup(Buf *b)
{
    pluck(b, 0, A5, 0.5f, 0.2f, 0.6f);
    bell(b, 0.06f, E6, 0.3f, 0.2f);
}
static void f_alert(Buf *b) /* alarm: hurried drums, a low horn and a gong */
{
    for (int i = 0; i < 4; i++)
        drum(b, 0.08f * (float)i, 115, 0.7f, 0.07f);
    horn(b, 0.30f, 0.60f, D4, 0.35f);
    gong(b, 0.30f, 210, 0.4f, 0.35f, 0.04f);
}
static void f_line(Buf *b) /* two soft chimes */
{
    bell(b, 0, A5, 0.4f, 0.25f);
    bell(b, 0.14f, D6, 0.35f, 0.3f);
}
static void f_msg(Buf *b) { pluck(b, 0, E6, 0.45f, 0.18f, 0.45f); }
static void f_card(Buf *b) /* a slip of bamboo or silk, then a small chime */
{
    swish(b, 0, 0.16f, 1800, 4200, 0.35f);
    bell(b, 0.10f, G5 * 2, 0.18f, 0.15f);
}
static void f_endgame(Buf *b) /* the net closes: drum roll, a long horn and a great gong */
{
    for (int i = 0; i < 8; i++)
        drum(b, 0.06f * (float)i, 70, 0.35f + 0.07f * (float)i, 0.08f);
    drum(b, 0.5f, 66, 1.0f, 0.3f);
    gong(b, 0.5f, 135, 0.7f, 0.9f, -0.02f);
    horn(b, 0.55f, 1.4f, A4 / 2, 0.45f);
}
static void f_count(Buf *b) { drum(b, 0, 120, 0.8f, 0.07f); }
static void f_go(Buf *b) /* charge: drum, horn and a clash of blades */
{
    drum(b, 0, 76, 1.0f, 0.2f);
    clash(b, 0.0f, 1.0f, 0.35f);
    horn(b, 0.05f, 0.7f, D4, 0.4f);
    horn(b, 0.05f, 0.7f, A4, 0.22f);
}
static void f_win(Buf *b) /* victory: drum roll, a rising horn call, then bells */
{
    for (int i = 0; i < 6; i++)
        drum(b, 0.07f * (float)i, 90, 0.5f + 0.08f * (float)i, 0.09f);
    horn(b, 0.42f, 0.30f, G4, 0.35f);
    horn(b, 0.72f, 0.30f, C5, 0.35f);
    horn(b, 1.02f, 1.00f, C5, 0.35f);
    horn(b, 1.02f, 1.00f, G4, 0.22f);
    drum(b, 1.02f, 70, 1.0f, 0.3f);
    clash(b, 1.02f, 1.0f, 0.3f);
    bell(b, 1.02f, C5, 0.35f, 0.8f);
    bell(b, 1.02f, G5, 0.25f, 0.7f);
}
static void f_error(Buf *b) /* a dull knock */
{
    wood(b, 0, 260, 0.7f);
    wood(b, 0.09f, 220, 0.5f);
}

/* Schroeder reverb: four damped combs into two all-passes, mixed in at `wet` */
static void reverb(Buf *b, float wet)
{
    static const int cd[4] = {1310, 1636, 1813, 1927}, ad[2] = {221, 75};
    float *w = calloc((size_t)b->n, sizeof *w);
    if (!w)
        return;
    for (int c = 0; c < 4; c++) {
        float *line = calloc((size_t)cd[c], sizeof *line), lp = 0;
        if (!line)
            continue;
        for (int i = 0, k = 0; i < b->n; i++) {
            float y = line[k];
            lp += 0.45f * (y - lp);
            line[k] = b->s[i] + 0.76f * lp;
            k = k + 1 == cd[c] ? 0 : k + 1;
            w[i] += y * 0.25f;
        }
        free(line);
    }
    for (int a = 0; a < 2; a++) {
        float *line = calloc((size_t)ad[a], sizeof *line);
        if (!line)
            continue;
        for (int i = 0, k = 0; i < b->n; i++) {
            float d = line[k], x = w[i];
            line[k] = x + 0.6f * d;
            w[i] = d - 0.6f * x;
            k = k + 1 == ad[a] ? 0 : k + 1;
        }
        free(line);
    }
    for (int i = 0; i < b->n; i++)
        b->s[i] += wet * w[i];
    free(w);
}

static Sound make(float seconds, void (*fill)(Buf *), float level, float wet)
{
    Buf b = {calloc((size_t)((seconds + TAIL) * SR) + 1, sizeof(float)), (int)((seconds + TAIL) * SR)};
    short *pcm = calloc((size_t)b.n + 1, sizeof(short));
    Sound s = {0};
    if (b.s && pcm) {
        fill(&b);
        reverb(&b, wet);
        float hp_x = 0, hp_y = 0; /* DC blocker (~20 Hz high-pass) */
        for (int i = 0; i < b.n; i++) {
            hp_y = b.s[i] - hp_x + 0.997f * hp_y;
            hp_x = b.s[i];
            b.s[i] = hp_y;
        }
        float peak = 1e-6f;
        for (int i = 0; i < b.n; i++)
            peak = fmaxf(peak, fabsf(b.s[i]));
        float gain = level / peak;
        for (int i = 0; i < b.n; i++) {
            float fade = (float)(b.n - i) / (SR * 0.03f); /* end at true silence: no clicks */
            pcm[i] = (short)(b.s[i] * gain * (fade < 1 ? fade : 1) * 32000.0f);
        }
        Wave w = {.frameCount = (unsigned int)b.n, .sampleRate = SR, .sampleSize = 16, .channels = 1, .data = pcm};
        s = LoadSoundFromWave(w);
    }
    free(b.s);
    free(pcm);
    return s;
}

void sfx_init(void)
{
    InitAudioDevice();
    if (!IsAudioDeviceReady())
        return;
    /* len: seconds of sound before the reverb tail; level: peak (0..1) so frequent UI ticks stay
     * soft and the big moments stand out; wet: how much room */
    static const struct {
        float len;
        void (*fill)(Buf *);
        float level, wet;
    } def[SFX_N] = {
        [SFX_CLICK] = {0.08f, f_click, 0.30f, 0.10f},     [SFX_SELECT] = {0.30f, f_select, 0.35f, 0.15f},
        [SFX_SEND] = {0.40f, f_send, 0.45f, 0.12f},       [SFX_DEPART] = {0.45f, f_depart, 0.60f, 0.15f},
        [SFX_ARRIVE] = {0.40f, f_arrive, 0.45f, 0.15f},   [SFX_FIGHT] = {0.55f, f_fight, 0.75f, 0.15f},
        [SFX_CAPTURE] = {0.70f, f_capture, 0.65f, 0.18f}, [SFX_SPAWN] = {0.40f, f_spawn, 0.30f, 0.20f},
        [SFX_PICKUP] = {0.45f, f_pickup, 0.45f, 0.20f},   [SFX_ALERT] = {1.20f, f_alert, 0.75f, 0.20f},
        [SFX_LINE] = {0.70f, f_line, 0.45f, 0.25f},       [SFX_MSG] = {0.35f, f_msg, 0.35f, 0.20f},
        [SFX_CARD] = {0.45f, f_card, 0.35f, 0.20f},       [SFX_ENDGAME] = {2.90f, f_endgame, 0.85f, 0.25f},
        [SFX_COUNT] = {0.30f, f_count, 0.50f, 0.10f},     [SFX_GO] = {0.90f, f_go, 0.70f, 0.22f},
        [SFX_WIN] = {2.80f, f_win, 0.75f, 0.28f},         [SFX_ERROR] = {0.22f, f_error, 0.45f, 0.08f},
    };
    for (int i = 0; i < SFX_N; i++)
        snd[i] = make(def[i].len, def[i].fill, def[i].level, def[i].wet);
    ready = true;
}

void sfx_free(void)
{
    if (!ready)
        return;
    for (int i = 0; i < SFX_N; i++)
        UnloadSound(snd[i]);
    CloseAudioDevice();
    ready = false;
}

/* Fewer, clearer sounds. One action used to set off a chain (button click, select, send, depart,
 * arrive, fight, capture), so requests are gathered over a frame and only the most important
 * one plays; a sound also stays quiet if something at least as important just played. */
static const struct {
    int prio;  /* higher wins when several want to play in the same moment */
    float gap; /* seconds before the same sound may play again */
} rule[SFX_N] = {
    [SFX_CLICK] = {0, 0.08f},  [SFX_SELECT] = {1, 0.10f},  [SFX_SEND] = {2, 0.15f},  [SFX_DEPART] = {2, 0.30f},
    [SFX_ARRIVE] = {2, 0.30f}, [SFX_MSG] = {3, 0.40f},     [SFX_CARD] = {3, 0.30f},  [SFX_ERROR] = {3, 0.20f},
    [SFX_SPAWN] = {1, 0.30f},  [SFX_PICKUP] = {3, 0.30f},  [SFX_COUNT] = {4, 0.50f}, [SFX_LINE] = {5, 0.40f},
    [SFX_FIGHT] = {6, 0.35f},  [SFX_CAPTURE] = {7, 0.35f}, [SFX_ALERT] = {8, 0.60f}, [SFX_GO] = {9, 0.50f},
    [SFX_ENDGAME] = {9, 1.0f}, [SFX_WIN] = {9, 1.0f},
};
static int pending = -1, last_id = -1;
static double last_any = -10;

void sfx_play(int id)
{
    if (!ready || g.muted || id < 0 || id >= SFX_N)
        return;
    if (pending < 0 || rule[id].prio > rule[pending].prio)
        pending = id;
}

/* once a frame, after everything that might ask for a sound */
void sfx_flush(void)
{
    int id = pending;
    pending = -1;
    if (!ready || g.muted || id < 0)
        return;
    if (g.now - last_play[id] < rule[id].gap)
        return;
    if (last_id >= 0 && g.now - last_any < 0.15 && rule[id].prio <= rule[last_id].prio)
        return; /* something as important is still sounding */
    last_play[id] = last_any = g.now;
    last_id = id;
    PlaySound(snd[id]);
}

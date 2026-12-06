/* gui_sfx.c - sound effects, synthesized at start-up
 *
 * No audio files: each effect is a few oscillator notes (sine, triangle, square, filtered
 * noise) with an attack/decay envelope, mixed into a buffer and handed to raylib as a Wave.
 * Without an audio device the window simply stays silent.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"

#define SR 44100
enum { SINE, TRI, SQUARE, NOISE };

typedef struct {
    float *s;
    int n;
} Buf;

static Sound snd[SFX_N];
static bool ready;
static double last_play[SFX_N];

static void note(Buf *b, float t0, float dur, float f0, float f1, int wave, float vol, float atk, float decay)
{
    int start = (int)(t0 * SR), len = (int)(dur * SR);
    float phase = 0, lp = 0;
    for (int i = 0; i < len && start + i < b->n; i++) {
        float t = (float)i / SR;
        float f = f0 + (f1 - f0) * (t / dur);
        phase += 6.2831853f * f / SR;
        float x;
        switch (wave) {
        case TRI: x = 2.0f / 3.1415926f * asinf(sinf(phase)); break;
        case SQUARE: x = sinf(phase) >= 0 ? 0.6f : -0.6f; break;
        case NOISE:
            lp += (f / 8000.0f) * (((float)rand() / (float)RAND_MAX) * 2 - 1 - lp); /* f sets the brightness */
            x = lp * 2.5f;
            break;
        default: x = sinf(phase);
        }
        float env = t < atk ? t / atk : expf(-(t - atk) / decay);
        float tail = (float)(len - i) / (SR * 0.01f); /* 10 ms fade-out: no clicks */
        if (tail < 1)
            env *= tail;
        b->s[start + i] += x * vol * env;
    }
}

static Sound make(float seconds, void (*fill)(Buf *))
{
    Buf b = {calloc((size_t)(seconds * SR) + 1, sizeof(float)), (int)(seconds * SR)};
    short *pcm = calloc((size_t)b.n + 1, sizeof(short));
    Sound s = {0};
    if (b.s && pcm) {
        fill(&b);
        for (int i = 0; i < b.n; i++)
            pcm[i] = (short)(tanhf(b.s[i]) * 30000.0f); /* soft clip */
        Wave w = {.frameCount = (unsigned int)b.n, .sampleRate = SR, .sampleSize = 16, .channels = 1, .data = pcm};
        s = LoadSoundFromWave(w);
    }
    free(b.s);
    free(pcm);
    return s;
}

static void f_click(Buf *b) { note(b, 0, 0.035f, 1800, 1200, SINE, 0.22f, 0.002f, 0.012f); }
static void f_select(Buf *b) { note(b, 0, 0.10f, 520, 780, TRI, 0.35f, 0.004f, 0.05f); }
static void f_send(Buf *b)
{
    note(b, 0, 0.14f, 380, 950, SQUARE, 0.12f, 0.004f, 0.06f);
    note(b, 0.05f, 0.12f, 950, 950, SINE, 0.20f, 0.004f, 0.05f);
}
static void f_depart(Buf *b)
{
    note(b, 0, 0.32f, 2500, 2500, NOISE, 0.30f, 0.08f, 0.10f);
    note(b, 0, 0.25f, 320, 200, SINE, 0.15f, 0.01f, 0.10f);
}
static void f_arrive(Buf *b)
{
    note(b, 0, 0.09f, 660, 660, TRI, 0.30f, 0.004f, 0.05f);
    note(b, 0.08f, 0.14f, 880, 880, TRI, 0.30f, 0.004f, 0.07f);
}
static void f_fight(Buf *b)
{
    note(b, 0, 0.40f, 6000, 6000, NOISE, 0.9f, 0.002f, 0.07f);
    note(b, 0, 0.35f, 140, 50, SQUARE, 0.35f, 0.002f, 0.10f);
    note(b, 0.09f, 0.30f, 4000, 4000, NOISE, 0.6f, 0.002f, 0.06f);
    note(b, 0.09f, 0.25f, 110, 45, SINE, 0.5f, 0.002f, 0.09f);
}
static void f_capture(Buf *b)
{
    float n[] = {523.3f, 659.3f, 784.0f, 1046.5f};
    for (int i = 0; i < 4; i++)
        note(b, 0.075f * (float)i, 0.22f, n[i], n[i], TRI, 0.28f, 0.004f, 0.09f);
}
static void f_spawn(Buf *b)
{
    note(b, 0, 0.12f, 1568, 1568, SINE, 0.13f, 0.003f, 0.05f);
    note(b, 0.06f, 0.16f, 2093, 2093, SINE, 0.11f, 0.003f, 0.06f);
}
static void f_pickup(Buf *b)
{
    note(b, 0, 0.12f, 880, 1320, TRI, 0.28f, 0.003f, 0.06f);
    note(b, 0.08f, 0.18f, 1760, 1760, SINE, 0.20f, 0.003f, 0.08f);
}
static void f_alert(Buf *b)
{
    for (int i = 0; i < 4; i++)
        note(b, 0.11f * (float)i, 0.10f, i % 2 ? 660 : 880, i % 2 ? 660 : 880, SQUARE, 0.13f, 0.004f, 0.06f);
}
static void f_line(Buf *b)
{
    note(b, 0, 0.12f, 740, 740, SINE, 0.25f, 0.004f, 0.08f);
    note(b, 0.13f, 0.16f, 988, 988, SINE, 0.25f, 0.004f, 0.09f);
}
static void f_msg(Buf *b)
{
    note(b, 0, 0.07f, 1046.5f, 1046.5f, SINE, 0.25f, 0.003f, 0.04f);
    note(b, 0.07f, 0.14f, 1318.5f, 1318.5f, SINE, 0.25f, 0.003f, 0.07f);
}
static void f_card(Buf *b)
{
    note(b, 0, 0.25f, 500, 1500, TRI, 0.20f, 0.01f, 0.12f);
    note(b, 0.10f, 0.25f, 2400, 2400, SINE, 0.08f, 0.01f, 0.08f);
}
static void f_endgame(Buf *b)
{
    float n[] = {196.0f, 246.9f, 293.7f, 392.0f};
    for (int i = 0; i < 4; i++)
        note(b, 0, 1.2f, n[i], n[i], SQUARE, 0.08f, 0.06f, 0.45f);
    note(b, 0, 0.6f, 1200, 1200, NOISE, 0.25f, 0.2f, 0.2f);
}
static void f_count(Buf *b) { note(b, 0, 0.08f, 880, 880, SINE, 0.30f, 0.002f, 0.03f); }
static void f_go(Buf *b)
{
    note(b, 0, 0.35f, 1046.5f, 1046.5f, TRI, 0.30f, 0.004f, 0.15f);
    note(b, 0, 0.35f, 1318.5f, 1318.5f, TRI, 0.20f, 0.004f, 0.15f);
}
static void f_win(Buf *b)
{
    float n[] = {523.3f, 659.3f, 784.0f, 1046.5f, 1318.5f};
    for (int i = 0; i < 5; i++)
        note(b, 0.11f * (float)i, 0.3f, n[i], n[i], TRI, 0.25f, 0.004f, 0.12f);
    note(b, 0.6f, 0.9f, 523.3f, 523.3f, SINE, 0.18f, 0.01f, 0.35f);
    note(b, 0.6f, 0.9f, 784.0f, 784.0f, SINE, 0.15f, 0.01f, 0.35f);
    note(b, 0.6f, 0.9f, 1046.5f, 1046.5f, SINE, 0.15f, 0.01f, 0.35f);
}
static void f_error(Buf *b) { note(b, 0, 0.14f, 220, 170, SQUARE, 0.12f, 0.003f, 0.06f); }
static void f_standoff(Buf *b)
{
    note(b, 0, 0.09f, 330, 330, SQUARE, 0.12f, 0.003f, 0.05f);
    note(b, 0.1f, 0.12f, 311, 311, SQUARE, 0.12f, 0.003f, 0.06f);
}

void sfx_init(void)
{
    InitAudioDevice();
    if (!IsAudioDeviceReady())
        return;
    static const struct {
        float len;
        void (*fill)(Buf *);
    } def[SFX_N] = {
        [SFX_CLICK] = {0.04f, f_click},     [SFX_SELECT] = {0.11f, f_select}, [SFX_SEND] = {0.2f, f_send},
        [SFX_DEPART] = {0.33f, f_depart},   [SFX_ARRIVE] = {0.23f, f_arrive}, [SFX_FIGHT] = {0.5f, f_fight},
        [SFX_CAPTURE] = {0.48f, f_capture}, [SFX_SPAWN] = {0.23f, f_spawn},   [SFX_PICKUP] = {0.27f, f_pickup},
        [SFX_ALERT] = {0.45f, f_alert},     [SFX_LINE] = {0.3f, f_line},      [SFX_MSG] = {0.22f, f_msg},
        [SFX_CARD] = {0.36f, f_card},       [SFX_ENDGAME] = {1.25f, f_endgame}, [SFX_COUNT] = {0.09f, f_count},
        [SFX_GO] = {0.36f, f_go},           [SFX_WIN] = {1.55f, f_win},       [SFX_ERROR] = {0.15f, f_error},
        [SFX_STANDOFF] = {0.23f, f_standoff},
    };
    for (int i = 0; i < SFX_N; i++)
        snd[i] = make(def[i].len, def[i].fill);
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

void sfx_play(int id)
{
    if (!ready || g.muted || id < 0 || id >= SFX_N)
        return;
    if (g.now - last_play[id] < 0.06) /* a burst of the same event: once is enough */
        return;
    last_play[id] = g.now;
    PlaySound(snd[id]);
}

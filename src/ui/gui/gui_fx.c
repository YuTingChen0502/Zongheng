/* gui_fx.c - effects from the event ring (UiSnapshot.ev)
 *
 * Each frame the new events since the last frame become particles, rings, floating text,
 * toasts and sounds. The fog rules of the log apply: an event in a region we cannot see
 * shows nothing, except what is public anyway (ownership changes, objects appearing,
 * the endgame, who is on a line with whom, that someone used a card; R6.2).
 * Positions are kept in board units (1 = one region) so a resize does not scatter them.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

typedef struct { Vector2 p, v; float life, max, size; Color c; } Particle;
typedef struct { Vector2 p; float life, max, rise; char s[64]; Color c; float size; } Floater;
typedef struct { Vector2 p; float life, max, r0, r1, thick; Color c; } RingFx;
typedef struct { char s[160]; Color c; float life; } Toast;

#define NPART 900
#define NFLOAT 48
#define NRING 64
#define NTOAST 5

static Particle part[NPART];
static Floater flt[NFLOAT];
static RingFx ring[NRING];
static Toast toast[NTOAST];
static float pulse_t[MAX_R];
static Color pulse_c[MAX_R];
static float shake_t, shake_mag;
static char banner[64];
static float banner_t;
static Color banner_c;
static uint32_t seen_seq, seen_epoch;
static bool primed;
static char last_log[UI_LOG_LEN];
static int npart_next;

static float frand(void) { return (float)GetRandomValue(0, 10000) / 10000.0f; }

void fx_reset(void)
{
    memset(part, 0, sizeof part);
    memset(flt, 0, sizeof flt);
    memset(ring, 0, sizeof ring);
    memset(toast, 0, sizeof toast);
    memset(pulse_t, 0, sizeof pulse_t);
    shake_t = banner_t = 0;
    primed = false;
}

/* board units: region r's centre */
static Vector2 at(int r)
{
    int w = g.s.map.w > 0 ? g.s.map.w : 1;
    return (Vector2){(float)(r % w) + 0.5f, (float)(r / w) + 0.5f};
}

static Vector2 to_screen(Vector2 p)
{
    return (Vector2){g.map.x + g.shake.x + p.x * g.cell, g.map.y + g.shake.y + p.y * g.cell};
}

static void burst(int r, int n, Color a, Color b, float speed, float life)
{
    Vector2 c = at(r);
    for (int i = 0; i < n; i++) {
        Particle *p = &part[npart_next++ % NPART];
        float ang = frand() * 6.2832f, sp = speed * (0.3f + frand());
        p->p = c;
        p->v = (Vector2){cosf(ang) * sp, sinf(ang) * sp};
        p->max = p->life = life * (0.5f + frand() * 0.7f);
        p->size = 0.025f + frand() * 0.045f;
        p->c = ColorLerp(a, b, frand());
    }
}

static void sparkle(int r, Color c, int n)
{
    Vector2 ce = at(r);
    for (int i = 0; i < n; i++) {
        Particle *p = &part[npart_next++ % NPART];
        p->p = (Vector2){ce.x + (frand() - 0.5f) * 0.8f, ce.y + (frand() - 0.5f) * 0.8f};
        p->v = (Vector2){(frand() - 0.5f) * 0.2f, -0.2f - frand() * 0.4f};
        p->max = p->life = 0.6f + frand() * 0.8f;
        p->size = 0.015f + frand() * 0.03f;
        p->c = c;
    }
}

static void ring_at(int r, Color c, float r0, float r1, float life, float thick)
{
    for (int i = 0; i < NRING; i++)
        if (ring[i].life <= 0) {
            ring[i] = (RingFx){at(r), life, life, r0, r1, thick, c};
            return;
        }
}

static void floater(int r, const char *s, Color c, float size)
{
    int best = 0;
    for (int i = 0; i < NFLOAT; i++)
        if (flt[i].life <= 0) {
            best = i;
            break;
        } else if (flt[i].life < flt[best].life) {
            best = i;
        }
    Floater *f = &flt[best];
    f->p = at(r);
    f->p.y -= 0.1f;
    f->max = f->life = 1.6f;
    f->rise = 0.45f;
    snprintf(f->s, sizeof f->s, "%s", s);
    f->c = c;
    f->size = size;
}

void fx_toast(const char *msg, Color c)
{
    memmove(&toast[1], &toast[0], sizeof toast[0] * (NTOAST - 1));
    snprintf(toast[0].s, sizeof toast[0].s, "%s", msg);
    toast[0].c = c;
    toast[0].life = 4.0f;
}

void fx_pulse(int region, Color c)
{
    if (region >= 0 && region < MAX_R) {
        pulse_t[region] = 1.0f;
        pulse_c[region] = c;
    }
}

float fx_cell_pulse(int region, Color *c)
{
    if (region < 0 || region >= MAX_R || pulse_t[region] <= 0)
        return 0;
    *c = pulse_c[region];
    return pulse_t[region];
}

static void shake(float mag, float t)
{
    if (mag > shake_mag || shake_t <= 0)
        shake_mag = mag;
    if (t > shake_t)
        shake_t = t;
}

static void show_banner(const char *s, Color c)
{
    snprintf(banner, sizeof banner, "%s", s);
    banner_c = c;
    banner_t = 3.2f;
}

/* ---------- events ---------- */

static void event(const Event *e)
{
    int me = g.s.me;
    int r = e->region;
    bool reg = r >= 0 && r < g.s.map.n;
    bool vis = reg && (region_visible(r) || g.s.no_fog);
    bool mine = e->a == me;
    char b[160], rn[8];
    gui_region_name(r, rn);
    Color pa = player_color(e->a);
    switch (e->type) {
    case EV_FIGHT:
        if (!vis)
            break;
        burst(r, 70, C_RED, C_GOLD, 1.6f, 0.9f);
        burst(r, 25, WHITE, C_GOLD, 2.6f, 0.4f);
        ring_at(r, C_RED, 0.1f, 0.9f, 0.6f, 0.06f);
        fx_pulse(r, C_RED);
        shake(FS(7), 0.35f);
        if (e->a >= 0) {
            snprintf(b, sizeof b, "%c 勝 +%d.%02d", pletter(e->a), e->value / CENTI, e->value % CENTI);
            floater(r, b, pa, 0.2f);
        } else {
            floater(r, "同歸於盡", C_RED, 0.2f);
        }
        sfx_play(SFX_FIGHT);
        break;
    case EV_STANDOFF:
        if (!vis)
            break;
        ring_at(r, C_RED, 0.55f, 0.35f, 0.8f, 0.04f);
        floater(r, "對峙！", C_RED, 0.18f);
        sfx_play(SFX_STANDOFF);
        break;
    case EV_CAPTURE: /* ownership is public (R6.2) */
        if (!reg)
            break;
        ring_at(r, pa, 0.2f, 1.1f, 0.9f, 0.08f);
        ring_at(r, WHITE, 0.1f, 0.7f, 0.5f, 0.03f);
        sparkle(r, pa, 30);
        fx_pulse(r, pa);
        snprintf(b, sizeof b, "%c 佔領", pletter(e->a));
        floater(r, b, pa, 0.2f);
        if (mine) {
            sfx_play(SFX_CAPTURE);
            snprintf(b, sizeof b, "你佔領了 %s", rn);
            fx_toast(b, C_GREEN);
        } else if (reg && g.s.world.region[r].owner == e->a && g.s.map.hq_of[r] == me) {
            snprintf(b, sizeof b, "%c 佔領了你的總部 %s！", pletter(e->a), rn);
            fx_toast(b, C_RED);
            sfx_play(SFX_ALERT);
        } else {
            sfx_play(SFX_ARRIVE);
        }
        break;
    case EV_OBJECT_SPAWN: /* objects are public */
        if (!reg)
            break;
        sparkle(r, C_GOLD, 40);
        ring_at(r, C_GOLD, 0.05f, 0.6f, 0.8f, 0.03f);
        sfx_play(SFX_SPAWN);
        break;
    case EV_OBJECT_TAKEN:
        if (!reg)
            break;
        sparkle(r, C_GOLD, 25);
        if (vis || mine) {
            floater(r, e->value == OBJ_RECRUIT ? "+人手" : "+檔案", C_GOLD, 0.18f);
            if (mine)
                sfx_play(SFX_PICKUP);
        }
        break;
    case EV_REFILL:
        if (mine && reg)
            floater(r, "+1", C_GREEN, 0.16f);
        break;
    case EV_ARRIVE:
        if (!(vis || mine))
            break;
        ring_at(r, pa, 0.1f, 0.55f, 0.45f, 0.04f);
        if (mine)
            sfx_play(SFX_ARRIVE);
        break;
    case EV_DEPART:
        if (!(vis || mine))
            break;
        burst(r, 12, pa, WHITE, 0.6f, 0.5f);
        if (mine)
            sfx_play(SFX_DEPART);
        break;
    case EV_ENDGAME:
        snprintf(b, sizeof b, "收網開始 得分 ×%d", g.s.params.endgame_mult);
        show_banner(b, C_RED);
        sfx_play(SFX_ENDGAME);
        break;
    case EV_ALERT: /* someone is timing our territory; who stays hidden (R6.3) */
        if (e->a != me || !reg)
            break;
        snprintf(b, sizeof b, "警報：有人在 %s 計時你的地盤！", rn);
        fx_toast(b, C_GOLD);
        fx_pulse(r, C_GOLD);
        sfx_play(SFX_ALERT);
        break;
    case EV_JOIN:
        if (vis)
            floater(r, e->value ? "聯手" : "被拒", e->value ? C_GREEN : C_RED, 0.17f);
        if (mine || e->b == me) {
            if (mine)
                snprintf(b, sizeof b, e->value ? "你加入了 %c 的聯手（%s）" : "%c 沒讓你加入（%s）", pletter(e->b), rn);
            else
                snprintf(b, sizeof b, e->value ? "%c 加入了你的聯手（%s）" : "拒絕了 %c 加入（%s）", pletter(e->a), rn);
            fx_toast(b, e->value ? C_GREEN : C_GOLD);
            sfx_play(e->value ? SFX_LINE : SFX_ERROR);
        }
        break;
    case EV_DEFECT:
        if (vis) {
            floater(r, "倒戈！", C_RED, 0.2f);
            shake(FS(4), 0.2f);
            fx_pulse(r, C_RED);
        }
        if (e->b == me) {
            snprintf(b, sizeof b, "%c 倒戈了！（%s）", pletter(e->a), rn);
            fx_toast(b, C_RED);
            sfx_play(SFX_ALERT);
        }
        break;
    case EV_LINE_OPEN: /* who talks to whom is public (R6.4) */
        if (mine || e->b == me) {
            snprintf(b, sizeof b, "密線接通：與 %c %s", pletter(mine ? e->b : e->a), g.s.name[mine ? e->b : e->a]);
            fx_toast(b, C_MAGENTA);
            sfx_play(SFX_LINE);
        } else {
            snprintf(b, sizeof b, "%c 和 %c 開了密線", pletter(e->a), pletter(e->b));
            fx_toast(b, Fade(C_MAGENTA, 0.7f));
        }
        break;
    case EV_LINE_CLOSE:
        if (mine || e->b == me) {
            snprintf(b, sizeof b, "密線掛斷（%c）", pletter(mine ? e->b : e->a));
            fx_toast(b, C_DIM);
        }
        break;
    case EV_LINE_BUSY:
        if (mine) {
            fx_toast("對方正在講別的密線", C_GOLD);
            sfx_play(SFX_ERROR);
        }
        break;
    case EV_CARD_USED: /* public: someone used a card, never which kind or on what */
        if (!mine) {
            snprintf(b, sizeof b, "%c 使用了一張情報卡", pletter(e->a));
            fx_toast(b, C_GOLD);
        }
        sfx_play(SFX_CARD);
        break;
    case EV_REVEAL_FAIL:
        if (mine) {
            snprintf(b, sizeof b, "揭曉失敗，人馬退回 %s", rn);
            fx_toast(b, C_RED);
        }
        break;
    default: break;
    }
}

/* a new line from the other end of our secret line (or a tapped one) */
static void new_log_lines(void)
{
    if (g.s.replay || g.s.nlog == 0) {
        last_log[0] = '\0';
        return;
    }
    int start = 0;
    for (int i = g.s.nlog - 1; i >= 0; i--)
        if (last_log[0] && strcmp(g.s.log[i], last_log) == 0) {
            start = i + 1;
            break;
        }
    for (int i = start; i < g.s.nlog; i++)
        if (g.s.tone[i] == TONE_LINE && strstr(g.s.log[i], "你 →") == NULL)
            sfx_play(SFX_MSG);
    snprintf(last_log, sizeof last_log, "%s", g.s.log[g.s.nlog - 1]);
}

void fx_events(void)
{
    if (!primed || g.s.ev_epoch != seen_epoch) {
        if (primed)
            fx_reset();
        seen_seq = g.s.ev_seq;
        seen_epoch = g.s.ev_epoch;
        primed = true;
        if (g.s.nlog > 0)
            snprintf(last_log, sizeof last_log, "%s", g.s.log[g.s.nlog - 1]);
        return;
    }
    uint32_t from = seen_seq;
    if (g.s.ev_seq - from > UI_EV_RING)
        from = g.s.ev_seq - UI_EV_RING;
    for (uint32_t q = from; q != g.s.ev_seq; q++)
        event(&g.s.ev[q % UI_EV_RING].e);
    seen_seq = g.s.ev_seq;
    new_log_lines();
}

void fx_update(float dt)
{
    for (int i = 0; i < NPART; i++) {
        Particle *p = &part[i];
        if (p->life <= 0)
            continue;
        p->life -= dt;
        p->p.x += p->v.x * dt;
        p->p.y += p->v.y * dt;
        p->v.x *= 1 - 2.5f * dt;
        p->v.y = p->v.y * (1 - 2.5f * dt) + 0.4f * dt;
    }
    for (int i = 0; i < NFLOAT; i++)
        flt[i].life -= dt;
    for (int i = 0; i < NRING; i++)
        ring[i].life -= dt;
    for (int i = 0; i < NTOAST; i++)
        toast[i].life -= dt;
    for (int r = 0; r < MAX_R; r++)
        if (pulse_t[r] > 0)
            pulse_t[r] -= dt * 1.2f;
    banner_t -= dt;
    if (shake_t > 0) {
        shake_t -= dt;
        float m = shake_mag * (shake_t > 0 ? shake_t / 0.35f : 0);
        g.shake = (Vector2){(frand() - 0.5f) * 2 * m, (frand() - 0.5f) * 2 * m};
    } else {
        g.shake = (Vector2){0, 0};
    }
}

void fx_draw_board(void)
{
    BeginScissorMode((int)(g.map.x - g.cell * 0.5f), (int)(g.map.y - g.cell * 0.5f), (int)(g.map.width + g.cell),
                     (int)(g.map.height + g.cell));
    for (int i = 0; i < NRING; i++) {
        RingFx *r = &ring[i];
        if (r->life <= 0)
            continue;
        float t = 1 - r->life / r->max;
        float rad = (r->r0 + (r->r1 - r->r0) * (1 - (1 - t) * (1 - t))) * g.cell;
        float th = fmaxf(1, r->thick * g.cell * (1 - t * 0.5f));
        DrawRing(to_screen(r->p), fmaxf(0, rad - th), rad, 0, 360, 48, Fade(r->c, 1 - t));
    }
    BeginBlendMode(BLEND_ADDITIVE);
    for (int i = 0; i < NPART; i++) {
        Particle *p = &part[i];
        if (p->life <= 0)
            continue;
        float a = p->life / p->max;
        DrawCircleV(to_screen(p->p), fmaxf(1, p->size * g.cell * (0.4f + a * 0.6f)), Fade(p->c, a));
    }
    EndBlendMode();
    EndScissorMode();
    for (int i = 0; i < NFLOAT; i++) {
        Floater *f = &flt[i];
        if (f->life <= 0)
            continue;
        float t = 1 - f->life / f->max;
        float a = t < 0.15f ? t / 0.15f : f->life < 0.4f ? f->life / 0.4f : 1;
        Vector2 p = to_screen((Vector2){f->p.x, f->p.y - f->rise * (1 - (1 - t) * (1 - t))});
        float size = f->size * g.cell * (t < 0.1f ? 0.7f + 3 * t : 1);
        Vector2 m = text_size(f->s, size);
        text(f->s, p.x - m.x / 2 + FS(1.5f), p.y - m.y / 2 + FS(1.5f), size, Fade(BLACK, a * 0.7f));
        text(f->s, p.x - m.x / 2, p.y - m.y / 2, size, Fade(f->c, a));
    }
}

void fx_draw_overlay(void)
{
    /* toasts: stacked under the header, centred over the board */
    float y = g.map.y + FS(8);
    for (int i = 0; i < NTOAST; i++) {
        Toast *t = &toast[i];
        if (t->life <= 0)
            continue;
        float a = fminf(1, t->life / 0.5f);
        float slide = t->life > 3.7f ? (t->life - 3.7f) / 0.3f : 0;
        Vector2 m = text_size(t->s, FS(15));
        Rectangle r = {g.map.x + g.map.width / 2 - m.x / 2 - FS(16), y - slide * FS(20), m.x + FS(32), FS(30)};
        DrawRectangleRounded(r, 0.5f, 8, Fade((Color){10, 13, 20, 255}, 0.86f * a));
        DrawRectangleRoundedLinesEx(r, 0.5f, 8, 1, Fade(t->c, a));
        text_center(t->s, r, FS(15), Fade(t->c, a));
        y += FS(36);
    }
    if (banner_t > 0) {
        float t = banner_t;
        float a = fminf(1, fminf(t / 0.5f, (3.2f - t) / 0.3f));
        float W = (float)GetScreenWidth();
        float cy = g.map.y + g.map.height * 0.42f;
        DrawRectangleGradientH(0, (int)(cy - FS(44)), (int)(W / 2), (int)FS(88), Fade(banner_c, 0), Fade(banner_c, 0.75f * a));
        DrawRectangleGradientH((int)(W / 2), (int)(cy - FS(44)), (int)(W / 2), (int)FS(88), Fade(banner_c, 0.75f * a),
                               Fade(banner_c, 0));
        float size = FS(44) * (1 + 0.1f * fmaxf(0, (t - 2.9f) / 0.3f));
        Vector2 m = text_size(banner, size);
        text(banner, W / 2 - m.x / 2 + FS(2), cy - m.y / 2 + FS(2), size, Fade(BLACK, 0.6f * a));
        text(banner, W / 2 - m.x / 2, cy - m.y / 2, size, Fade(WHITE, a));
    }
}

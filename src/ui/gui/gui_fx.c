/* gui_fx.c - effects from the event ring (UiSnapshot.ev)
 *
 * Each frame the new events since the last frame become particles, rings, floating text,
 * toasts and sounds. The fog rules of the log apply: an event in a region we cannot see
 * shows nothing, except what is public anyway (ownership changes, objects appearing,
 * the endgame, who is on a line with whom, that someone used a card; R6.2).
 * Board effects are anchored to their region id and projected via cell_center()/cell_hud_top()
 * every frame so resizing or rotating/zooming the 3D sand-table camera keeps them aligned.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

typedef struct {
    int region;
    Vector2 off, v; /* board-relative offset and velocity (in cell units) */
    float life, max, size, grav, drag;
    Color c;
} Particle;

typedef struct {
    int region;
    Vector2 off;
    float life, max, rise;
    char s[64];
    Color c, border;
    float size;
    bool hud_top, pill;
} Floater;

typedef struct {
    int region;
    float life, max, r0, r1, thick;
    Color c;
} RingFx;

typedef struct {
    char s[176], base[160];
    int times;
    Color c;
    float life;
} Toast;

#define NPART  1200
#define NFLOAT 64
#define NRING  96
#define NTOAST 5

static Particle part[NPART];
static Floater flt[NFLOAT];
static RingFx ring[NRING];
static Toast toast[NTOAST];
static float pulse_t[MAX_R];
static Color pulse_c[MAX_R];
static float spawn_t[MAX_R];
static Color spawn_c[MAX_R];
static bool spawn_mine[MAX_R];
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
    memset(spawn_t, 0, sizeof spawn_t);
    memset(spawn_mine, 0, sizeof spawn_mine);
    shake_t = banner_t = 0;
    primed = false;
}

static Vector2 region_screen(int r, Vector2 off, bool hud_top)
{
    Vector2 base = hud_top ? cell_hud_top(r) : cell_center(r);
    float unit = g.cell > 1.0f ? g.cell : FS(80);
    return (Vector2){base.x + off.x * unit, base.y + off.y * unit};
}

static void burst(int r, int n, Color a, Color b, float speed, float life)
{
    for (int i = 0; i < n; i++) {
        Particle *p = &part[npart_next++ % NPART];
        float ang = frand() * 6.2832f, sp = speed * (0.3f + frand());
        p->region = r;
        p->off = (Vector2){0, 0};
        p->v = (Vector2){cosf(ang) * sp, sinf(ang) * sp};
        p->max = p->life = life * (0.5f + frand() * 0.7f);
        p->size = 0.025f + frand() * 0.045f;
        p->grav = 0.4f;
        p->drag = 2.5f;
        p->c = ColorLerp(a, b, frand());
    }
}

static void sparkle(int r, Color c, int n)
{
    for (int i = 0; i < n; i++) {
        Particle *p = &part[npart_next++ % NPART];
        p->region = r;
        p->off = (Vector2){(frand() - 0.5f) * 0.65f, (frand() - 0.5f) * 0.55f};
        p->v = (Vector2){(frand() - 0.5f) * 0.22f, -0.25f - frand() * 0.45f};
        p->max = p->life = 0.6f + frand() * 0.8f;
        p->size = 0.018f + frand() * 0.032f;
        p->grav = 0.15f;
        p->drag = 1.8f;
        p->c = c;
    }
}

static void ring_at(int r, Color c, float r0, float r1, float life, float thick)
{
    int best = -1;
    for (int i = 0; i < NRING; i++)
        if (ring[i].life <= 0) {
            best = i;
            break;
        }
    if (best < 0) {
        best = 0;
        for (int i = 1; i < NRING; i++)
            if (ring[i].life < ring[best].life)
                best = i;
    }
    ring[best] = (RingFx){r, life, life, r0, r1, thick, c};
}

static void floater_ex(int r, const char *s, Color c, float size, bool hud_top, bool pill, Color border)
{
    int best = 0;
    for (int i = 0; i < NFLOAT; i++)
        if (flt[i].life <= 0) {
            best = i;
            break;
        } else if (flt[i].life < flt[best].life) {
            best = i;
        }
    /* a second text on the same castle while the first is still rising goes above it, not on top of it */
    int stack = 0;
    for (int i = 0; i < NFLOAT; i++)
        if (i != best && flt[i].life > flt[i].max * 0.35f && flt[i].region == r)
            stack++;
    Floater *f = &flt[best];
    f->region = r;
    f->off = (Vector2){0.0f, (hud_top ? -0.22f : -0.15f) - 0.24f * (float)stack};
    f->max = f->life = pill ? 1.45f : 1.6f;
    f->rise = pill ? 0.52f : 0.45f;
    snprintf(f->s, sizeof f->s, "%s", s);
    f->c = c;
    f->border = border;
    f->size = size;
    f->hud_top = hud_top;
    f->pill = pill;
}

static void floater(int r, const char *s, Color c, float size) { floater_ex(r, s, c, size, true, false, c); }

void fx_toast(const char *msg, Color c)
{
    /* the same message again while it is still up: count it instead of stacking a copy */
    for (int i = 0; i < NTOAST; i++) {
        if (toast[i].life > 0 && strcmp(toast[i].base, msg) == 0) {
            toast[i].times++;
            snprintf(toast[i].s, sizeof toast[i].s, "%s ×%d", msg, toast[i].times);
            toast[i].life = 4.0f;
            return;
        }
    }
    memmove(&toast[1], &toast[0], sizeof toast[0] * (NTOAST - 1));
    snprintf(toast[0].s, sizeof toast[0].s, "%s", msg);
    snprintf(toast[0].base, sizeof toast[0].base, "%s", msg);
    toast[0].times = 1;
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

float fx_spawn_fx(int region, Color *c, bool *mine)
{
    if (region < 0 || region >= MAX_R || spawn_t[region] <= 0)
        return 0;
    if (c)
        *c = spawn_c[region];
    if (mine)
        *mine = spawn_mine[region];
    return spawn_t[region];
}

static void shake(float mag, float t)
{
    if (!cfg.shake) /* 設定 → 畫面 → 畫面晃動 */
        return;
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

/* regions where we had units or the castle before this batch of events: a fight there is ours */
static bool ours[MAX_R];

static void mark_ours(void)
{
    int me = g.s.me;
    for (int r = 0; r < g.s.map.n && r < MAX_R; r++)
        ours[r] = me >= 0 && (g.s.world.region[r].owner == me || g.s.world.region[r].units[me] > 0);
}

static void event(const Event *e)
{
    int me = g.s.me;
    int r = e->region;
    bool reg = r >= 0 && r < g.s.map.n;
    bool vis = reg && (region_visible(r) || g.s.no_fog);
    bool mine = e->a == me;
    char b[160], rn[REGION_NAME_LEN];
    gui_region_name(r, rn);
    Color pa = player_color(e->a);
    switch (e->type) {
    case EV_FIGHT:
        if (!vis)
            break;
        burst(r, 70, C_RED, C_GOLD, 1.6f, 0.9f);
        burst(r, 25, theme_is_gufeng() ? C_TEXT : WHITE, C_GOLD, 2.6f, 0.4f);
        ring_at(r, C_RED, 0.1f, 0.9f, 0.6f, 0.06f);
        fx_pulse(r, C_RED);
        shake(FS(7), 0.35f);
        if (e->a >= 0) {
            if (e->value > 0)
                snprintf(b, sizeof b, "%s 勝 +%d.%02d", pname(e->a), e->value / CENTI, e->value % CENTI);
            else
                snprintf(b, sizeof b, "%s 勝", pname(e->a));
            floater(r, b, pa, 0.2f);
        } else {
            floater(r, "同歸於盡", C_RED, 0.2f);
        }
        if (mine || ours[r]) /* only fights we are in make a sound; the rest is on screen */
            sfx_play(SFX_FIGHT);
        break;
    case EV_CAPTURE: /* ownership is public (R6.2) */
        if (!reg)
            break;
        ring_at(r, pa, 0.2f, 1.1f, 0.9f, 0.08f);
        ring_at(r, theme_is_gufeng() ? C_GOLD : WHITE, 0.1f, 0.7f, 0.5f, 0.03f);
        sparkle(r, pa, 30);
        fx_pulse(r, pa);
        snprintf(b, sizeof b, "%s 佔領", pname(e->a));
        floater(r, b, pa, 0.2f);
        if (mine) {
            sfx_play(SFX_CAPTURE);
            snprintf(b, sizeof b, e->value ? "佔領 %s（獲得情報卡！）" : "你佔領了 %s", rn);
            fx_toast(b, C_GREEN);
        } else if (reg && g.s.world.region[r].owner == e->a && g.s.map.hq_of[r] == me) {
            snprintf(b, sizeof b, "%s 佔領了你的總部 %s！", pname(e->a), rn);
            fx_toast(b, C_RED);
            sfx_play(SFX_ALERT);
        } /* someone else's capture elsewhere: seen, not heard */
        break;
    case EV_ELIMINATED:
        snprintf(b, sizeof b, mine ? "你已全軍覆沒，轉為觀戰視角" : "%s 全軍覆沒，就此覆滅", pname(e->a));
        fx_toast(b, C_RED);
        if (mine)
            sfx_play(SFX_ALERT);
        break;
    case EV_REFILL:
        if (!reg || !(vis || mine))
            break;
        spawn_t[r] = 1.0f;
        spawn_c[r] = pa;
        spawn_mine[r] = mine;
        if (mine)
            floater(r, "+1", C_GREEN, 0.16f);
        break;
    case EV_ARRIVE:
        if (!(vis || mine))
            break;
        ring_at(r, pa, 0.1f, 0.55f, 0.45f, 0.04f);
        if (mine && reg) /* no sound of its own: the fight or capture that follows is the news */
            ours[r] = true;
        break;
    case EV_DEPART:
        if (!(vis || mine))
            break;
        burst(r, 12, pa, theme_is_gufeng() ? C_TEXT : WHITE, 0.6f, 0.5f);
        break; /* the order already sounded when it was given */
    case EV_ENDGAME:
        snprintf(b, sizeof b, "收網開始 得分 ×%d", g.s.params.endgame_mult);
        show_banner(b, C_RED);
        sfx_play(SFX_ENDGAME);
        break;
    case EV_JOIN:
        if (vis)
            floater(r, e->value ? "結盟" : "被拒", e->value ? C_GREEN : C_RED, 0.17f);
        if (mine || e->b == me) {
            if (mine)
                snprintf(b, sizeof b, e->value ? "你投入了 %s 的盟軍（%s）" : "%s 不許你結盟（%s）", pname(e->b), rn);
            else
                snprintf(b, sizeof b, e->value ? "%s 投入了你的盟軍（%s）" : "拒絕了 %s 結盟（%s）", pname(e->a), rn);
            fx_toast(b, e->value ? C_GREEN : C_GOLD);
            sfx_play(e->value ? SFX_LINE : SFX_ERROR);
        }
        break;
    case EV_ASK: /* R4.8: no popup; the seal on 結盟 shows it, a soft sound says so */
        if (e->value && e->b == me)
            sfx_play(SFX_MSG);
        break;
    case EV_DEFECT:
        if (vis) {
            floater(r, "倒戈！", C_RED, 0.2f);
            shake(FS(4), 0.2f);
            fx_pulse(r, C_RED);
        }
        if (e->b == me) {
            snprintf(b, sizeof b, "%s 倒戈了！（%s）", pname(e->a), rn);
            fx_toast(b, C_RED);
            sfx_play(SFX_ALERT);
        }
        break;
    case EV_HQ_BLOCKED: /* R2.10 */
        if (mine) {
            snprintf(b, sizeof b, "%s 的主城開局保護中，人馬退回", pname(e->b));
            fx_toast(b, C_CYAN);
        } else if (e->b == me) {
            snprintf(b, sizeof b, "主城保護擋下了 %s 的人馬", pname(e->a));
            fx_toast(b, C_CYAN);
        }
        break;
    case EV_LINE_OPEN: /* who talks to whom is public (R6.4) */
        if (mine || e->b == me) {
            snprintf(b, sizeof b, "密使已到：與 %s 互通密函", pname(mine ? e->b : e->a));
            fx_toast(b, C_MAGENTA);
            sfx_play(SFX_LINE);
        } /* other people's lines are in the log; a toast for each would bury the ones about us */
        break;
    case EV_LINE_CLOSE:
        if (mine || e->b == me) {
            snprintf(b, sizeof b, "密使召回（%s）", pname(mine ? e->b : e->a));
            fx_toast(b, C_DIM);
        }
        break;
    case EV_LINE_BUSY:
        if (mine) {
            fx_toast("對方正與別人密談", C_GOLD);
            sfx_play(SFX_ERROR);
        }
        break;
    case EV_CARD_USED: /* public: someone used a card, never which kind or on what; a log line only, */
        break;         /* and our own card already sounded when we played it */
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
    mark_ours();
    new_log_lines();
}

void fx_update(float dt)
{
    for (int i = 0; i < NPART; i++) {
        Particle *p = &part[i];
        if (p->life <= 0)
            continue;
        p->life -= dt;
        p->off.x += p->v.x * dt;
        p->off.y += p->v.y * dt;
        float damp = fmaxf(0.0f, 1.0f - p->drag * dt);
        p->v.x *= damp;
        p->v.y = p->v.y * damp + p->grav * dt;
    }
    for (int i = 0; i < NFLOAT; i++)
        flt[i].life -= dt;
    for (int i = 0; i < NRING; i++)
        ring[i].life -= dt;
    for (int i = 0; i < NTOAST; i++)
        toast[i].life -= dt;
    for (int r = 0; r < MAX_R; r++) {
        if (pulse_t[r] > 0) {
            pulse_t[r] -= dt * 1.2f;
            if (pulse_t[r] < 0)
                pulse_t[r] = 0;
        }
        if (spawn_t[r] > 0) {
            spawn_t[r] -= dt / 1.15f;
            if (spawn_t[r] < 0)
                spawn_t[r] = 0;
        }
    }
    banner_t -= dt;
    if (shake_t > 0) {
        shake_t -= dt;
        float m = shake_mag * (shake_t > 0 ? shake_t / 0.35f : 0);
        g.shake = (Vector2){(frand() - 0.5f) * 2 * m, (frand() - 0.5f) * 2 * m};
    } else {
        g.shake = (Vector2){0, 0};
    }
}

void fx_draw_board_under(void)
{
    for (int i = 0; i < NRING; i++) {
        RingFx *rf = &ring[i];
        if (rf->life <= 0 || rf->region < 0 || rf->region >= g.s.map.n || !cell_in_front(rf->region))
            continue;
        float t = 1.0f - rf->life / rf->max;
        float scale = fmaxf(cell_proj_rad(rf->region) * 2.0f, g.cell * 0.7f);
        float rad = (rf->r0 + (rf->r1 - rf->r0) * (1.0f - (1.0f - t) * (1.0f - t))) * scale;
        float th = fmaxf(1.5f, rf->thick * scale * (1.0f - t * 0.5f));
        DrawRing(cell_center(rf->region), fmaxf(0.0f, rad - th), rad, 0, 360, 48, Fade(rf->c, (1.0f - t) * 0.92f));
    }
    bool gf = theme_is_gufeng();
    if (!gf)
        BeginBlendMode(BLEND_ADDITIVE);
    for (int i = 0; i < NPART; i++) {
        Particle *p = &part[i];
        if (p->life <= 0 || p->region < 0 || p->region >= g.s.map.n || !cell_in_front(p->region))
            continue;
        float a = p->life / p->max;
        float rad = fmaxf(1.5f, p->size * g.cell * (0.4f + a * 0.6f));
        DrawCircleV(region_screen(p->region, p->off, false), rad, Fade(p->c, gf ? a * 0.85f : a));
    }
    if (!gf)
        EndBlendMode();
}

void fx_draw_board(void)
{
    Rectangle clip = rect_inset(g.map, FS(2.0f));
    BeginScissorMode((int)ceilf(clip.x), (int)ceilf(clip.y), (int)floorf(clip.width), (int)floorf(clip.height));
    bool gf = theme_is_gufeng();
    for (int i = 0; i < NFLOAT; i++) {
        Floater *f = &flt[i];
        if (f->life <= 0 || f->region < 0 || f->region >= g.s.map.n || !cell_in_front(f->region))
            continue;
        float t = 1.0f - f->life / f->max;
        float a = t < 0.12f ? t / 0.12f : f->life < 0.4f ? f->life / 0.4f : 1.0f;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        Vector2 p = region_screen(f->region, (Vector2){f->off.x, f->off.y - f->rise * ease}, f->hud_top);
        float size = fmaxf(FS(13), fminf(FS(22), f->size * g.cell));
        Vector2 m = text_size(f->s, size);
        if (f->pill) {
            float pop = t < 0.22f ? 1.0f + 0.24f * sinf((t / 0.22f) * 3.1415926f) : 1.0f;
            float pw = (m.x + FS(16)) * pop;
            float ph = (m.y + FS(8)) * pop;
            Rectangle box = {p.x - pw * 0.5f, p.y - ph * 0.5f, pw, ph};
            if (t < 0.35f) {
                float ga = (1.0f - t / 0.35f) * 0.55f * a;
                float ex = FS(4) + t * FS(14);
                Rectangle glow = {box.x - ex, box.y - ex * 0.7f, box.width + ex * 2.0f, box.height + ex * 1.4f};
                DrawRectangleRoundedLinesEx(glow, 0.5f, 8, FS(2.0f), Fade(f->border, ga));
            }
            DrawRectangleRounded(box, 0.5f, 8, Fade(C_INK, 0.90f * a));
            DrawRectangleRoundedLinesEx(box, 0.5f, 8, FS(1.6f), Fade(f->border, a));
        }
        if (!f->pill) {
            Color sh = gf ? Fade(C_BG2, a * 0.88f) : Fade(BLACK, a * 0.75f);
            text(f->s, p.x - m.x / 2 + FS(1.2f), p.y - m.y / 2 + FS(1.2f), size, sh);
        }
        text(f->s, p.x - m.x / 2, p.y - m.y / 2, size, Fade(f->c, a));
    }
    EndScissorMode();
}

void fx_draw_overlay(void)
{
    /* toasts: stacked in the board's top-left corner, clear of the castles in the middle */
    float y = g.map.y + FS(10);
    for (int i = 0; i < NTOAST; i++) {
        Toast *t = &toast[i];
        if (t->life <= 0)
            continue;
        float a = fminf(1, t->life / 0.5f);
        float slide = t->life > 3.7f ? (t->life - 3.7f) / 0.3f : 0;
        Vector2 m = text_size(t->s, FS(15));
        Rectangle r = {g.map.x + g.map.width / 2 - m.x / 2 - FS(16), y - slide * FS(20), m.x + FS(32), FS(30)};
        float tr = theme_is_gufeng() ? 0.16f : 0.5f;
        DrawRectangleRounded(r, tr, 8, Fade(C_INK, 0.94f * a));
        DrawRectangleRoundedLinesEx(r, tr, 8, theme_is_gufeng() ? FS(1.4f) : 1.0f, Fade(t->c, a));
        text_center(t->s, r, FS(15), Fade(t->c, a));
        y += FS(36);
    }
    if (banner_t > 0) {
        float t = banner_t;
        float a = fminf(1, fminf(t / 0.5f, (3.2f - t) / 0.3f));
        float W = (float)GetScreenWidth();
        float cy = g.map.y + g.map.height * 0.42f;
        DrawRectangleGradientH(0, (int)(cy - FS(44)), (int)(W / 2), (int)FS(88), Fade(banner_c, 0),
                               Fade(banner_c, 0.75f * a));
        DrawRectangleGradientH((int)(W / 2), (int)(cy - FS(44)), (int)(W / 2), (int)FS(88), Fade(banner_c, 0.75f * a),
                               Fade(banner_c, 0));
        float size = FS(44) * (1 + 0.1f * fmaxf(0, (t - 2.9f) / 0.3f));
        Vector2 m = text_size(banner, size);
        text(banner, W / 2 - m.x / 2 + FS(2), cy - m.y / 2 + FS(2), size, Fade(BLACK, 0.6f * a));
        text(banner, W / 2 - m.x / 2, cy - m.y / 2, size, Fade(WHITE, a));
    }
}

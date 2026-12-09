/* gui_map.c - the board
 *
 * Each region is a rounded tile: type badge (總 / 地), owner tint, objects (人 / 檔),
 * capture timer, units grouped by side ("A3+B2" as joined chips), standoff warning, fog.
 * Marches are tokens sliding along the edge they travel; a march whose destination is
 * still secret waits at the edge of its start region with a "?" and its arrival countdown.
 * Like ui_curses.c, fogged regions show only public things: owner, objects and the units
 * of spotlit leaders (被盯上, R6.2).
 */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

Rectangle cell_rect(int r)
{
    int w = g.s.map.w > 0 ? g.s.map.w : 1;
    return (Rectangle){g.map.x + g.shake.x + (float)(r % w) * g.cell, g.map.y + g.shake.y + (float)(r / w) * g.cell,
                       g.cell, g.cell};
}

Vector2 cell_center(int r)
{
    Rectangle c = cell_rect(r);
    return (Vector2){c.x + c.width / 2, c.y + c.height / 2};
}

int cell_at(Vector2 p)
{
    if (!CheckCollisionPointRec(p, g.map) || g.s.map.w <= 0)
        return -1;
    int cx = (int)((p.x - g.map.x) / g.cell), cy = (int)((p.y - g.map.y) / g.cell);
    if (cx < 0 || cy < 0 || cx >= g.s.map.w || cy >= g.s.map.h)
        return -1;
    return cy * g.s.map.w + cx;
}

bool region_visible(int r) { return r >= 0 && r < g.s.map.n && g.v.visible[r]; }

/* cheap per-cell hash, for fog texture */
static uint32_t hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    x ^= x >> 16;
    return x;
}

static void badge(Vector2 c, float rad, const char *label, Color fill, Color fg)
{
    DrawCircleV(c, rad, fill);
    DrawCircleLinesV(c, rad, Fade(WHITE, 0.25f));
    text_center(label, (Rectangle){c.x - rad, c.y - rad, rad * 2, rad * 2 + FS(1)}, rad * 1.25f, fg);
}

/* Ticks the region's running timer needs in total (R2.2, R2.6, R2.7). */
static int timer_total(const Region *gr)
{
    if (gr->object == OBJ_RECRUIT)
        return g.s.params.recruit_ticks;
    if (gr->object == OBJ_FILE)
        return g.s.params.file_ticks;
    return g.s.params.capture_ticks;
}

/* Units of every side we may see in region r, as chips laid out in rows from the bottom up. */
static void draw_units(int r, Rectangle c, bool vis)
{
    const Region *gr = &g.s.world.region[r];
    float fs = fmaxf(FS(12), g.cell * 0.17f);
    float chip_h = fs * 1.35f, gap = FS(3);
    float x0 = c.x + FS(7), x = x0, y = c.y + c.height - chip_h - FS(7);
    float maxx = c.x + c.width - FS(7);
    int shown = 0;
    for (int s = 0; s < g.s.n; s++) {
        bool side_started = false;
        for (int k = 0; k < g.s.n; k++) {
            if (!gr->units[k] || !(vis || g.v.spotlit[k]) || engine_side_of(&g.s.world, r, k) != s)
                continue;
            char lab[16];
            snprintf(lab, sizeof lab, "%c%d", pletter(k), gr->units[k]);
            float w = text_size(lab, fs).x + fs * 0.7f;
            if (side_started) { /* allies: a "+" joint */
                text("+", x - gap, y + (chip_h - fs) / 2, fs, C_DIM);
                x += fs * 0.45f;
            } else if (shown) {
                x += gap * 2;
            }
            if (x + w > maxx && x > x0) {
                x = x0;
                y -= chip_h + gap;
            }
            Color pc = player_color(k);
            Rectangle chip = {x, y, w, chip_h};
            DrawRectangleRounded(chip, 0.5f, 6, k == g.s.me ? pc : Fade(pc, 0.78f));
            if (k == g.s.me)
                DrawRectangleRoundedLinesEx(chip, 0.5f, 6, FS(1.5f), WHITE);
            text_center(lab, chip, fs, (Color){15, 18, 26, 255});
            x += w + gap;
            side_started = true;
            shown++;
        }
    }
}

static void draw_cell(int r)
{
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    Rectangle full = cell_rect(r);
    Rectangle c = rect_inset(full, FS(3));
    bool vis = region_visible(r);
    float round = 0.16f;

    Color base = m->type[r] == REGION_HQ ? (Color){38, 44, 64, 255}
               : m->type[r] == REGION_NEUTRAL ? (Color){44, 52, 70, 255}
               : (Color){31, 38, 54, 255};
    if (gr->owner >= 0)
        base = ColorLerp(base, player_color(gr->owner), 0.22f);
    DrawRectangleRounded(c, round, 8, base);
    /* neutral territory: diagonal hatching */
    if (m->type[r] == REGION_NEUTRAL) {
        BeginScissorMode((int)c.x, (int)c.y, (int)c.width, (int)c.height);
        for (float d = -c.height; d < c.width; d += FS(12))
            DrawLineEx((Vector2){c.x + d, c.y + c.height}, (Vector2){c.x + d + c.height, c.y}, 1, Fade(WHITE, 0.035f));
        EndScissorMode();
    }

    Color pulse_c;
    float pulse = fx_cell_pulse(r, &pulse_c);
    if (pulse > 0)
        DrawRectangleRounded(c, round, 8, Fade(pulse_c, 0.35f * pulse));

    Color edge = gr->owner >= 0 ? Fade(player_color(gr->owner), 0.85f) : Fade(C_EDGE, 0.9f);
    DrawRectangleRoundedLinesEx(c, round, 8, gr->owner >= 0 ? FS(2) : 1, edge);

    /* top row: coordinate, region badge, object */
    char rn[8];
    gui_region_name(r, rn);
    text(rn, c.x + FS(6), c.y + FS(4), FS(12), Fade(C_DIM, 0.8f));
    float br = fmaxf(FS(10), g.cell * 0.13f);
    if (m->type[r] == REGION_HQ || m->type[r] == REGION_NEUTRAL) {
        Vector2 bc = {c.x + c.width / 2, c.y + br + FS(6)};
        Color bf = gr->owner >= 0 ? player_color(gr->owner) : C_PANEL2;
        Color fg = gr->owner >= 0 ? (Color){15, 18, 26, 255} : C_TEXT;
        badge(bc, br, m->type[r] == REGION_HQ ? "總" : "地", bf, fg);
        if (m->type[r] == REGION_HQ && m->hq_of[r] >= 0 && m->hq_of[r] != gr->owner) {
            char lost[4] = {pletter(m->hq_of[r]), 0}; /* someone else holds this HQ */
            text(lost, bc.x + br + FS(2), bc.y - br, FS(11), player_color(m->hq_of[r]));
        }
    }
    if (gr->object) {
        float t = (float)g.now;
        float bob = sinf(t * 3 + (float)r) * FS(1.5f);
        Vector2 oc = {c.x + c.width - br - FS(6), c.y + br + FS(6) + bob};
        DrawCircleV(oc, br * 1.25f, Fade(C_GOLD, 0.15f + 0.1f * sinf(t * 4)));
        badge(oc, br, gr->object == OBJ_RECRUIT ? "人" : "檔", C_GOLD, (Color){40, 30, 5, 255});
    }

    /* capture / pick-up timer: an arc under the badge, in the timing side's colour (R2.8) */
    if (gr->timer_side >= 0 && (vis || gr->owner == g.s.me)) {
        int total = timer_total(gr);
        float p = total > 0 ? fminf(1.0f, (float)gr->timer_ticks / (float)total) : 0;
        Vector2 cc = {c.x + c.width / 2, c.y + c.height * 0.48f};
        float rad = g.cell * 0.17f;
        DrawRing(cc, rad - FS(3), rad, 0, 360, 36, Fade(BLACK, 0.35f));
        DrawRing(cc, rad - FS(3), rad, -90, -90 + 360 * p, 36, player_color(gr->timer_side));
    }

    if (vis || g.s.no_fog)
        draw_units(r, c, true);

    if (!vis) {
        /* fog: darken, and a slow shimmer of grain */
        DrawRectangleRounded(c, round, 8, (Color){6, 8, 14, 165});
        uint32_t seed = (uint32_t)r * 2654435761u;
        for (int i = 0; i < 14; i++) {
            uint32_t h = hash(seed + (uint32_t)i);
            float px = c.x + (float)(h % 1000) / 1000.0f * c.width;
            float py = c.y + (float)((h >> 10) % 1000) / 1000.0f * c.height;
            float a = 0.05f + 0.05f * sinf((float)g.now * 0.8f + (float)(h % 628) / 100.0f);
            DrawCircleV((Vector2){px, py}, FS(2) + (float)(h >> 20 & 3), Fade(WHITE, a));
        }
        draw_units(r, c, false); /* spotlit leaders stay visible through the fog */
    }

    if (gr->standoff_since >= 0 && vis) {
        float a = 0.55f + 0.45f * sinf((float)g.now * 6);
        DrawRectangleRoundedLinesEx(c, round, 8, FS(3), Fade(C_RED, a));
        Rectangle tag = {c.x + c.width - FS(40), c.y + c.height * 0.40f, FS(36), FS(18)};
        DrawRectangleRounded(tag, 0.4f, 6, Fade(C_RED, 0.9f));
        text_center("對峙", tag, FS(12), WHITE);
    }
    if (g.s.watched[r] && !g.s.replay) {
        DrawRectangleRoundedLinesEx(rect_inset(c, FS(2)), round, 8, FS(1.5f),
                                    Fade(C_GOLD, 0.35f + 0.2f * sinf((float)g.now * 3)));
    }
}

/* ---------- marches ---------- */

static bool march_shown(const March *mv)
{
    if (g.s.no_fog || mv->player == g.s.me)
        return true;
    if (mv->player < MAX_P && g.v.spotlit[mv->player])
        return true;
    return region_visible(mv->from);
}

static void arrow(Vector2 a, Vector2 b, float thick, Color c)
{
    Vector2 d = {b.x - a.x, b.y - a.y};
    float len = sqrtf(d.x * d.x + d.y * d.y);
    if (len < 1)
        return;
    d.x /= len;
    d.y /= len;
    /* dashes flowing toward the head */
    float dash = FS(9), off = fmodf((float)g.now * FS(30), dash * 2);
    for (float s = -dash * 2 + off; s < len - FS(10); s += dash * 2) {
        float s0 = fmaxf(0, s), s1 = fminf(len - FS(10), s + dash);
        if (s1 > s0)
            DrawLineEx((Vector2){a.x + d.x * s0, a.y + d.y * s0}, (Vector2){a.x + d.x * s1, a.y + d.y * s1}, thick, c);
    }
    Vector2 n = {-d.y, d.x};
    float h = FS(11);
    Vector2 tip = b, l = {b.x - d.x * h + n.x * h * 0.6f, b.y - d.y * h + n.y * h * 0.6f};
    Vector2 rgt = {b.x - d.x * h - n.x * h * 0.6f, b.y - d.y * h - n.y * h * 0.6f};
    DrawTriangle(tip, rgt, l, c);
    DrawTriangle(tip, l, rgt, c);
}

static void draw_marches(void)
{
    const World *w = &g.s.world;
    int mt = g.s.params.march_ticks > 0 ? g.s.params.march_ticks : 1;
    int nth[MAX_R] = {0}; /* tokens already drawn from each region, to fan them out */
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (!mv->used || mv->from >= g.s.map.n || !march_shown(mv))
            continue;
        int dest = g.s.march_dest[i];
        float left = (float)(mv->arrive_tick - w->tick) - g.frac;
        float p = 1.0f - left / (float)mt;
        p = fminf(1.0f, fmaxf(0.0f, p));
        Vector2 a = cell_center(mv->from);
        Color pc = player_color(mv->player);
        int k = nth[mv->from]++;
        float rad = fmaxf(FS(11), g.cell * 0.13f);
        /* several tokens leaving one region: spread them out in rows of three, centre first */
        static const int col[3] = {0, -1, 1};
        Vector2 fan = {(float)col[k % 3] * rad * 2.3f, (float)(k / 3) * rad * 2.3f};
        Vector2 pos;
        char lab[24];
        if (dest >= 0 && dest < g.s.map.n) {
            Vector2 b = cell_center(dest);
            float ease = p * p * (3 - 2 * p);
            pos = (Vector2){a.x + (b.x - a.x) * ease + fan.x, a.y + (b.y - a.y) * ease + fan.y};
            if (mv->follow < 0)
                arrow(a, b, FS(3), Fade(pc, 0.55f));
            snprintf(lab, sizeof lab, "%d", mv->count);
        } else {
            /* destination still secret (R3.5): it waits at the left of its region, wobbling */
            float wob = sinf((float)g.now * 5 + (float)i) * FS(2);
            Rectangle fr = cell_rect(mv->from);
            pos = (Vector2){fr.x + rad + FS(8) + (float)(k % 3) * rad * 2.2f, a.y - g.cell * 0.04f + (float)(k / 3) * rad * 2.2f + wob};
            snprintf(lab, sizeof lab, "%d?", mv->count);
        }
        DrawCircleV((Vector2){pos.x + FS(2), pos.y + FS(3)}, rad, Fade(BLACK, 0.4f));
        DrawCircleV(pos, rad, pc);
        DrawCircleLinesV(pos, rad, mv->player == g.s.me ? WHITE : Fade(WHITE, 0.4f));
        /* remaining time as a ring */
        DrawRing(pos, rad + FS(1), rad + FS(3.5f), -90, -90 + 360 * (1 - p), 24, Fade(pc, 0.9f));
        text_center(lab, (Rectangle){pos.x - rad, pos.y - rad, rad * 2, rad * 2}, rad * 0.95f, (Color){15, 18, 26, 255});
        if (CheckCollisionPointCircle(GetMousePosition(), pos, rad) && ui_live()) {
            char tipbuf[128], fr[8], de[8];
            gui_region_name(mv->from, fr);
            gui_region_name(dest, de);
            float secs = left / (float)TICKS_PER_SEC;
            if (dest >= 0)
                snprintf(tipbuf, sizeof tipbuf, "%c %s 行軍 %d 人：%s → %s，%.1f 秒後抵達", pletter(mv->player),
                         g.s.name[mv->player], mv->count, fr, de, secs > 0 ? secs : 0);
            else
                snprintf(tipbuf, sizeof tipbuf, "%c %s 行軍 %d 人，從 %s 出發，目的地未揭曉（%.1f 秒）",
                         pletter(mv->player), g.s.name[mv->player], mv->count, fr, secs > 0 ? secs : 0);
            tooltip(tipbuf);
            g.mouse_taken = true;
        }
    }
}

/* ---------- board ---------- */

void map_draw(void)
{
    const Map *m = &g.s.map;
    if (m->n == 0)
        return;
    /* column letters and row numbers */
    for (int cx = 0; cx < m->w; cx++) {
        char lab[4] = {(char)('a' + cx), 0};
        text_center(lab, (Rectangle){g.map.x + (float)cx * g.cell, g.map.y - FS(20), g.cell, FS(18)}, FS(13), C_FAINT);
    }
    for (int cy = 0; cy < m->h; cy++) {
        char lab[4];
        snprintf(lab, sizeof lab, "%d", cy + 1);
        text_center(lab, (Rectangle){g.map.x - FS(20), g.map.y + (float)cy * g.cell, FS(18), g.cell}, FS(13), C_FAINT);
    }
    /* adjacency links that are not plain grid neighbours (map "edge" lines) */
    for (int r = 0; r < m->n; r++)
        for (int j = 0; j < m->nadj[r]; j++) {
            int o = m->adj[r][j];
            int dx = o % m->w - r % m->w, dy = o / m->w - r / m->w;
            if (o > r && abs(dx) + abs(dy) != 1)
                DrawLineEx(cell_center(r), cell_center(o), FS(3), Fade(C_CYAN, 0.35f));
        }

    for (int r = 0; r < m->n; r++)
        draw_cell(r);

    /* selection: source glows in our colour, neighbours we can send to are lit */
    if (g.src >= 0 && !g.s.replay) {
        Color me = player_color(g.s.me);
        Rectangle sr = rect_inset(cell_rect(g.src), FS(1));
        DrawRectangleRoundedLinesEx(sr, 0.16f, 8, FS(4), me);
        for (int j = 0; j < m->nadj[g.src]; j++) {
            int o = m->adj[g.src][j];
            Rectangle orr = rect_inset(cell_rect(o), FS(3));
            bool hot = o == g.hover;
            DrawRectangleRounded(orr, 0.16f, 8, Fade(me, hot ? 0.28f : 0.10f + 0.05f * sinf((float)g.now * 4)));
            DrawRectangleRoundedLinesEx(orr, 0.16f, 8, FS(2), Fade(me, hot ? 1.0f : 0.6f));
            if (hot) {
                int have = g.s.world.region[g.src].units[g.s.me];
                int n = g.count > 0 && g.count < have ? g.count : have;
                arrow(cell_center(g.src), cell_center(o), FS(4), me);
                char lab[24];
                snprintf(lab, sizeof lab, "派 %d", n);
                Vector2 c = cell_center(o);
                Rectangle t = {c.x - FS(30), c.y - FS(12), FS(60), FS(24)};
                DrawRectangleRounded(t, 0.5f, 6, Fade(BLACK, 0.7f));
                text_center(lab, t, FS(15), WHITE);
            }
        }
    }
    /* keyboard cursor */
    if (g.cur >= 0 && g.cur < m->n) {
        Rectangle cr = rect_inset(cell_rect(g.cur), FS(1));
        DrawRectangleRoundedLinesEx(cr, 0.16f, 8, FS(2), Fade(WHITE, 0.55f + 0.3f * sinf((float)g.now * 5)));
    }
    if (g.hover >= 0 && g.hover != g.cur && ui_live())
        DrawRectangleRoundedLinesEx(rect_inset(cell_rect(g.hover), FS(2)), 0.16f, 8, 1, Fade(WHITE, 0.35f));

    draw_marches();
}

/* A card describing the hovered region, next to the mouse. */
void map_draw_hover_card(void)
{
    int r = g.hover;
    if (r < 0 || !ui_live() || g.mouse_taken)
        return;
    const Region *gr = &g.s.world.region[r];
    const Map *m = &g.s.map;
    bool vis = region_visible(r);
    char buf[512], rn[8];
    gui_region_name(r, rn);
    const char *type = m->type[r] == REGION_HQ ? "總部" : m->type[r] == REGION_NEUTRAL ? "中立地盤" : "一般區域";
    int n = snprintf(buf, sizeof buf, "%s  %s", rn, type);
    if (m->type[r] == REGION_HQ && m->hq_of[r] >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "（%c 的總部）", pletter(m->hq_of[r]));
    if (gr->owner >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n地盤：%c %s", pletter(gr->owner), g.s.name[gr->owner]);
    if (gr->object)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n物件：%s", gr->object == OBJ_RECRUIT ? "人手（守住可補人）" : "檔案（守住可抽情報卡）");
    if (gr->timer_side >= 0 && (vis || gr->owner == g.s.me)) {
        int total = timer_total(gr);
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n%c 計時中 %d/%d 秒", pletter(gr->timer_side),
                      gr->timer_ticks / TICKS_PER_SEC, total / TICKS_PER_SEC);
    }
    bool any = false;
    for (int k = 0; k < g.s.n && n < (int)sizeof buf - 40; k++)
        if (gr->units[k] && (vis || g.v.spotlit[k])) {
            n += snprintf(buf + n, sizeof buf - (size_t)n, "%s%c %s ×%d", any ? "  " : "\n", pletter(k), g.s.name[k],
                          gr->units[k]);
            any = true;
        }
    if (gr->standoff_since >= 0 && vis)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n對峙中：按 F 或右鍵「交火」");
    if (!vis)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n（霧中：看不到這格的人馬）");
    (void)n;
    tooltip(buf);
}

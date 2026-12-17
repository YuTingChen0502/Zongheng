/* gui_draw.c - theme colours, widgets and layout (classic bronze & gufeng ink-scroll) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"

Color C_BG, C_BG2, C_PANEL, C_PANEL2, C_EDGE, C_BRONZE, C_NEUTRAL, C_INK, C_DARK_TEXT, C_TEXT, C_DIM, C_FAINT, C_GOLD,
    C_RED, C_GREEN, C_CYAN, C_MAGENTA, C_BLUE;
Color C_SEAL, C_HEADER_BG, C_BAR_BG, C_TRANSPORT_BG, C_FIELD_BG, C_TRACK_BG, C_COMPOSE_BG, C_CHART_BG, C_GRID_LINE,
    C_SCRIM;

static const Color pcol_classic[8] = {
    {224, 82, 74, 255},   /* A 朱砂紅 */
    {82, 194, 124, 255},  /* B 翡翠綠 */
    {240, 194, 78, 255},  /* C 赤金黃 */
    {86, 152, 238, 255},  /* D 群青藍 */
    {196, 118, 224, 255}, /* E 紫檀紫 */
    {74, 204, 208, 255},  /* F 青瓷青 */
    {234, 228, 214, 255}, /* G 月銀白 */
    {238, 142, 68, 255},  /* H 琥珀橘 */
};

/* Traditional Chinese mineral pigments balanced for warm Xuan paper */
static const Color pcol_gufeng[8] = {
    /* muted mineral pigments; vermilion is kept for buttons and seals, so no player wears it */
    {52, 96, 140, 255},  /* A 石青 */
    {166, 102, 50, 255}, /* B 赭石 */
    {62, 122, 92, 255},  /* C 石綠 */
    {146, 58, 82, 255},  /* D 胭脂 */
    {100, 80, 132, 255}, /* E 青蓮 */
    {176, 140, 46, 255}, /* F 藤黃 */
    {44, 120, 128, 255}, /* G 天水碧 */
    {92, 86, 78, 255},   /* H 松煙 */
};

bool theme_is_gufeng(void) { return g.theme == THEME_GUFENG; }

void theme_set(int theme)
{
    g.theme = theme == THEME_GUFENG ? THEME_GUFENG : THEME_CLASSIC;
    if (g.theme == THEME_GUFENG) {
        C_BG = (Color){230, 220, 199, 255};
        C_BG2 = (Color){242, 235, 218, 255};
        C_PANEL = (Color){244, 237, 222, 245};
        C_PANEL2 = (Color){228, 217, 195, 255};
        C_EDGE = (Color){132, 108, 78, 255};
        C_BRONZE = (Color){108, 82, 50, 255};
        C_NEUTRAL = (Color){126, 118, 104, 255};
        C_INK = (Color){248, 242, 229, 246};
        C_DARK_TEXT = (Color){248, 243, 232, 255};
        C_TEXT = (Color){36, 30, 24, 255};
        C_DIM = (Color){88, 76, 62, 255};
        C_FAINT = (Color){132, 118, 98, 255};
        C_GOLD = (Color){166, 98, 26, 255};
        C_RED = (Color){178, 44, 38, 255};
        C_GREEN = (Color){44, 122, 82, 255};
        C_CYAN = (Color){38, 116, 128, 255};
        C_MAGENTA = (Color){126, 60, 128, 255};
        C_BLUE = (Color){48, 88, 146, 255};
        C_SEAL = (Color){178, 42, 36, 255};
        C_HEADER_BG = (Color){224, 212, 188, 238};
        C_BAR_BG = (Color){218, 206, 182, 248};
        C_TRANSPORT_BG = (Color){226, 214, 190, 246};
        C_FIELD_BG = (Color){250, 245, 234, 255};
        C_TRACK_BG = (Color){80, 66, 48, 36};
        C_COMPOSE_BG = (Color){244, 234, 226, 248};
        C_CHART_BG = (Color){238, 230, 212, 255};
        C_GRID_LINE = (Color){96, 80, 58, 38};
        C_SCRIM = (Color){36, 28, 20, 120};
    } else {
        C_BG = (Color){14, 12, 10, 255};
        C_BG2 = (Color){26, 22, 18, 255};
        C_PANEL = (Color){23, 19, 16, 242};
        C_PANEL2 = (Color){36, 30, 24, 255};
        C_EDGE = (Color){112, 92, 62, 255};
        C_BRONZE = (Color){158, 126, 78, 255};
        C_NEUTRAL = (Color){156, 138, 112, 255};
        C_INK = (Color){15, 12, 10, 244};
        C_DARK_TEXT = (Color){18, 15, 11, 255};
        C_TEXT = (Color){238, 231, 216, 255};
        C_DIM = (Color){172, 158, 136, 255};
        C_FAINT = (Color){118, 106, 88, 255};
        C_GOLD = (Color){232, 188, 92, 255};
        C_RED = (Color){216, 76, 68, 255};
        C_GREEN = (Color){94, 184, 126, 255};
        C_CYAN = (Color){86, 188, 196, 255};
        C_MAGENTA = (Color){194, 122, 206, 255};
        C_BLUE = (Color){98, 146, 218, 255};
        C_SEAL = (Color){198, 60, 52, 255};
        C_HEADER_BG = (Color){0, 0, 0, 64};
        C_BAR_BG = (Color){11, 9, 8, 252};
        C_TRANSPORT_BG = (Color){16, 13, 11, 250};
        C_FIELD_BG = (Color){0, 0, 0, 102};
        C_TRACK_BG = (Color){255, 255, 255, 20};
        C_COMPOSE_BG = (Color){24, 15, 22, 245};
        C_CHART_BG = (Color){17, 14, 11, 255};
        C_GRID_LINE = (Color){255, 255, 255, 16};
        C_SCRIM = (Color){0, 0, 0, 140};
    }
    font_set_serif(g.theme == THEME_GUFENG);
}

void theme_toggle(void)
{
    theme_set(g.theme == THEME_GUFENG ? THEME_CLASSIC : THEME_GUFENG);
}

Color player_color(int k)
{
    if (k < 0)
        return C_DIM;
    return theme_is_gufeng() ? pcol_gufeng[k % 8] : pcol_classic[k % 8];
}

Color tone_color(int tone)
{
    switch (tone) {
    case TONE_GOOD: return C_GREEN;
    case TONE_BAD: return C_RED;
    case TONE_ALERT: return C_GOLD;
    case TONE_NET: return C_CYAN;
    case TONE_LINE: return C_MAGENTA;
    default: return C_TEXT;
    }
}

char pletter(int k) { return (char)('A' + k); }

/* What the interface calls player k: the name, or the seat letter when there is none. */
/* The 勢力 player k leads (秦, 益州, a capital's name on 問鼎), "" on grid maps. */
const char *pfaction(int k)
{
    return k >= 0 && k < MAX_P && k < g.s.n ? map_faction(&g.s.map, k) : "";
}

/* How a player is called on screen: 勢力 · name ("秦 · Austin", "楚 · 楚懷王"), or the name alone. */
const char *pname(int k)
{
    static char full[MAX_P][REGION_NAME_LEN + NAME_LEN + 8];
    if (k < 0 || k >= MAX_P)
        return "?";
    char who[NAME_LEN + 2];
    if (g.s.name[k][0])
        snprintf(who, sizeof who, "%s", g.s.name[k]);
    else
        snprintf(who, sizeof who, "%c", pletter(k));
    const char *f = pfaction(k);
    if (f[0] && strcmp(f, who) != 0)
        snprintf(full[k], sizeof full[k], "%s · %s", f, who);
    else
        snprintf(full[k], sizeof full[k], "%s", who);
    return full[k];
}

/* The first character of a name (a whole UTF-8 sequence), upper-cased if Latin: the round badges. */
const char *name_initial(const char *name)
{
    static char ini[8][5];
    static int i;
    i = (i + 1) % 8;
    const unsigned char *u = (const unsigned char *)(name && name[0] ? name : "?");
    int len = u[0] >= 0xF0 ? 4 : u[0] >= 0xE0 ? 3 : u[0] >= 0xC0 ? 2 : 1;
    memcpy(ini[i], u, (size_t)len);
    ini[i][len] = '\0';
    if (len == 1 && ini[i][0] >= 'a' && ini[i][0] <= 'z')
        ini[i][0] = (char)(ini[i][0] - 'a' + 'A');
    return ini[i];
}

const char *pinitial(int k) { return name_initial(pfaction(k)[0] ? pfaction(k) : pname(k)); } /* 秦, or the name's */

/* text on a player-coloured chip: the paper theme's pigments are dark, the bronze theme's bright */
Color on_player(void) { return theme_is_gufeng() ? (Color){250, 246, 236, 255} : C_DARK_TEXT; }

void gui_region_name(int r, char out[REGION_NAME_LEN])
{
    if (r < 0 || r >= g.s.map.n)
        snprintf(out, REGION_NAME_LEN, "?");
    else
        map_region_name(&g.s.map, r, out);
}

const char *gui_castle_type(int r)
{
    const Map *m = &g.s.map;
    if (r < 0 || r >= m->n || m->type[r] == REGION_HQ)
        return NULL;
    if (m->kind[r] == KIND_PASS)
        return "關隘";
    if (m->kind[r] == KIND_CITY)
        return "重鎮";
    return m->trait[r] != TRAIT_NONE ? map_trait_name(m->trait[r]) : NULL;
}

const char *gui_castle_type_short(int r)
{
    const Map *m = &g.s.map;
    if (r < 0 || r >= m->n)
        return NULL;
    if (m->type[r] == REGION_HQ)
        return "主";
    if (m->kind[r] == KIND_PASS)
        return "關";
    if (m->kind[r] == KIND_CITY)
        return "鎮";
    return m->trait[r] == TRAIT_BARRACKS ? "兵" : m->trait[r] == TRAIT_FORT ? "塞" : m->trait[r] == TRAIT_RICH ? "富" : NULL;
}

void gui_castle_type_note(int r, char *out, size_t len)
{
    const Map *m = &g.s.map;
    const Params *p = &g.s.params;
    out[0] = '\0';
    if (!gui_castle_type(r))
        return;
    int pct = engine_hold_pct(m, p, r);
    if (pct > 100)
        snprintf(out, len, "守方戰力 ×%d.%02d", pct / 100, pct % 100);
    else if (m->kind[r] == KIND_CITY)
        snprintf(out, len, "每秒 %d 倍分、產兵快 %d 倍", engine_score_mult(m, p, r), engine_spawn_mult(m, p, r));
    else if (m->trait[r] == TRAIT_RICH)
        snprintf(out, len, "每秒 %d 倍分", engine_score_mult(m, p, r));
    else if (m->trait[r] == TRAIT_BARRACKS)
        snprintf(out, len, "可囤兵到 %d 人", engine_unit_cap(m, p, r));
}

Rectangle rect_inset(Rectangle r, float d) { return (Rectangle){r.x + d, r.y + d, r.width - 2 * d, r.height - 2 * d}; }

/* The right-hand panel's width in pixels, kept where the panel's buttons still fit (min) and the board
 * keeps at least 45% of the window (max). */
static float splitter_clamp(float sw, float W, float pad)
{
    float lo = FS(360), hi = W * 0.55f - pad * 2.5f;
    if (hi < lo)
        hi = lo;
    return fminf(hi, fmaxf(lo, sw));
}

void layout_compute(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    g.sc = fminf(W / 1280.0f, H / 800.0f);
    if (g.sc < 0.72f)
        g.sc = 0.72f;
    if (g.sc > 2.0f)
        g.sc = 2.0f;
    float pad = FS(14);
    g.header = (Rectangle){0, 0, W, FS(56)};
    g.bar = (Rectangle){0, H - FS(34), W, FS(34)};
    float th = g.s.replay ? FS(58) : 0;
    g.transport = (Rectangle){0, g.bar.y - th, W, th};
    float top = g.header.height + pad, bottom = g.transport.y - pad;
    float avail_h = bottom - top;
    float side_min = FS(400);
    float mapsize = fminf(avail_h, W - side_min - 3 * pad);
    if (mapsize < FS(300))
        mapsize = FS(300);
    if ((g.s.map.graph || g.s.map.w <= 0) && cfg.side_w > 0) {
        /* the player dragged the divider: the panel keeps that width, the board takes the rest of the
         * height and width (the 3D view follows any aspect, so nothing is cut or stretched) */
        float sw = splitter_clamp(cfg.side_w * g.sc, W, pad);
        float mw = W - sw - pad * 2.5f;
        g.cell = floorf(fminf(mw, avail_h) / 7.0f);
        g.map = (Rectangle){pad, top, mw, avail_h};
    } else if (g.s.map.graph || g.s.map.w <= 0) {
        g.cell = floorf(mapsize / 7.0f);
        g.map = (Rectangle){pad, top + (avail_h - mapsize) / 2, mapsize, mapsize};
    } else {
        int cells = g.s.map.w > g.s.map.h ? g.s.map.w : g.s.map.h;
        float label = FS(20);
        g.cell = floorf((mapsize - label) / (float)cells);
        float mw = g.cell * (float)g.s.map.w, mh = g.cell * (float)g.s.map.h;
        g.map = (Rectangle){pad + label, top + label + (avail_h - mh - label) / 2, mw, mh};
    }
    float sx = g.map.x + g.map.width + pad * 1.5f;
    float sw = W - sx - pad;
    float log_h = fmaxf(FS(150), avail_h * 0.24f);
    g.side = (Rectangle){sx, top, sw, avail_h - log_h - pad * 0.6f};
    g.log = (Rectangle){sx, g.side.y + g.side.height + pad * 0.6f, sw, log_h};
}

/* ---------- the board | panel divider ---------- */

static bool split_drag, split_hot;
static float split_grab; /* mouse x minus the divider's x when the drag began */
static double split_last_click;

/* the gap between the board and the panel (a few pixels wider, so it is easy to hit) */
static Rectangle split_zone(void)
{
    float x0 = g.map.x + g.map.width, x1 = g.side.x;
    return (Rectangle){x0 - FS(3), g.side.y, x1 - x0 + FS(6), g.log.y + g.log.height - g.side.y};
}

void splitter_input(void)
{
    split_hot = false;
    if (g.s.map.w > 0 && !g.s.map.graph)
        return; /* the old grid board keeps its square layout */
    if (g.modal != MODAL_NONE || g.in_modal || g.blocked) {
        split_drag = false;
        return;
    }
    Vector2 mp = GetMousePosition();
    float W = (float)GetScreenWidth(), pad = FS(14);
    float divider = g.map.x + g.map.width + pad * 0.75f; /* middle of the gap */
    if (split_drag) {
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            split_drag = false;
        } else {
            float x = mp.x - split_grab;                    /* where the divider should be */
            float sw = splitter_clamp(W - x - pad * 1.75f, W, pad); /* the panel right of it */
            cfg.side_w = sw / g.sc;
            layout_compute(); /* this very frame, so the board never lags behind the mouse */
        }
        split_hot = true;
        g.mouse_taken = true;
        cursor_resize();
        return;
    }
    if (CheckCollisionPointRec(mp, split_zone())) {
        split_hot = true;
        g.mouse_taken = true;
        cursor_resize();
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            if (g.now - split_last_click < 0.35) { /* double-click: back to the default layout */
                cfg.side_w = 0;
                layout_compute();
                split_last_click = 0;
                return;
            }
            split_last_click = g.now;
            split_drag = true;
            split_grab = mp.x - divider;
        }
    }
}

void splitter_draw(void)
{
    if (!split_hot && !split_drag)
        return;
    Rectangle z = split_zone();
    float cx = g.map.x + g.map.width + FS(14) * 0.75f;
    float y0 = z.y + FS(10), y1 = z.y + z.height - FS(10);
    Color line = theme_is_gufeng() ? C_SEAL : C_GOLD;
    float a = split_drag ? 0.95f : 0.65f;
    /* a thin rule the full height, and a grip in the middle: three short bars in a rounded pill */
    DrawLineEx((Vector2){cx, y0}, (Vector2){cx, y1}, FS(1.4f), Fade(line, a * 0.55f));
    float gh = FS(54), gw = FS(10);
    Rectangle grip = {cx - gw / 2, (y0 + y1) / 2 - gh / 2, gw, gh};
    DrawRectangleRounded(grip, 1.0f, 8, Fade(theme_is_gufeng() ? C_PANEL : C_INK, 0.96f));
    DrawRectangleRoundedLinesEx(grip, 1.0f, 8, FS(1.2f), Fade(line, a));
    for (int i = -1; i <= 1; i++)
        DrawLineEx((Vector2){cx - FS(2.5f), grip.y + gh / 2 + i * FS(7)}, (Vector2){cx + FS(2.5f), grip.y + gh / 2 + i * FS(7)},
                   FS(1.4f), Fade(line, a));
    if (split_hot && !split_drag && ui_live())
        tooltip("拖曳調整右側欄寬度；雙擊恢復預設");
}

static Texture2D sand_tex;
static Texture2D paper_tex;

void draw_init(void)
{
    const char *env_theme = getenv("ZH_THEME");
    if (env_theme && (strcmp(env_theme, "classic") == 0 || strcmp(env_theme, "dark") == 0))
        theme_set(THEME_CLASSIC);
    else
        theme_set(THEME_GUFENG);

    const int S = 256;
    /* 1. classic dark sand grain texture */
    Image img = GenImageColor(S, S, BLANK);
    uint32_t rng = 0x5A4F4E47u; /* fixed seed for deterministic grain */
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            rng = rng * 1664525u + 1013904223u;
            int n = (int)((rng >> 24) & 0xFF);
            int weave = ((x * 7 + y * 3) % 19 == 0 || (y * 11 + x * 2) % 23 == 0) ? 14 : 0;
            int lum = 115 + (n - 128) / 3 + weave;
            if (lum < 60)
                lum = 60;
            if (lum > 185)
                lum = 185;
            unsigned char r = (unsigned char)lum;
            unsigned char g_c = (unsigned char)(lum * 86 / 100);
            unsigned char b = (unsigned char)(lum * 64 / 100);
            unsigned char a = (unsigned char)(28 + (n % 26));
            ImageDrawPixel(&img, x, y, (Color){r, g_c, b, a});
        }
    }
    sand_tex = LoadTextureFromImage(img);
    UnloadImage(img);
    if (sand_tex.id != 0)
        SetTextureWrap(sand_tex, TEXTURE_WRAP_REPEAT);

    /* 2. gufeng Xuan paper texture (mulberry fibres + subtle aged tea mottling) */
    Image pimg = GenImageColor(S, S, BLANK);
    uint32_t prng = 0x5855414Eu;
    for (int y = 0; y < S; y++) {
        float yf = (float)y * (6.283185f / (float)S);
        for (int x = 0; x < S; x++) {
            float xf = (float)x * (6.283185f / (float)S);
            prng = prng * 1664525u + 1013904223u;
            int n = (int)((prng >> 24) & 0xFF);
            float mottle = sinf(xf * 2.0f + sinf(yf * 3.0f) * 0.6f) * cosf(yf * 2.0f + cosf(xf * 2.0f) * 0.5f);
            bool fibre_h = ((x * 5 + y * 17 + (n & 7)) % 41 == 0) && (n > 110);
            bool fibre_v = ((y * 7 + x * 13 + (n & 7)) % 53 == 0) && (n > 140);
            int tone = 148 + (int)(mottle * 26.0f) + (n - 128) / 6;
            unsigned char a = (unsigned char)(24 + (int)((mottle + 1.0f) * 11.0f) + (n % 14));
            if (fibre_h || fibre_v) {
                tone -= 34;
                a = (unsigned char)(a + 32 > 140 ? 140 : a + 32);
            }
            if (tone < 72)
                tone = 72;
            if (tone > 196)
                tone = 196;
            unsigned char r = (unsigned char)tone;
            unsigned char g_c = (unsigned char)(tone * 89 / 100);
            unsigned char b = (unsigned char)(tone * 68 / 100);
            ImageDrawPixel(&pimg, x, y, (Color){r, g_c, b, a});
        }
    }
    paper_tex = LoadTextureFromImage(pimg);
    UnloadImage(pimg);
    if (paper_tex.id != 0)
        SetTextureWrap(paper_tex, TEXTURE_WRAP_REPEAT);
}

void draw_free(void)
{
    if (sand_tex.id != 0) {
        UnloadTexture(sand_tex);
        sand_tex.id = 0;
    }
    if (paper_tex.id != 0) {
        UnloadTexture(paper_tex);
        paper_tex.id = 0;
    }
}

void draw_sand_texture(Rectangle r, float alpha)
{
    Texture2D tex = theme_is_gufeng() ? paper_tex : sand_tex;
    if (tex.id == 0 || r.width <= 0 || r.height <= 0)
        return;
    Rectangle src = {0, 0, r.width, r.height};
    DrawTexturePro(tex, src, r, (Vector2){0, 0}, 0.0f, Fade(WHITE, alpha));
}

void draw_seal_stamp(Rectangle r, const char *ch, Color seal_col)
{
    float round = 0.16f;
    DrawRectangleRounded(r, round, 6, seal_col);
    DrawRectangleRoundedLinesEx(r, round, 6, FS(1.4f), ColorLerp(seal_col, (Color){92, 18, 14, 255}, 0.35f));
    Rectangle in = rect_inset(r, FS(2.2f));
    if (in.width > FS(6) && in.height > FS(6))
        DrawRectangleRoundedLinesEx(in, 0.10f, 4, FS(0.9f), Fade((Color){248, 240, 224, 255}, 0.65f));
    float fsz = fminf(r.width, r.height) * 0.68f;
    text_center(ch, r, fsz, (Color){250, 244, 232, 255});
}

static void draw_gufeng_corner_fret(Vector2 o, float sx, float sy, float u, Color col)
{
    /* traditional Chinese Huiwen (key-fret) corner motif */
    float t = FS(1.6f);
    Vector2 p0 = {o.x, o.y + sy * u * 3.0f};
    Vector2 p1 = {o.x, o.y};
    Vector2 p2 = {o.x + sx * u * 3.0f, o.y};
    Vector2 p3 = {o.x + sx * u * 3.0f, o.y + sy * u * 1.15f};
    Vector2 p4 = {o.x + sx * u * 1.75f, o.y + sy * u * 1.15f};
    Vector2 p5 = {o.x + sx * u * 1.75f, o.y + sy * u * 0.55f};
    Vector2 p6 = {o.x + sx * u * 1.15f, o.y + sy * u * 0.55f};
    Vector2 p7 = {o.x + sx * u * 1.15f, o.y + sy * u * 1.75f};
    Vector2 p8 = {o.x + sx * u * 0.55f, o.y + sy * u * 1.75f};
    Vector2 p9 = {o.x + sx * u * 0.55f, o.y + sy * u * 3.0f};
    DrawLineEx(p0, p1, t, col);
    DrawLineEx(p1, p2, t, col);
    DrawLineEx(p2, p3, t, col);
    DrawLineEx(p3, p4, t, col);
    DrawLineEx(p4, p5, t, col);
    DrawLineEx(p5, p6, t, col);
    DrawLineEx(p6, p7, t, col);
    DrawLineEx(p7, p8, t, col);
    DrawLineEx(p8, p9, t, col);
}

void draw_ornate_frame(Rectangle r, Color outer, Color inner)
{
    if (theme_is_gufeng()) {
        DrawRectangleLinesEx(r, FS(2.0f), Fade(C_TEXT, 0.72f));
        Rectangle in = rect_inset(r, FS(4.5f));
        if (in.width > FS(20) && in.height > FS(20))
            DrawRectangleLinesEx(in, FS(1.0f), Fade(C_BRONZE, 0.65f));
        float u = FS(6.0f), off = FS(2.0f);
        Color corner = Fade(C_BRONZE, 0.82f);
        draw_gufeng_corner_fret((Vector2){r.x + off, r.y + off}, 1.0f, 1.0f, u, corner);
        draw_gufeng_corner_fret((Vector2){r.x + r.width - off, r.y + off}, -1.0f, 1.0f, u, corner);
        draw_gufeng_corner_fret((Vector2){r.x + off, r.y + r.height - off}, 1.0f, -1.0f, u, corner);
        draw_gufeng_corner_fret((Vector2){r.x + r.width - off, r.y + r.height - off}, -1.0f, -1.0f, u, corner);
        return;
    }

    float round = FS(10) / fminf(r.width, r.height) * 2;
    if (round > 0.25f)
        round = 0.25f;
    DrawRectangleRoundedLinesEx(r, round, 8, 1.2f, outer);
    Rectangle in = rect_inset(r, FS(4));
    if (in.width > FS(20) && in.height > FS(20)) {
        float round_in = FS(8) / fminf(in.width, in.height) * 2;
        if (round_in > 0.25f)
            round_in = 0.25f;
        DrawRectangleRoundedLinesEx(in, round_in, 8, 1.0f, inner);
    }
    /* four gilded L-shaped corner brackets + tiny diamond accents */
    float arm = FS(14), off = FS(2.5f);
    Color corner = Fade(C_GOLD, 0.65f);
    Vector2 pts[4][3] = {
        {{r.x + off, r.y + off + arm}, {r.x + off, r.y + off}, {r.x + off + arm, r.y + off}},
        {{r.x + r.width - off - arm, r.y + off},
         {r.x + r.width - off, r.y + off},
         {r.x + r.width - off, r.y + off + arm}},
        {{r.x + off, r.y + r.height - off - arm},
         {r.x + off, r.y + r.height - off},
         {r.x + off + arm, r.y + r.height - off}},
        {{r.x + r.width - off - arm, r.y + r.height - off},
         {r.x + r.width - off, r.y + r.height - off},
         {r.x + r.width - off, r.y + r.height - off - arm}},
    };
    for (int i = 0; i < 4; i++) {
        DrawLineEx(pts[i][0], pts[i][1], FS(1.8f), corner);
        DrawLineEx(pts[i][1], pts[i][2], FS(1.8f), corner);
        DrawPoly(pts[i][1], 4, FS(2.5f), 0.0f, corner);
    }
}

static void draw_ink_mountains(float W, float H)
{
    /* two faint ink-wash mountain silhouettes along the lower horizon */
    const int steps = 48;
    float dx = W / (float)steps;
    for (int layer = 0; layer < 2; layer++) {
        float base_y = layer == 0 ? H * 0.80f : H * 0.88f;
        float amp1 = layer == 0 ? H * 0.075f : H * 0.055f;
        float amp2 = layer == 0 ? H * 0.032f : H * 0.024f;
        float phase = layer == 0 ? 0.4f : 2.1f;
        Color col = layer == 0 ? (Color){118, 126, 118, 28} : (Color){88, 92, 86, 36};
        for (int i = 0; i < steps; i++) {
            float x0 = (float)i * dx;
            float x1 = (float)(i + 1) * dx;
            float t0 = (float)i / (float)steps * 6.283185f;
            float t1 = (float)(i + 1) / (float)steps * 6.283185f;
            float y0 = base_y - fabsf(sinf(t0 * 1.15f + phase)) * amp1 - sinf(t0 * 3.1f + phase * 2.0f) * amp2;
            float y1 = base_y - fabsf(sinf(t1 * 1.15f + phase)) * amp1 - sinf(t1 * 3.1f + phase * 2.0f) * amp2;
            DrawTriangle((Vector2){x0, H}, (Vector2){x1, H}, (Vector2){x0, y0}, col);
            DrawTriangle((Vector2){x1, H}, (Vector2){x1, y1}, (Vector2){x0, y0}, col);
        }
    }
}

void draw_background(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    if (theme_is_gufeng()) {
        DrawRectangleGradientV(0, 0, (int)W, (int)H, C_BG2, C_BG);
        draw_sand_texture((Rectangle){0, 0, W, H}, 0.42f);
        draw_ink_mountains(W, H);
        /* warm antique tea-stained paper edge patina */
        Color patina = (Color){132, 102, 64, 54};
        Color clear = Fade(patina, 0.0f);
        float vw = W * 0.12f, vh = H * 0.12f;
        DrawRectangleGradientH(0, 0, (int)vw, (int)H, patina, clear);
        DrawRectangleGradientH((int)(W - vw), 0, (int)vw, (int)H, clear, patina);
        DrawRectangleGradientV(0, 0, (int)W, (int)(vh * 0.7f), Fade(patina, 0.14f), clear);
        DrawRectangleGradientV(0, (int)(H - vh), (int)W, (int)vh, clear, patina);
        return;
    }

    DrawRectangleGradientV(0, 0, (int)W, (int)H, C_BG2, C_BG);
    draw_sand_texture((Rectangle){0, 0, W, H}, 0.28f);
    /* subtle vignette around screen edges */
    float vw = W * 0.14f, vh = H * 0.14f;
    DrawRectangleGradientH(0, 0, (int)vw, (int)H, Fade(BLACK, 0.35f), Fade(BLACK, 0));
    DrawRectangleGradientH((int)(W - vw), 0, (int)vw, (int)H, Fade(BLACK, 0), Fade(BLACK, 0.35f));
    DrawRectangleGradientV(0, (int)(H - vh), (int)W, (int)vh, Fade(BLACK, 0), Fade(BLACK, 0.32f));
}

void panel(Rectangle r, Color fill)
{
    if (theme_is_gufeng()) {
        DrawRectangleRec(r, fill);
        draw_sand_texture(r, 0.18f);
        /* double-lined silk scroll border */
        DrawRectangleLinesEx(r, FS(1.4f), Fade(C_TEXT, 0.58f));
        Rectangle in = rect_inset(r, FS(3));
        if (in.width > FS(14) && in.height > FS(14))
            DrawRectangleLinesEx(in, FS(1.0f), Fade(C_EDGE, 0.45f));
        /* subtle top silk accent strip */
        DrawLineEx((Vector2){r.x + FS(3), r.y + FS(3)}, (Vector2){r.x + r.width - FS(3), r.y + FS(3)}, FS(1.5f),
                   Fade(C_GOLD, 0.35f));
        return;
    }

    float round = FS(10) / fminf(r.width, r.height) * 2;
    if (round > 0.25f)
        round = 0.25f;
    DrawRectangleRounded(r, round, 8, fill);
    DrawRectangleRoundedLinesEx(r, round, 8, 1.0f, Fade(C_EDGE, 0.35f));
}

bool mouse_in(Rectangle r) { return CheckCollisionPointRec(GetMousePosition(), r); }

bool ui_live(void) { return g.modal == MODAL_NONE && !g.blocked && !(g.extra.width > 0 && mouse_in(g.extra)); }

static bool want_pointer, want_resize;

void cursor_resize(void) { want_resize = true; }
static char tip[512];
static Rectangle tip_bounds;
static bool tip_has_bounds;

bool button_colored(Rectangle r, const char *label, Color tint, bool enabled)
{
    bool reach = ui_live() || g.in_modal;
    bool hot = enabled && reach && mouse_in(r);
    if (reach && mouse_in(r))
        g.mouse_taken = true;
    if (theme_is_gufeng()) {
        Color base = enabled ? ColorLerp(C_PANEL, tint, hot ? 0.26f : 0.11f) : Fade(C_PANEL2, 0.55f);
        if (hot && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
            base = ColorLerp(base, C_TEXT, 0.14f);
        DrawRectangleRounded(r, 0.12f, 6, base);
        /* left bamboo-slip pigment bar */
        if (enabled && r.width > FS(40)) {
            Rectangle bar = {r.x + FS(2), r.y + FS(4), FS(3), r.height - FS(8)};
            DrawRectangleRec(bar, Fade(tint, hot ? 0.95f : 0.72f));
        }
        DrawRectangleRoundedLinesEx(r, 0.12f, 6, hot ? FS(1.4f) : 1.0f,
                                    enabled ? Fade(tint, hot ? 0.92f : 0.58f) : Fade(C_EDGE, 0.45f));
        Color tx = enabled ? (hot ? ColorLerp(C_TEXT, tint, 0.25f) : C_TEXT) : C_FAINT;
        text_center(label, r, r.height >= FS(36) ? FS(17) : FS(15), tx);
        if (hot)
            want_pointer = true;
        if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            sfx_play(SFX_CLICK);
            return true;
        }
        return false;
    }

    /* flat: a tinted fill, no outline; the hover brightens it */
    Color fill = enabled ? ColorLerp(C_PANEL2, tint, hot ? 0.42f : 0.20f) : Fade(C_PANEL2, 0.45f);
    if (hot && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        fill = ColorLerp(fill, BLACK, 0.2f);
    DrawRectangleRounded(r, 0.18f, 6, fill);
    text_center(label, r, r.height >= FS(36) ? FS(17) : FS(15), enabled ? C_TEXT : C_FAINT);
    if (hot)
        want_pointer = true;
    if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        sfx_play(SFX_CLICK);
        return true;
    }
    return false;
}

bool button(Rectangle r, const char *label, bool enabled, bool on)
{
    return button_colored(r, label, on ? C_GOLD : C_BLUE, enabled);
}

void draw_theme_button(Rectangle r)
{
    bool gf = theme_is_gufeng();
    if (button_colored(r, gf ? "水墨" : "玄銅", gf ? C_SEAL : C_GOLD, true)) {
        theme_toggle();
        flash(theme_is_gufeng() ? "已切換：宣紙水墨古風" : "已切換：暗黑青銅沙盤");
    }
    if (mouse_in(r) && (ui_live() || g.in_modal))
        tooltip(gf ? "目前：宣紙水墨古風\n點擊或按 T 切換為暗黑青銅沙盤"
                   : "目前：暗黑青銅沙盤\n點擊或按 T 切換為宣紙水墨古風");
}

void tooltip(const char *s)
{
    snprintf(tip, sizeof tip, "%s", s);
    tip_has_bounds = false;
}

void tooltip_in(const char *s, Rectangle bounds)
{
    snprintf(tip, sizeof tip, "%s", s);
    tip_bounds = bounds;
    tip_has_bounds = bounds.width > 0 && bounds.height > 0;
}

void widgets_frame_end(void)
{
    if (tip[0]) {
        Vector2 m = GetMousePosition();
        Rectangle b = tip_has_bounds
                          ? tip_bounds
                          : (Rectangle){0, 0, (float)GetScreenWidth(), (float)GetScreenHeight()};
        float pad = FS(6);
        float maxw = fminf(FS(320), fmaxf(FS(120), b.width - FS(28)));
        float h = text_wrap(tip, 0, 0, FS(16), maxw, C_TEXT, false);
        Rectangle r = {m.x + FS(16), m.y + FS(18), maxw + FS(16), h + FS(12)};
        if (r.x + r.width > b.x + b.width - pad)
            r.x = m.x - r.width - FS(12);
        if (r.x < b.x + pad)
            r.x = b.x + pad;
        if (r.x + r.width > b.x + b.width - pad)
            r.x = b.x + b.width - pad - r.width;
        if (r.y + r.height > b.y + b.height - pad)
            r.y = m.y - r.height - FS(12);
        if (r.y < b.y + pad)
            r.y = b.y + pad;
        if (r.y + r.height > b.y + b.height - pad)
            r.y = b.y + b.height - pad - r.height;
        if (theme_is_gufeng()) {
            DrawRectangleRec((Rectangle){r.x + FS(2), r.y + FS(2), r.width, r.height}, Fade(C_TEXT, 0.16f));
            DrawRectangleRec(r, C_INK);
            DrawRectangleLinesEx(r, FS(1.4f), Fade(C_TEXT, 0.75f));
            DrawRectangleLinesEx(rect_inset(r, FS(2.5f)), 1.0f, Fade(C_BRONZE, 0.45f));
        } else {
            DrawRectangleRounded(r, 0.2f, 6, C_INK);
            DrawRectangleRoundedLinesEx(r, 0.2f, 6, 1, C_BRONZE);
        }
        text_wrap(tip, r.x + FS(8), r.y + FS(6), FS(16), maxw, C_TEXT, true);
        tip[0] = '\0';
        tip_has_bounds = false;
    }
    SetMouseCursor(want_resize ? MOUSE_CURSOR_RESIZE_EW : want_pointer ? MOUSE_CURSOR_POINTING_HAND : MOUSE_CURSOR_DEFAULT);
    want_pointer = want_resize = false;
}

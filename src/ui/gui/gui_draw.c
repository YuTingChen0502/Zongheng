/* gui_draw.c - theme colours, widgets and layout */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

const Color C_BG = {14, 12, 10, 255};
const Color C_BG2 = {26, 22, 18, 255};
const Color C_PANEL = {23, 19, 16, 242};
const Color C_PANEL2 = {36, 30, 24, 255};
const Color C_EDGE = {112, 92, 62, 255};
const Color C_BRONZE = {158, 126, 78, 255};
const Color C_NEUTRAL = {156, 138, 112, 255};
const Color C_INK = {15, 12, 10, 244};
const Color C_DARK_TEXT = {18, 15, 11, 255};
const Color C_TEXT = {238, 231, 216, 255};
const Color C_DIM = {172, 158, 136, 255};
const Color C_FAINT = {118, 106, 88, 255};
const Color C_GOLD = {232, 188, 92, 255};
const Color C_RED = {216, 76, 68, 255};
const Color C_GREEN = {94, 184, 126, 255};
const Color C_CYAN = {86, 188, 196, 255};
const Color C_MAGENTA = {194, 122, 206, 255};
const Color C_BLUE = {98, 146, 218, 255};

static const Color pcol[8] = {
    {224, 82, 74, 255},   /* A 朱砂紅 */
    {82, 194, 124, 255},  /* B 翡翠綠 */
    {240, 194, 78, 255},  /* C 赤金黃 */
    {86, 152, 238, 255},  /* D 群青藍 */
    {196, 118, 224, 255}, /* E 紫檀紫 */
    {74, 204, 208, 255},  /* F 青瓷青 */
    {234, 228, 214, 255}, /* G 月銀白 */
    {238, 142, 68, 255},  /* H 琥珀橘 */
};

Color player_color(int k) { return k >= 0 ? pcol[k % 8] : C_DIM; }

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

void gui_region_name(int r, char out[8])
{
    if (r < 0 || r >= g.s.map.n)
        snprintf(out, 8, "?");
    else
        map_region_name(&g.s.map, r, out);
}

Rectangle rect_inset(Rectangle r, float d) { return (Rectangle){r.x + d, r.y + d, r.width - 2 * d, r.height - 2 * d}; }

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
    g.bar = (Rectangle){0, H - FS(30), W, FS(30)};
    float th = g.s.replay ? FS(58) : 0;
    g.transport = (Rectangle){0, g.bar.y - th, W, th};
    float top = g.header.height + pad, bottom = g.transport.y - pad;
    float avail_h = bottom - top;
    float side_min = FS(400);
    float mapsize = fminf(avail_h, W - side_min - 3 * pad);
    if (mapsize < FS(300))
        mapsize = FS(300);
    if (g.s.map.graph || g.s.map.w <= 0) {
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
    float log_h = fmaxf(FS(150), avail_h * 0.30f);
    g.side = (Rectangle){sx, top, sw, avail_h - log_h - pad * 0.6f};
    g.log = (Rectangle){sx, g.side.y + g.side.height + pad * 0.6f, sw, log_h};
}

static Texture2D sand_tex;

void draw_init(void)
{
    const int S = 256;
    Image img = GenImageColor(S, S, BLANK);
    uint32_t rng = 0x5A4F4E47u; /* fixed seed for deterministic grain */
    for (int y = 0; y < S; y++) {
        for (int x = 0; x < S; x++) {
            rng = rng * 1664525u + 1013904223u;
            int n = (int)((rng >> 24) & 0xFF);
            /* subtle horizontal + vertical woven paper/sand fibres */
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
}

void draw_free(void)
{
    if (sand_tex.id != 0) {
        UnloadTexture(sand_tex);
        sand_tex.id = 0;
    }
}

void draw_sand_texture(Rectangle r, float alpha)
{
    if (sand_tex.id == 0 || r.width <= 0 || r.height <= 0)
        return;
    Rectangle src = {0, 0, r.width, r.height};
    DrawTexturePro(sand_tex, src, r, (Vector2){0, 0}, 0.0f, Fade(WHITE, alpha));
}

void draw_ornate_frame(Rectangle r, Color outer, Color inner)
{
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
        {{r.x + r.width - off - arm, r.y + off}, {r.x + r.width - off, r.y + off}, {r.x + r.width - off, r.y + off + arm}},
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

void draw_background(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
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
    float round = FS(10) / fminf(r.width, r.height) * 2;
    if (round > 0.25f)
        round = 0.25f;
    DrawRectangleRounded(r, round, 8, fill);
    DrawRectangleRoundedLinesEx(r, round, 8, 1.0f, Fade(C_EDGE, 0.85f));
    Rectangle in = rect_inset(r, FS(2));
    if (in.width > FS(12) && in.height > FS(12))
        DrawRectangleRoundedLinesEx(in, round, 8, 1.0f, Fade(C_GOLD, 0.10f));
}

bool mouse_in(Rectangle r) { return CheckCollisionPointRec(GetMousePosition(), r); }

bool ui_live(void) { return g.modal == MODAL_NONE && !g.blocked && !(g.extra.width > 0 && mouse_in(g.extra)); }

static bool want_pointer;
static char tip[256];

bool button_colored(Rectangle r, const char *label, Color tint, bool enabled)
{
    bool reach = ui_live() || g.in_modal;
    bool hot = enabled && reach && mouse_in(r);
    if (reach && mouse_in(r))
        g.mouse_taken = true;
    Color fill = enabled ? ColorLerp(C_PANEL2, tint, hot ? 0.45f : 0.22f) : Fade(C_PANEL2, 0.5f);
    if (hot && IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        fill = ColorLerp(fill, BLACK, 0.2f);
    float round = 0.35f;
    DrawRectangleRounded(r, round, 8, fill);
    DrawRectangleRoundedLinesEx(r, round, 8, 1.0f, enabled ? Fade(tint, hot ? 0.9f : 0.5f) : Fade(C_EDGE, 0.5f));
    text_center(label, r, FS(15), enabled ? C_TEXT : C_FAINT);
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

void tooltip(const char *s) { snprintf(tip, sizeof tip, "%s", s); }

void widgets_frame_end(void)
{
    if (tip[0]) {
        Vector2 m = GetMousePosition();
        float maxw = FS(280);
        float h = text_wrap(tip, 0, 0, FS(14), maxw, C_TEXT, false);
        Rectangle r = {m.x + FS(16), m.y + FS(18), maxw + FS(16), h + FS(12)};
        if (r.x + r.width > GetScreenWidth())
            r.x = m.x - r.width - FS(8);
        if (r.y + r.height > GetScreenHeight())
            r.y = m.y - r.height - FS(8);
        DrawRectangleRounded(r, 0.2f, 6, C_INK);
        DrawRectangleRoundedLinesEx(r, 0.2f, 6, 1, C_BRONZE);
        text_wrap(tip, r.x + FS(8), r.y + FS(6), FS(14), maxw, C_TEXT, true);
        tip[0] = '\0';
    }
    SetMouseCursor(want_pointer ? MOUSE_CURSOR_POINTING_HAND : MOUSE_CURSOR_DEFAULT);
    want_pointer = false;
}

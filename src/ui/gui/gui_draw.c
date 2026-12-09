/* gui_draw.c - theme colours, widgets and layout */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

const Color C_BG = {13, 17, 27, 255};
const Color C_BG2 = {20, 27, 41, 255};
const Color C_PANEL = {24, 31, 46, 240};
const Color C_PANEL2 = {33, 42, 61, 255};
const Color C_EDGE = {52, 64, 89, 255};
const Color C_TEXT = {230, 233, 239, 255};
const Color C_DIM = {150, 160, 180, 255};
const Color C_FAINT = {92, 103, 126, 255};
const Color C_GOLD = {242, 193, 78, 255};
const Color C_RED = {229, 83, 75, 255};
const Color C_GREEN = {87, 193, 123, 255};
const Color C_CYAN = {76, 195, 217, 255};
const Color C_MAGENTA = {198, 120, 221, 255};
const Color C_BLUE = {76, 139, 245, 255};

static const Color pcol[8] = {
    {235, 87, 87, 255},   /* A red */
    {80, 200, 120, 255},  /* B green */
    {242, 193, 78, 255},  /* C yellow */
    {86, 148, 255, 255},  /* D blue */
    {200, 120, 230, 255}, /* E purple */
    {70, 205, 220, 255},  /* F cyan */
    {226, 230, 238, 255}, /* G white */
    {245, 140, 70, 255},  /* H orange */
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
    if (r < 0 || r >= g.s.map.n || g.s.map.w <= 0)
        snprintf(out, 8, "?");
    else
        snprintf(out, 8, "%c%d", 'a' + r % g.s.map.w, r / g.s.map.w + 1);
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
    int cells = g.s.map.w > g.s.map.h ? g.s.map.w : g.s.map.h;
    if (cells <= 0)
        cells = 7;
    float label = FS(20);
    g.cell = floorf((mapsize - label) / (float)cells);
    float mw = g.cell * (float)(g.s.map.w > 0 ? g.s.map.w : 7), mh = g.cell * (float)(g.s.map.h > 0 ? g.s.map.h : 7);
    g.map = (Rectangle){pad + label, top + label + (avail_h - mh - label) / 2, mw, mh};
    float sx = g.map.x + mw + pad * 1.5f;
    float sw = W - sx - pad;
    float log_h = fmaxf(FS(150), avail_h * 0.30f);
    g.side = (Rectangle){sx, top, sw, avail_h - log_h - pad * 0.6f};
    g.log = (Rectangle){sx, g.side.y + g.side.height + pad * 0.6f, sw, log_h};
}

void draw_background(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    DrawRectangleGradientV(0, 0, (int)W, (int)H, C_BG2, C_BG);
    /* a slow drifting grid, like a war-room table */
    float step = FS(48), off = fmodf((float)g.now * FS(4), step);
    Color line = {255, 255, 255, 7};
    for (float x = -step + off; x < W; x += step)
        DrawLineV((Vector2){x, 0}, (Vector2){x, H}, line);
    for (float y = -step + off; y < H; y += step)
        DrawLineV((Vector2){0, y}, (Vector2){W, y}, line);
}

void panel(Rectangle r, Color fill)
{
    DrawRectangleRounded(r, FS(10) / fminf(r.width, r.height) * 2, 8, fill);
    DrawRectangleRoundedLinesEx(r, FS(10) / fminf(r.width, r.height) * 2, 8, 1.0f, Fade(C_EDGE, 0.8f));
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
        DrawRectangleRounded(r, 0.2f, 6, (Color){10, 13, 20, 235});
        DrawRectangleRoundedLinesEx(r, 0.2f, 6, 1, C_EDGE);
        text_wrap(tip, r.x + FS(8), r.y + FS(6), FS(14), maxw, C_TEXT, true);
        tip[0] = '\0';
    }
    SetMouseCursor(want_pointer ? MOUSE_CURSOR_POINTING_HAND : MOUSE_CURSOR_DEFAULT);
    want_pointer = false;
}

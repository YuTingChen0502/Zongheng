/* gui_font.c - one CJK font for the whole window
 *
 * raylib bakes a font into a texture atlas at one pixel size for a fixed set of codepoints.
 * Drawing that atlas scaled smears the strokes (shrunk) or blurs them (enlarged), which is
 * very visible on thin CJK glyphs, so text is drawn from an atlas baked at exactly the pixel
 * size it lands on the screen: the requested size in window points times the display scale
 * (2 on Retina, 1 on most external monitors, re-read every frame so moving the window
 * between them works). Sizes and positions are snapped to whole device pixels, so every
 * glyph is copied 1:1.
 *
 * Atlases are made on first use and cached (least recently used goes first). CJK has far
 * too many characters to bake them all, so an atlas holds ASCII, the interface's own
 * strings (glyphs.h) and every character drawn so far; a string with a character its atlas
 * lacks rebuilds that atlas before it is drawn. Atlases for large sizes (titles, the clock)
 * hold only what has been drawn at that size, to keep them small.
 *
 * Fonts come from --font, $ZH_FONT, or a list of well-known system paths. Most system CJK
 * fonts are collections (.ttc), which raylib's loader does not read: for those the first
 * face's table directory is moved to the front of the file. Table offsets in a collection
 * are counted from the start of the file, so the face then reads as a plain .ttf.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glyphs.h"
#include "gui.h"

#include "rlgl.h"

#define MAX_ATLAS 32
#define BIG_PX 72 /* atlases above this many pixels hold only the glyphs drawn at their size */

typedef struct {
    int px; /* 0: free slot */
    Font f;
    uint64_t used; /* frame last drawn from */
    uint8_t have[0x10000 / 8];
} Atlas;

static Atlas atlas[MAX_ATLAS];
static bool have_font;
static unsigned char *data;
static int data_len;
static char ext[8] = ".ttf";
static uint8_t seen[0x10000 / 8]; /* every codepoint drawn so far, plus ASCII and glyphs.h */
static float dpi = 1;
static uint64_t frame = 1;

static bool bit(const uint8_t *set, int cp) { return set[cp >> 3] >> (cp & 7) & 1; }
static void set_bit(uint8_t *set, int cp) { set[cp >> 3] |= (uint8_t)(1 << (cp & 7)); }

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const unsigned char *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* A .ttc: make face 0 readable as a single font in place. */
static bool flatten_ttc(unsigned char *d, int len)
{
    if (len < 16 || memcmp(d, "ttcf", 4) != 0)
        return true;
    uint32_t off = be32(d + 12);
    if (off + 12 > (uint32_t)len)
        return false;
    uint32_t dir = 12 + 16u * be16(d + off + 4);
    if (off + dir > (uint32_t)len)
        return false;
    memmove(d, d + off, dir);
    return true;
}

static bool load_file(const char *path)
{
    if (!path || !FileExists(path))
        return false;
    int len = 0;
    unsigned char *d = LoadFileData(path, &len);
    if (!d || len <= 0)
        return false;
    if (!flatten_ttc(d, len)) {
        UnloadFileData(d);
        return false;
    }
    const char *e = GetFileExtension(path);
    snprintf(ext, sizeof ext, "%s", e && (TextIsEqual(e, ".otf") || TextIsEqual(e, ".OTF")) ? ".otf" : ".ttf");
    data = d;
    data_len = len;
    return true;
}

/* Bake an atlas with every codepoint in set; false (and the old atlas kept) if that fails. */
static bool bake(Atlas *a, int px, const uint8_t *set)
{
    int n = 0;
    for (int cp = 0; cp < 0x10000; cp++)
        n += bit(set, cp);
    int *cps = malloc((size_t)n * sizeof *cps);
    if (!cps)
        return false;
    n = 0;
    for (int cp = 0; cp < 0x10000; cp++)
        if (bit(set, cp))
            cps[n++] = cp;
    Font f = LoadFontFromMemory(ext, data, data_len, px, cps, n);
    free(cps);
    if (f.texture.id == 0 || f.glyphCount == 0)
        return false;
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    if (a->px) {
        rlDrawRenderBatchActive(); /* text already queued this frame may still use the old texture */
        UnloadFont(a->f);
    }
    a->px = px;
    a->f = f;
    memcpy(a->have, set, sizeof a->have);
    return true;
}

static void note_into(uint8_t *set, const char *s)
{
    while (*s) {
        int len = 0;
        int cp = GetCodepointNext(s, &len);
        s += len > 0 ? len : 1;
        if (cp > 0 && cp < 0x10000)
            set_bit(set, cp);
    }
}

static bool covers(const uint8_t *set, const char *s)
{
    while (*s) {
        int len = 0;
        int cp = GetCodepointNext(s, &len);
        s += len > 0 ? len : 1;
        if (cp > 0 && cp < 0x10000 && !bit(set, cp))
            return false;
    }
    return true;
}

static int px_of(float size)
{
    int px = (int)lroundf(size * dpi);
    return px < 4 ? 4 : px > 512 ? 512 : px;
}

/* The font to draw s at size points with: baked at exactly that many device pixels, s included. */
static Font *font_for(float size, const char *s)
{
    static Font fallback;
    if (!have_font) {
        fallback = GetFontDefault();
        return &fallback;
    }
    int px = px_of(size);
    Atlas *a = NULL, *slot = NULL;
    for (int i = 0; i < MAX_ATLAS && !a; i++) {
        if (atlas[i].px == px)
            a = &atlas[i];
        else if (!slot || (slot->px && (!atlas[i].px || atlas[i].used < slot->used)))
            slot = &atlas[i];
    }
    if (!a || !covers(a->have, s)) {
        static uint8_t set[0x10000 / 8];
        if (a)
            memcpy(set, a->have, sizeof set);
        else
            memset(set, 0, sizeof set);
        for (int cp = 32; cp < 127; cp++)
            set_bit(set, cp);
        note_into(set, s);
        if (px <= BIG_PX)
            for (size_t i = 0; i < sizeof set; i++)
                set[i] |= seen[i];
        Atlas *target = a ? a : slot;
        if (!bake(target, px, set) && !a) {
            /* could not make it: draw from the nearest atlas we have, scaled */
            for (int i = 0; i < MAX_ATLAS; i++)
                if (atlas[i].px && (!a || abs(atlas[i].px - px) < abs(a->px - px)))
                    a = &atlas[i];
            if (!a) {
                fallback = GetFontDefault();
                return &fallback;
            }
        } else {
            a = target;
        }
    }
    a->used = frame;
    return &a->f;
}

/* size snapped so that it maps to whole device pixels, and positions likewise */
static float snap_size(float size) { return (float)px_of(size) / dpi; }
static float snap_pos(float v) { return roundf(v * dpi) / dpi; }

static void read_dpi(void)
{
    Vector2 d = GetWindowScaleDPI();
    float s = fmaxf(d.x, d.y);
    dpi = s >= 0.5f && s <= 4.0f ? s : 1.0f;
}

bool font_init(const char *path)
{
    static const char *candidates[] = {
        /* macOS */
        "/System/Library/Fonts/PingFang.ttc",
        "/System/Library/Fonts/STHeiti Medium.ttc",
        "/System/Library/Fonts/Hiragino Sans GB.ttc",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        "/Library/Fonts/Arial Unicode.ttf",
        "/System/Library/Fonts/STHeiti Light.ttc",
        "/System/Library/Fonts/Supplemental/Songti.ttc",
        /* Linux */
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJKtc-Regular.otf",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
        "/usr/share/fonts/truetype/arphic/uming.ttc",
    };
    read_dpi();
    bool ok = load_file(path) || load_file(getenv("ZH_FONT"));
    for (size_t i = 0; !ok && i < sizeof candidates / sizeof candidates[0]; i++)
        ok = load_file(candidates[i]);
    if (!ok) {
        fprintf(stderr, "zh-gui: no CJK font found; pass --font FILE (a .ttf/.otf/.ttc with Chinese glyphs)\n");
        return false;
    }
    for (int cp = 32; cp < 127; cp++)
        set_bit(seen, cp);
    note_into(seen, GUI_GLYPHS);
    have_font = true;
    if (font_for(14, "") == NULL || !atlas[0].px) { /* try one bake now so a bad file shows up */
        fprintf(stderr, "zh-gui: the font could not be read; pass --font FILE\n");
        have_font = false;
        return false;
    }
    return true;
}

void font_free(void)
{
    for (int i = 0; i < MAX_ATLAS; i++)
        if (atlas[i].px)
            UnloadFont(atlas[i].f);
    memset(atlas, 0, sizeof atlas);
    have_font = false;
    if (data)
        UnloadFileData(data);
    data = NULL;
}

void font_note(const char *s)
{
    if (data && s)
        note_into(seen, s);
}

void font_frame_end(void)
{
    frame++;
    read_dpi();
}

/* ---------- drawing ---------- */

static float cp_width(const Font *f, int cp, float size)
{
    int i = GetGlyphIndex(*f, cp);
    float adv = (float)f->glyphs[i].advanceX;
    if (adv == 0)
        adv = f->recs[i].width;
    return adv * size / (float)f->baseSize;
}

Vector2 text_size(const char *s, float size)
{
    font_note(s);
    size = snap_size(size);
    return MeasureTextEx(*font_for(size, s), s, size, 0);
}

void text(const char *s, float x, float y, float size, Color c)
{
    font_note(s);
    size = snap_size(size);
    DrawTextEx(*font_for(size, s), s, (Vector2){snap_pos(x), snap_pos(y)}, size, 0, c);
}

void text_center(const char *s, Rectangle r, float size, Color c)
{
    Vector2 m = text_size(s, size);
    text(s, r.x + (r.width - m.x) / 2, r.y + (r.height - m.y) / 2, size, c);
}

void text_right(const char *s, float right, float y, float size, Color c)
{
    Vector2 m = text_size(s, size);
    text(s, right - m.x, y, size, c);
}

float text_fit(const char *s, float x, float y, float size, float maxw, Color c)
{
    Vector2 m = text_size(s, size);
    if (m.x <= maxw) {
        text(s, x, y, size, c);
        return m.x;
    }
    font_note("…");
    float sz = snap_size(size);
    const Font *f = font_for(sz, s);
    f = font_for(sz, "…");
    float ell = cp_width(f, 0x2026, sz), w = 0;
    char buf[UI_LOG_LEN * 2];
    size_t n = 0;
    const char *p = s;
    while (*p && n < sizeof buf - 8) {
        int len = 0;
        int cp = GetCodepointNext(p, &len);
        if (len <= 0)
            break;
        float cw = cp_width(f, cp, sz);
        if (w + cw + ell > maxw)
            break;
        memcpy(buf + n, p, (size_t)len);
        n += (size_t)len;
        w += cw;
        p += len;
    }
    memcpy(buf + n, "…", sizeof "…");
    text(buf, x, y, size, c);
    return w + ell;
}

float text_wrap(const char *s, float x, float y, float size, float maxw, Color c, bool draw)
{
    font_note(s);
    float sz = snap_size(size), line_h = size * 1.25f, w = 0, yy = y;
    const Font *f = font_for(sz, s);
    char buf[1024];
    size_t n = 0, last_space = 0;
    const char *p = s;
    while (*p) {
        int len = 0;
        int cp = GetCodepointNext(p, &len);
        if (len <= 0)
            break;
        if (cp == '\n' || (w + cp_width(f, cp, sz) > maxw && n > 0)) {
            size_t cut = n;
            const char *resume = p;
            if (cp != '\n' && last_space > 0 && cp < 128) { /* break latin text at the last space */
                cut = last_space;
                resume = p - (n - last_space);
            }
            buf[cut] = '\0';
            if (draw)
                text(buf, x, yy, size, c);
            yy += line_h;
            n = 0;
            w = 0;
            last_space = 0;
            p = cp == '\n' ? p + len : resume;
            while (*p == ' ')
                p++;
            continue;
        }
        if (n + (size_t)len >= sizeof buf - 1)
            break;
        if (cp == ' ')
            last_space = n;
        memcpy(buf + n, p, (size_t)len);
        n += (size_t)len;
        w += cp_width(f, cp, sz);
        p += len;
    }
    if (n > 0) {
        buf[n] = '\0';
        if (draw)
            text(buf, x, yy, size, c);
        yy += line_h;
    }
    return yy - y;
}

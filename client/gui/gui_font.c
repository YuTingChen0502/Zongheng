/* gui_font.c - one CJK font for the whole window
 *
 * raylib bakes a font into a texture atlas for a fixed set of codepoints, and CJK has far
 * too many to bake them all. So the atlas starts with ASCII plus the interface's own
 * strings (glyphs.h) and grows: every string drawn is scanned, codepoints the atlas lacks
 * are noted, and at the end of the frame the atlas is rebuilt with them (player names and
 * line messages bring new characters now and then). Missing glyphs draw as '?' for that
 * one frame.
 *
 * Fonts come from --font, $ZH_FONT, or a list of well-known system paths. Most system CJK
 * fonts are collections (.ttc), which raylib's loader does not read: for those the first
 * face's table directory is moved to the front of the file. Table offsets in a collection
 * are counted from the start of the file, so the face then reads as a plain .ttf.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "glyphs.h"
#include "gui.h"

#define BASE_SIZE 48 /* atlas pixel size; text is drawn scaled from it with trilinear filtering */

static Font font;
static bool have_font;
static unsigned char *data;
static int data_len;
static char ext[8] = ".ttf";
static uint8_t in_atlas[0x10000 / 8], wanted[0x10000 / 8];
static bool pending;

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

static void build(void)
{
    int n = 0;
    for (int cp = 0; cp < 0x10000; cp++)
        n += bit(wanted, cp);
    int *cps = malloc((size_t)n * sizeof *cps);
    if (!cps)
        return;
    n = 0;
    for (int cp = 0; cp < 0x10000; cp++)
        if (bit(wanted, cp))
            cps[n++] = cp;
    Font f = LoadFontFromMemory(ext, data, data_len, BASE_SIZE, cps, n);
    free(cps);
    if (f.texture.id == 0 || f.glyphCount == 0)
        return; /* keep the old atlas */
    GenTextureMipmaps(&f.texture);
    SetTextureFilter(f.texture, TEXTURE_FILTER_TRILINEAR);
    if (have_font)
        UnloadFont(font);
    font = f;
    have_font = true;
    memcpy(in_atlas, wanted, sizeof in_atlas);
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
    bool ok = load_file(path) || load_file(getenv("ZH_FONT"));
    for (size_t i = 0; !ok && i < sizeof candidates / sizeof candidates[0]; i++)
        ok = load_file(candidates[i]);
    if (!ok) {
        fprintf(stderr, "zh-gui: no CJK font found; pass --font FILE (a .ttf/.otf/.ttc with Chinese glyphs)\n");
        font = GetFontDefault();
        return false;
    }
    for (int cp = 32; cp < 127; cp++)
        set_bit(wanted, cp);
    font_note(GUI_GLYPHS);
    build();
    pending = false;
    if (!have_font) {
        fprintf(stderr, "zh-gui: the font could not be read; pass --font FILE\n");
        font = GetFontDefault();
        return false;
    }
    return true;
}

void font_free(void)
{
    if (have_font)
        UnloadFont(font);
    have_font = false;
    if (data)
        UnloadFileData(data);
    data = NULL;
}

void font_note(const char *s)
{
    if (!data || !s)
        return;
    while (*s) {
        int len = 0;
        int cp = GetCodepointNext(s, &len);
        s += len > 0 ? len : 1;
        if (cp > 0 && cp < 0x10000 && !bit(in_atlas, cp) && !bit(wanted, cp)) {
            set_bit(wanted, cp);
            pending = true;
        }
    }
}

void font_frame_end(void)
{
    if (pending && data) {
        build();
        pending = false;
    }
}

/* ---------- drawing ---------- */

static float cp_width(int cp, float scale)
{
    int i = GetGlyphIndex(font, cp);
    float adv = (float)font.glyphs[i].advanceX;
    if (adv == 0)
        adv = font.recs[i].width;
    return adv * scale;
}

Vector2 text_size(const char *s, float size)
{
    font_note(s);
    return MeasureTextEx(font, s, size, 0);
}

void text(const char *s, float x, float y, float size, Color c)
{
    font_note(s);
    DrawTextEx(font, s, (Vector2){(float)(int)x, (float)(int)y}, size, 0, c);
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
    font_note(s);
    Vector2 m = MeasureTextEx(font, s, size, 0);
    if (m.x <= maxw) {
        text(s, x, y, size, c);
        return m.x;
    }
    float scale = size / (float)font.baseSize;
    float ell = cp_width(0x2026, scale), w = 0;
    font_note("…");
    char buf[UI_LOG_LEN * 2];
    size_t n = 0;
    const char *p = s;
    while (*p && n < sizeof buf - 8) {
        int len = 0;
        int cp = GetCodepointNext(p, &len);
        if (len <= 0)
            break;
        float cw = cp_width(cp, scale);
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
    float scale = size / (float)font.baseSize, line_h = size * 1.25f, w = 0, yy = y;
    char buf[1024];
    size_t n = 0, last_space = 0;
    const char *p = s;
    while (*p) {
        int len = 0;
        int cp = GetCodepointNext(p, &len);
        if (len <= 0)
            break;
        if (cp == '\n' || (w + cp_width(cp, scale) > maxw && n > 0)) {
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
        w += cp_width(cp, scale);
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

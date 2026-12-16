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
    bool serif; /* baked from the serif face */
    Font f;
    uint64_t used; /* frame last drawn from */
    uint8_t have[0x10000 / 8];
} Atlas;

static Atlas atlas[MAX_ATLAS];
static bool have_font;
static unsigned char *data_sans, *data_serif, *data;
static int data_sans_len, data_serif_len, data_len;
static char ext_sans[8] = ".ttf", ext_serif[8] = ".ttf", ext[8] = ".ttf";
static bool custom_font;
static bool using_serif;
static int face_pick = FACE_THEME; /* font_face(): which face text() draws with */
static uint8_t seen[0x10000 / 8]; /* every codepoint drawn so far, plus ASCII and glyphs.h */
static float dpi = 1;
static uint64_t frame = 1;

static bool bit(const uint8_t *set, int cp) { return set[cp >> 3] >> (cp & 7) & 1; }
static void set_bit(uint8_t *set, int cp) { set[cp >> 3] |= (uint8_t)(1 << (cp & 7)); }

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const unsigned char *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* Check if a codepoint exists in a TrueType face's cmap table (format 4 or 12). */
static bool cmap_has_cp(const unsigned char *d, uint32_t len, uint32_t cmap_off, uint32_t cp)
{
    if (cmap_off + 4 > len)
        return false;
    uint16_t nsub = be16(d + cmap_off + 2);
    if (cmap_off + 4 + (uint32_t)nsub * 8 > len)
        return false;
    for (uint16_t i = 0; i < nsub; i++) {
        uint32_t rec = cmap_off + 4 + (uint32_t)i * 8;
        uint16_t pid = be16(d + rec);
        uint16_t eid = be16(d + rec + 2);
        uint32_t suboff = be32(d + rec + 4);
        if (!((pid == 3 && (eid == 1 || eid == 10)) || (pid == 0 && (eid == 3 || eid == 4))))
            continue;
        uint32_t so = cmap_off + suboff;
        if (so + 4 > len)
            continue;
        uint16_t fmt = be16(d + so);
        if (fmt == 4 && cp < 0x10000 && so + 14 <= len) {
            uint16_t seg_x2 = be16(d + so + 6);
            uint16_t segs = seg_x2 / 2;
            uint32_t end_off = so + 14;
            uint32_t start_off = end_off + seg_x2 + 2;
            uint32_t delta_off = start_off + seg_x2;
            uint32_t ro_off = delta_off + seg_x2;
            if (ro_off + seg_x2 > len)
                continue;
            for (uint16_t s = 0; s < segs; s++) {
                uint16_t ec = be16(d + end_off + (uint32_t)s * 2);
                if (cp > ec)
                    continue;
                uint16_t sc = be16(d + start_off + (uint32_t)s * 2);
                if (cp < sc)
                    break;
                uint16_t ro = be16(d + ro_off + (uint32_t)s * 2);
                int16_t delta = (int16_t)be16(d + delta_off + (uint32_t)s * 2);
                uint16_t gid = 0;
                if (ro == 0) {
                    gid = (uint16_t)((cp + (uint32_t)(int32_t)delta) & 0xFFFFu);
                } else {
                    uint32_t addr = ro_off + (uint32_t)s * 2 + ro + (cp - sc) * 2;
                    if (addr + 2 <= len) {
                        gid = be16(d + addr);
                        if (gid != 0)
                            gid = (uint16_t)((gid + (uint32_t)(int32_t)delta) & 0xFFFFu);
                    }
                }
                if (gid != 0)
                    return true;
                break;
            }
        } else if (fmt == 12 && so + 16 <= len) {
            uint32_t ngroups = be32(d + so + 12);
            if (so + 16 + ngroups * 12 > len)
                continue;
            uint32_t lo = 0, hi = ngroups;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2;
                uint32_t gpos = so + 16 + mid * 12;
                uint32_t sc = be32(d + gpos);
                uint32_t ec = be32(d + gpos + 4);
                if (cp < sc)
                    hi = mid;
                else if (cp > ec)
                    lo = mid + 1;
                else
                    return true;
            }
        }
    }
    return false;
}

static void read_face_name(const unsigned char *d, uint32_t len, uint32_t name_off, char out[96])
{
    out[0] = '\0';
    if (name_off + 6 > len)
        return;
    uint16_t cnt = be16(d + name_off + 2);
    uint16_t stroff = be16(d + name_off + 4);
    if (name_off + 6 + (uint32_t)cnt * 12 > len)
        return;
    for (uint16_t i = 0; i < cnt; i++) {
        uint32_t r = name_off + 6 + (uint32_t)i * 12;
        uint16_t pid = be16(d + r);
        uint16_t eid = be16(d + r + 2);
        uint16_t lid = be16(d + r + 4);
        uint16_t nid = be16(d + r + 6);
        uint16_t slen = be16(d + r + 8);
        uint16_t soff = be16(d + r + 10);
        if (nid != 4 && nid != 1)
            continue;
        uint32_t pos = name_off + stroff + soff;
        if (pos + slen > len)
            continue;
        if (pid == 3 && eid == 1 && lid == 0x0409) {
            size_t k = 0;
            for (uint16_t j = 0; j + 1 < slen && k < 95; j += 2) {
                uint16_t ch = be16(d + pos + j);
                out[k++] = (ch >= 32 && ch < 127) ? (char)ch : ' ';
            }
            out[k] = '\0';
            if (nid == 4)
                return;
        } else if (pid == 1 && lid == 0 && out[0] == '\0') {
            size_t k = slen < 95 ? slen : 95;
            memcpy(out, d + pos, k);
            out[k] = '\0';
        }
    }
}

/* A .ttc: pick the best Traditional-Chinese / full-coverage face and make it readable as a single .ttf. */
static bool flatten_ttc(unsigned char *d, int len)
{
    if (len < 16 || memcmp(d, "ttcf", 4) != 0)
        return true;
    uint32_t ulen = (uint32_t)len;
    uint32_t nfaces = be32(d + 8);
    if (nfaces == 0 || 12u + nfaces * 4u > ulen)
        return false;

    uint32_t best_off = 0, best_dir = 0;
    int best_score = -1;

    for (uint32_t f = 0; f < nfaces; f++) {
        uint32_t off = be32(d + 12u + f * 4u);
        if (off + 12u > ulen)
            continue;
        uint16_t nt = be16(d + off + 4u);
        uint32_t dir = 12u + 16u * (uint32_t)nt;
        if (off + dir > ulen)
            continue;

        uint32_t cmap_off = 0, name_off = 0, min_toff = ulen;
        for (uint16_t t = 0; t < nt; t++) {
            uint32_t tp = off + 12u + (uint32_t)t * 16u;
            uint32_t toff = be32(d + tp + 8u);
            if (toff < min_toff)
                min_toff = toff;
            if (memcmp(d + tp, "cmap", 4) == 0)
                cmap_off = toff;
            else if (memcmp(d + tp, "name", 4) == 0)
                name_off = toff;
        }
        if (dir > min_toff)
            continue;

        /* count how many glyphs from GUI_GLYPHS this face covers */
        int covered = 0;
        if (cmap_off > 0) {
            const char *p = GUI_GLYPHS;
            while (*p) {
                int clen = 0;
                int cp = GetCodepointNext(p, &clen);
                p += clen > 0 ? clen : 1;
                if (cp > 0 && cmap_has_cp(d, ulen, cmap_off, (uint32_t)cp))
                    covered++;
            }
        }

        char fname[96];
        read_face_name(d, ulen, name_off, fname);
        int bonus = 0;
        if (strstr(fname, "TC") || strstr(fname, "Traditional") || strstr(fname, "TW"))
            bonus += 50;
        else if (strstr(fname, "HK"))
            bonus += 35;
        if (strstr(fname, "Regular"))
            bonus += 25;
        else if (strstr(fname, "Medium"))
            bonus += 15;
        else if (strstr(fname, "Bold"))
            bonus += 8;
        else if (strstr(fname, "Light"))
            bonus += 5;
        if (strstr(fname, "Black") || strstr(fname, "Ultra") || strstr(fname, "Thin"))
            bonus -= 10;

        int score = covered * 100 + bonus;
        if (score > best_score) {
            best_score = score;
            best_off = off;
            best_dir = dir;
        }
    }

    if (best_dir == 0)
        return false;
    memmove(d, d + best_off, best_dir);
    return true;
}

static bool load_file_into(const char *path, unsigned char **out_data, int *out_len, char out_ext[8])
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
    snprintf(out_ext, 8, "%s", e && (TextIsEqual(e, ".otf") || TextIsEqual(e, ".OTF")) ? ".otf" : ".ttf");
    *out_data = d;
    *out_len = len;
    return true;
}

static void clear_atlases(void)
{
    for (int i = 0; i < MAX_ATLAS; i++)
        if (atlas[i].px)
            UnloadFont(atlas[i].f);
    memset(atlas, 0, sizeof atlas);
}

/* Bake an atlas with every codepoint in set; false (and the old atlas kept) if that fails. */
static bool want_serif(void)
{
    if (face_pick == FACE_SANS || (face_pick == FACE_SERIF && !data_serif))
        return false;
    if (face_pick == FACE_SERIF)
        return true;
    return using_serif;
}

static bool bake(Atlas *a, int px, const uint8_t *set)
{
    bool serif = want_serif();
    const unsigned char *d = serif ? data_serif : data_sans;
    int dlen = serif ? data_serif_len : data_sans_len;
    const char *e = serif ? ext_serif : ext_sans;
    if (!d) {
        d = data;
        dlen = data_len;
        e = ext;
    }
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
    Font f = LoadFontFromMemory(e, d, dlen, px, cps, n);
    free(cps);
    if (f.texture.id == 0 || f.glyphCount == 0)
        return false;
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    if (a->px) {
        rlDrawRenderBatchActive(); /* text already queued this frame may still use the old texture */
        UnloadFont(a->f);
    }
    a->px = px;
    a->serif = serif;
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
        if (cp >= 32 && cp < 0x10000)
            set_bit(set, cp);
    }
}

static bool covers(const uint8_t *set, const char *s)
{
    while (*s) {
        int len = 0;
        int cp = GetCodepointNext(s, &len);
        s += len > 0 ? len : 1;
        if (cp >= 32 && cp < 0x10000 && !bit(set, cp))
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
    bool serif = want_serif();
    Atlas *a = NULL, *slot = NULL;
    for (int i = 0; i < MAX_ATLAS && !a; i++) {
        if (atlas[i].px == px && atlas[i].serif == serif)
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
    static const char *sans_candidates[] = {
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
    static const char *serif_candidates[] = {
        /* macOS Songti / Ming / Kaiti */
        "/System/Library/Fonts/Supplemental/Songti.ttc",
        "/Library/Fonts/Songti.ttc",
        "/System/Library/Fonts/STSong.ttf",
        "/System/Library/Fonts/Supplemental/Kaiti.ttc",
        "/System/Library/Fonts/Supplemental/AppleMyungjo.ttf",
        /* Linux */
        "/usr/share/fonts/opentype/noto/NotoSerifCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSerifCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSerifCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSerifCJKtc-Regular.otf",
        "/usr/share/fonts/truetype/arphic/uming.ttc",
        "/usr/share/fonts/truetype/arphic/ukai.ttc",
    };
    read_dpi();
    custom_font = load_file_into(path, &data_sans, &data_sans_len, ext_sans) ||
                  load_file_into(getenv("ZH_FONT"), &data_sans, &data_sans_len, ext_sans);
    bool ok = custom_font;
    for (size_t i = 0; !ok && i < sizeof sans_candidates / sizeof sans_candidates[0]; i++)
        ok = load_file_into(sans_candidates[i], &data_sans, &data_sans_len, ext_sans);
    if (!custom_font) {
        for (size_t i = 0; !data_serif && i < sizeof serif_candidates / sizeof serif_candidates[0]; i++)
            load_file_into(serif_candidates[i], &data_serif, &data_serif_len, ext_serif);
    }
    if (!ok && data_serif) {
        data_sans = data_serif;
        data_sans_len = data_serif_len;
        memcpy(ext_sans, ext_serif, sizeof ext_sans);
        data_serif = NULL;
        data_serif_len = 0;
        ok = true;
    }
    if (!ok) {
        fprintf(stderr, "zh-gui: no CJK font found; pass --font FILE (a .ttf/.otf/.ttc with Chinese glyphs)\n");
        return false;
    }
    data = data_sans;
    data_len = data_sans_len;
    memcpy(ext, ext_sans, sizeof ext);
    using_serif = false;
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

/* Which face text() uses from now on: the theme's (FACE_THEME), or sans / serif whatever the theme.
 * Both faces keep their own atlases, so switching back and forth every frame costs nothing. */
void font_face(int face) { face_pick = face; }

void font_set_serif(bool serif)
{
    if (!have_font || custom_font || !data_serif)
        return;
    if (serif == using_serif)
        return;
    using_serif = serif;
    if (serif) {
        data = data_serif;
        data_len = data_serif_len;
        memcpy(ext, ext_serif, sizeof ext);
    } else {
        data = data_sans;
        data_len = data_sans_len;
        memcpy(ext, ext_sans, sizeof ext);
    }
    rlDrawRenderBatchActive();
    clear_atlases();
}

void font_free(void)
{
    clear_atlases();
    have_font = false;
    if (data_sans)
        UnloadFileData(data_sans);
    if (data_serif)
        UnloadFileData(data_serif);
    data_sans = data_serif = data = NULL;
    data_sans_len = data_serif_len = data_len = 0;
    using_serif = false;
    custom_font = false;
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

/* s rendered once into a CPU image (white, coverage in alpha) at px pixels, from the serif face if there
 * is one: for text painted into textures, such as place names on the map's ground. Unload with UnloadImage;
 * an empty image (data NULL) if no font is loaded. */
Image font_text_image(const char *s, int px)
{
    const unsigned char *d = data_serif ? data_serif : data_sans ? data_sans : data;
    int dlen = data_serif ? data_serif_len : data_sans ? data_sans_len : data_len;
    const char *e = data_serif ? ext_serif : data_sans ? ext_sans : ext;
    if (!have_font || !d || !s || !*s)
        return (Image){0};
    int n = 0;
    int *cps = LoadCodepoints(s, &n);
    if (!cps || n == 0)
        return (Image){0};
    Font f = LoadFontFromMemory(e, d, dlen, px, cps, n);
    UnloadCodepoints(cps);
    if (f.glyphCount == 0)
        return (Image){0};
    Image im = ImageTextEx(f, s, (float)px, 0.0f, WHITE);
    UnloadFont(f);
    return im;
}

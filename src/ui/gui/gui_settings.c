/* gui_settings.c - player settings: kept in a file between runs, and the settings page
 *
 * The file is $XDG_CONFIG_HOME/zongheng/gui.ini (or ~/.config/zongheng/gui.ini), one key=value
 * per line. Unknown keys are ignored and a missing or broken file just means the defaults.
 * The same page is drawn from the main menu and from the in-match pause menu (Esc).
 */
#include <errno.h>
#include <stdarg.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gui.h"

GuiConfig cfg = {
    .name = "",
    .server = "127.0.0.1:7700",
    .volume = 80,
    .win = 0,
    .theme = -1,
    .quality = QUALITY_AUTO,
    .host_seats = 4,
    .host_standard = false,
    .host_intro = true,
    .host_port = 7700,
};

static const int win_w[] = {1280, 1600, 1920}, win_h[] = {800, 1000, 1080};
#define NWIN ((int)(sizeof win_w / sizeof win_w[0]))

static bool config_path(char *out, size_t cap, bool make_dir)
{
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char dir[512];
    if (xdg && xdg[0])
        snprintf(dir, sizeof dir, "%s/zongheng", xdg);
    else if (home && home[0])
        snprintf(dir, sizeof dir, "%s/.config/zongheng", home);
    else
        return false;
    if (make_dir) {
        char parent[512];
        snprintf(parent, sizeof parent, "%s", dir);
        char *slash = strrchr(parent, '/');
        if (slash) {
            *slash = '\0';
            mkdir(parent, 0755); /* ~/.config may not exist yet */
        }
        if (mkdir(dir, 0755) < 0 && errno != EEXIST)
            return false;
    }
    return snprintf(out, cap, "%s/gui.ini", dir) < (int)cap;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void config_load(void)
{
    char path[600];
    if (!config_path(path, sizeof path, false))
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "name") == 0 && strlen(v) <= NAME_LEN)
            snprintf(cfg.name, sizeof cfg.name, "%s", v);
        else if (strcmp(k, "server") == 0)
            snprintf(cfg.server, sizeof cfg.server, "%s", v);
        else if (strcmp(k, "volume") == 0)
            cfg.volume = clampi(atoi(v), 0, 100);
        else if (strcmp(k, "muted") == 0)
            g.muted = atoi(v) != 0;
        else if (strcmp(k, "fullscreen") == 0)
            cfg.fullscreen = atoi(v) != 0;
        else if (strcmp(k, "theme") == 0)
            cfg.theme = strcmp(v, "classic") == 0 ? THEME_CLASSIC : THEME_GUFENG;
        else if (strcmp(k, "window") == 0)
            cfg.win = clampi(atoi(v), 0, NWIN - 1);
        else if (strcmp(k, "quality") == 0)
            cfg.quality = strcmp(v, "high") == 0 ? QUALITY_HIGH : strcmp(v, "low") == 0 ? QUALITY_LOW : QUALITY_AUTO;
        else if (strcmp(k, "shake") == 0)
            cfg.shake = atoi(v) != 0;
        else if (strcmp(k, "host_seats") == 0)
            cfg.host_seats = clampi(atoi(v), 2, MAX_P);
        else if (strcmp(k, "host_standard") == 0)
            cfg.host_standard = atoi(v) != 0;
        else if (strcmp(k, "host_intro") == 0)
            cfg.host_intro = atoi(v) != 0;
        else if (strcmp(k, "host_map") == 0)
            cfg.host_map = clampi(atoi(v), 0, 5);
        else if (strcmp(k, "side_w") == 0)
            cfg.side_w = (float)atof(v) < 0 ? 0 : (float)atof(v);
        else if (strcmp(k, "host_port") == 0)
            cfg.host_port = clampi(atoi(v), 1024, 65535);
    }
    fclose(f);
}

void config_save(void)
{
    char path[600];
    if (!config_path(path, sizeof path, true))
        return;
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "name=%s\nserver=%s\nvolume=%d\nmuted=%d\nfullscreen=%d\nwindow=%d\ntheme=%s\n", cfg.name, cfg.server,
            cfg.volume, g.muted, cfg.fullscreen, cfg.win, g.theme == THEME_CLASSIC ? "classic" : "gufeng");
    fprintf(f, "host_seats=%d\nhost_standard=%d\nhost_map=%d\nhost_port=%d\n", cfg.host_seats, cfg.host_standard,
            cfg.host_map, cfg.host_port);
    fprintf(f, "host_intro=%d\n", cfg.host_intro);
    fprintf(f, "side_w=%.0f\n", cfg.side_w);
    static const char *const qname[] = {"auto", "high", "low"};
    fprintf(f, "quality=%s\n", qname[cfg.quality]);
    fprintf(f, "shake=%d\n", cfg.shake);
    fclose(f);
}

/* ---------- 畫質 ---------- */

static char renderer[128];
static TraceLogCallback prev_log;
static int prev_level = LOG_WARNING;

/* raylib names the GL renderer only in an INFO line while the window opens; catch it there and print the
 * rest as the default logger would at the level we normally run with */
static void catch_renderer(int level, const char *fmt, va_list ap)
{
    if (level == LOG_INFO && strstr(fmt, "Renderer:")) {
        va_list cp;
        va_copy(cp, ap);
        char line[160];
        vsnprintf(line, sizeof line, fmt, cp);
        va_end(cp);
        const char *v = strstr(line, "Renderer:") + strlen("Renderer:");
        while (*v == ' ')
            v++;
        snprintf(renderer, sizeof renderer, "%s", v);
    }
    if (level < prev_level)
        return;
    static const char *const tag[] = {"", "TRACE", "DEBUG", "INFO", "WARNING", "ERROR", "FATAL"};
    fprintf(stderr, "%s: ", level >= 0 && level <= LOG_FATAL ? tag[level] : "LOG");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

void gfx_detect_begin(void)
{
    prev_level = LOG_WARNING;
    SetTraceLogCallback(catch_renderer);
    SetTraceLogLevel(LOG_INFO);
}

void gfx_detect_end(void)
{
    SetTraceLogLevel(prev_level);
    SetTraceLogCallback(prev_log);
}

const char *gfx_renderer(void) { return renderer; }

bool gfx_software(void)
{
    static const char *const soft[] = {"llvmpipe", "softpipe", "swrast", "lavapipe", "SwiftShader", "Software Rasterizer", "GDI Generic"};
    for (size_t i = 0; i < sizeof soft / sizeof soft[0]; i++)
        if (strstr(renderer, soft[i]))
            return true;
    return false;
}

bool gfx_low(void)
{
    const char *e = getenv("ZH_QUALITY"); /* high | low: wins over the setting (tests, screenshots) */
    if (e && strcmp(e, "low") == 0)
        return true;
    if (e && strcmp(e, "high") == 0)
        return false;
    return cfg.quality == QUALITY_LOW || (cfg.quality == QUALITY_AUTO && gfx_software());
}

static void apply_window(void)
{
    bool full = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
    if (cfg.fullscreen != full)
        ToggleBorderlessWindowed();
    if (!cfg.fullscreen && (GetScreenWidth() != win_w[cfg.win] || GetScreenHeight() != win_h[cfg.win]))
        SetWindowSize(win_w[cfg.win], win_h[cfg.win]);
}

/* At start-up, once the window is open: size, full screen and volume as saved. */
void config_apply(void)
{
    if (cfg.theme >= 0 && !getenv("ZH_THEME")) /* ZH_THEME on the command line wins (screenshots, tests) */
        theme_set(cfg.theme);
    cfg.theme = g.theme;
    SetMasterVolume((float)cfg.volume / 100.0f);
    if (cfg.fullscreen || cfg.win != 0)
        apply_window();
}

void settings_toggle_fullscreen(void)
{
    cfg.fullscreen = !cfg.fullscreen;
    apply_window();
    config_save();
}

/* ---------- the page ---------- */

static int tab;
static int pfocus = -1; /* 玩家 page text fields: 0 name, 1 server */

bool settings_typing(void) { return tab == 2 && pfocus >= 0; }

/* One row: label on the left, the control from x2 on; returns the control's area. */
static Rectangle row(Rectangle a, float *y, const char *label, float h)
{
    text(label, a.x, *y + (h - FS(M_BODY)) / 2, FS(M_BODY), C_TEXT);
    Rectangle c = {a.x + FS(130), *y, a.width - FS(130), h};
    *y += h + FS(22);
    return c;
}

static void hint_at(float x, float y, const char *s) { text(s, x, y, FS(M_HINT), mhint()); }

/* A horizontal slider 0..100; returns true while it changes the value. */
static bool slider(Rectangle r, int *v)
{
    static bool held;
    bool reach = ui_live() || g.in_modal;
    Vector2 m = GetMousePosition();
    Rectangle hit = {r.x - FS(10), r.y, r.width + FS(20), r.height};
    if (reach && mouse_in(hit)) {
        g.mouse_taken = true;
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
            held = true;
    }
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        held = false;
    int old = *v;
    if (held)
        *v = clampi((int)lroundf((m.x - r.x) / r.width * 100.0f), 0, 100);
    float cy = r.y + r.height / 2;
    Color fill = theme_is_gufeng() ? C_SEAL : C_GOLD;
    DrawRectangleRounded((Rectangle){r.x, cy - FS(3), r.width, FS(6)}, 1, 6, Fade(C_TEXT, 0.15f));
    DrawRectangleRounded((Rectangle){r.x, cy - FS(3), r.width * (float)*v / 100.0f, FS(6)}, 1, 6, fill);
    Vector2 k = {r.x + r.width * (float)*v / 100.0f, cy};
    DrawCircleV(k, FS(11), fill);
    DrawCircleV(k, FS(5), theme_is_gufeng() ? (Color){252, 248, 240, 255} : C_DARK_TEXT);
    return *v != old;
}

static void page_display(Rectangle a)
{
    float y = a.y;
    static const char *styles[] = {"水墨（宣紙）", "玄銅（暗色）"};
    int cur = g.theme == THEME_GUFENG ? 0 : 1;
    Rectangle c = row(a, &y, "風格", FS(52));
    int pick = msegment((Rectangle){c.x, c.y, FS(320), c.height}, styles, 2, cur, true);
    if (pick != cur) {
        theme_set(pick == 0 ? THEME_GUFENG : THEME_CLASSIC);
        font_face(FACE_SANS); /* theme_set reset the faces; the menus draw in sans */
        cfg.theme = g.theme;
        config_save();
    }
    hint_at(c.x + FS(336), c.y + FS(16), "或按 T");

    c = row(a, &y, "全螢幕", FS(34));
    bool full = cfg.fullscreen;
    if (mswitch((Rectangle){c.x, c.y, FS(64), FS(34)}, &full))
        settings_toggle_fullscreen();
    hint_at(c.x + FS(140), c.y + FS(7), "F11 也可以切換");

    c = row(a, &y, "視窗大小", FS(52));
    static const char *sizes[] = {"1280 × 800", "1600 × 1000", "1920 × 1080"};
    int w = msegment((Rectangle){c.x, c.y, fminf(c.width, FS(480)), c.height}, sizes, NWIN, cfg.win, !cfg.fullscreen);
    if (w != cfg.win) {
        cfg.win = w;
        apply_window();
        config_save();
    }
    hint_at(c.x, y - FS(12), cfg.fullscreen ? "全螢幕時不能調整視窗大小。" : "也可以直接拖曳視窗邊框，畫面會跟著縮放。");

    y += FS(16);
    c = row(a, &y, "畫質", FS(52));
    static const char *levels[] = {"自動", "高畫質", "低畫質"};
    int q = msegment((Rectangle){c.x, c.y, fminf(c.width, FS(480)), c.height}, levels, 3, cfg.quality, true);
    if (q != cfg.quality) {
        cfg.quality = q;
        config_save();
    }
    char h[200];
    snprintf(h, sizeof h, "目前：%s%s · %d FPS", gfx_low() ? "低" : "高",
             cfg.quality != QUALITY_AUTO ? ""
             : gfx_software()            ? "（這台電腦用 CPU 畫圖，自動選低）"
                                         : "（有用到顯示卡，自動選高）",
             GetFPS());
    hint_at(c.x, y - FS(12), h);
    hint_at(c.x, y + FS(14), "低畫質：雲霧改成平面水墨、城池旗幟不飄動，畫面會順很多。");

    y += FS(56);
    c = row(a, &y, "畫面晃動", FS(34));
    if (mswitch((Rectangle){c.x, c.y, FS(64), FS(34)}, &cfg.shake))
        config_save();
    hint_at(c.x + FS(140), c.y + FS(7), "交戰、倒戈時地圖震一下");
}

static void page_audio(Rectangle a)
{
    float y = a.y;
    Rectangle c = row(a, &y, "音效", FS(34));
    bool on = !g.muted;
    if (mswitch((Rectangle){c.x, c.y, FS(64), FS(34)}, &on)) {
        g.muted = !on;
        config_save();
    }
    hint_at(c.x + FS(140), c.y + FS(7), "遊戲中按 S 也可以切換");

    c = row(a, &y, "音量", FS(44));
    Rectangle sl = {c.x + FS(10), c.y, FS(300), c.height};
    if (slider(sl, &cfg.volume))
        SetMasterVolume((float)cfg.volume / 100.0f);
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && mouse_in(sl)) {
        config_save();
        sfx_play(SFX_CAPTURE); /* a sample at the new volume */
    }
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", cfg.volume);
    text(pct, sl.x + sl.width + FS(24), c.y + (c.height - FS(M_BODY)) / 2, FS(M_BODY), C_TEXT);

    c = row(a, &y, "", FS(50));
    if (mbutton((Rectangle){c.x, c.y, FS(140), c.height}, "試聽", MB_SECONDARY, !g.muted))
        sfx_play(SFX_CAPTURE);
}

static void page_player(Rectangle a)
{
    static char name[NAME_LEN + 1], server[80];
    static bool filled;
    if (!filled || (pfocus < 0 && (strcmp(name, cfg.name) != 0 || strcmp(server, cfg.server) != 0))) {
        snprintf(name, sizeof name, "%s", cfg.name);
        snprintf(server, sizeof server, "%s", cfg.server);
        filled = true;
    }
    if (IsKeyPressed(KEY_TAB))
        pfocus = pfocus == 0 ? 1 : 0;
    if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_ENTER))
        pfocus = -1;
    float w = fminf(a.width, FS(480));
    float y = a.y + FS(M_LABEL + 10);
    text_field((Rectangle){a.x, y, w, FS(56)}, "預設名字（最多 16 個位元組）", name, sizeof name, &pfocus, 0, false);
    y += FS(56 + 34 + M_LABEL);
    text_field((Rectangle){a.x, y, w, FS(56)}, "上次加入的房主位址", server, sizeof server, &pfocus, 1, true);
    if (strcmp(name, cfg.name) != 0 || strcmp(server, cfg.server) != 0) {
        snprintf(cfg.name, sizeof cfg.name, "%s", name);
        snprintf(cfg.server, sizeof cfg.server, "%s", server);
        config_save();
    }
    hint_at(a.x, y + FS(70), "改了就會存檔；在「開始遊戲」輸入的也會記住。");
}

static void page_keys(Rectangle a)
{
    static const char *rows[][2] = {
        {"拖曳 自己的城 → 鄰城", "出兵（半數或全軍，面板按鈕或 / 切換）"},
        {"點自己的城，再點目標", "派兵；滾輪或 − ＋ 調整人數"},
        {"右鍵 城池", "動作選單：出兵、結盟、斥候"},
        {"方向鍵 / hjkl　Enter", "移動游標、選取、派兵；1–9 先選人數"},
        {"A　D", "結盟（也在這裡准別人的求盟）　倒戈"},
        {"C", "遣密使；接通後寫密函"},
        {"W　E", "情報卡：斥候　細作"},
        {"Esc", "取消選取；沒有選取時打開選單"},
        {"S　T　F11　Q", "音效　風格　全螢幕　離開"},
    };
    float y = a.y;
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        if (i % 2 == 0)
            DrawRectangleRec((Rectangle){a.x - FS(8), y - FS(8), a.width + FS(8), FS(40)}, Fade(C_TEXT, 0.04f));
        text(rows[i][0], a.x, y, FS(M_LABEL), C_TEXT);
        text_fit(rows[i][1], a.x + FS(250), y, FS(M_LABEL), a.width - FS(250), C_DIM);
        y += FS(40);
    }
}

/* The settings pages: tabs down the left, the page on the right. */
void settings_draw(Rectangle a)
{
    static const char *tabs[] = {"畫面", "音效", "玩家", "操作"};
    float nav = FS(140);
    for (int i = 0; i < 4; i++) {
        Rectangle t = {a.x, a.y + (float)i * FS(62), nav, FS(54)};
        bool on = tab == i;
        if (mbutton(t, tabs[i], on ? MB_SELECTED : MB_SECONDARY, true) && tab != i) {
            tab = i;
            pfocus = -1;
        }
    }
    DrawLineEx((Vector2){a.x + nav + FS(24), a.y}, (Vector2){a.x + nav + FS(24), a.y + a.height}, 1.0f,
               Fade(C_EDGE, 0.45f));
    Rectangle body = {a.x + nav + FS(48), a.y + FS(4), a.width - nav - FS(48), a.height - FS(4)};
    switch (tab) {
    case 0: page_display(body); break;
    case 1: page_audio(body); break;
    case 2: page_player(body); break;
    default: page_keys(body); break;
    }
}

/* gui_settings.c - player settings: kept in a file between runs, and the settings page
 *
 * The file is $XDG_CONFIG_HOME/zongheng/gui.ini (or ~/.config/zongheng/gui.ini), one key=value
 * per line. Unknown keys are ignored and a missing or broken file just means the defaults.
 * The same page is drawn from the main menu and from the in-match pause menu (Esc).
 */
#include <errno.h>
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
    .host_seats = 4,
    .host_standard = false,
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
        else if (strcmp(k, "host_seats") == 0)
            cfg.host_seats = clampi(atoi(v), 2, MAX_P);
        else if (strcmp(k, "host_standard") == 0)
            cfg.host_standard = atoi(v) != 0;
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
    fprintf(f, "host_seats=%d\nhost_standard=%d\nhost_port=%d\n", cfg.host_seats, cfg.host_standard, cfg.host_port);
    fclose(f);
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

static void row_label(const char *label, Rectangle r)
{
    text(label, r.x, r.y + (r.height - FS(17)) / 2, FS(17), C_TEXT);
}

/* A horizontal slider 0..100; returns true while it changes the value. */
static bool slider(Rectangle r, int *v)
{
    static Rectangle held;
    bool reach = ui_live() || g.in_modal;
    Vector2 m = GetMousePosition();
    if (reach && mouse_in(r)) {
        g.mouse_taken = true;
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
            held = r;
    }
    bool holding = IsMouseButtonDown(MOUSE_BUTTON_LEFT) && held.width > 0 && held.x == r.x && held.y == r.y;
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
        held = (Rectangle){0};
    int old = *v;
    if (holding)
        *v = clampi((int)lroundf((m.x - r.x) / r.width * 100.0f), 0, 100);
    float cy = r.y + r.height / 2;
    DrawRectangleRounded((Rectangle){r.x, cy - FS(3), r.width, FS(6)}, 1, 6, C_TRACK_BG);
    DrawRectangleRounded((Rectangle){r.x, cy - FS(3), r.width * (float)*v / 100.0f, FS(6)}, 1, 6, C_GOLD);
    DrawCircleV((Vector2){r.x + r.width * (float)*v / 100.0f, cy}, FS(9), holding ? C_TEXT : C_GOLD);
    return *v != old;
}

static void page_display(Rectangle a)
{
    float y = a.y, rh = FS(44), x2 = a.x + FS(150);
    row_label("風格", (Rectangle){a.x, y, 0, rh});
    static const char *styles[] = {"玄銅（暗色）", "水墨（宣紙）"};
    static const int ids[] = {THEME_CLASSIC, THEME_GUFENG};
    for (int i = 0; i < 2; i++) {
        Rectangle b = {x2 + (float)i * FS(152), y + FS(4), FS(144), FS(36)};
        if (button(b, styles[i], true, g.theme == ids[i]) && g.theme != ids[i]) {
            theme_set(ids[i]);
            cfg.theme = g.theme;
            config_save();
        }
    }
    text("T 也可以切換", x2 + FS(316), y + FS(13), FS(14), C_FAINT);
    y += rh + FS(10);
    row_label("全螢幕", (Rectangle){a.x, y, 0, rh});
    if (button((Rectangle){x2, y + FS(4), FS(90), FS(36)}, cfg.fullscreen ? "開" : "關", true, cfg.fullscreen))
        settings_toggle_fullscreen();
    text("F11 也可以切換", x2 + FS(104), y + FS(13), FS(14), C_FAINT);
    y += rh + FS(10);
    row_label("視窗大小", (Rectangle){a.x, y, 0, rh});
    for (int i = 0; i < NWIN; i++) {
        char lab[24];
        snprintf(lab, sizeof lab, "%d×%d", win_w[i], win_h[i]);
        Rectangle b = {x2 + (float)i * FS(132), y + FS(4), FS(124), FS(36)};
        if (button(b, lab, !cfg.fullscreen, cfg.win == i) && cfg.win != i) {
            cfg.win = i;
            apply_window();
            config_save();
        }
    }
    y += rh + FS(4);
    text("視窗也可以直接拖曳邊框縮放，介面會跟著調整。", a.x, y + FS(8), FS(14), C_FAINT);
}

static void page_audio(Rectangle a)
{
    float y = a.y, rh = FS(44), x2 = a.x + FS(150);
    row_label("音效", (Rectangle){a.x, y, 0, rh});
    if (button((Rectangle){x2, y + FS(4), FS(90), FS(36)}, g.muted ? "關" : "開", true, !g.muted)) {
        g.muted = !g.muted;
        config_save();
    }
    text("遊戲中按 S 也可以切換", x2 + FS(104), y + FS(13), FS(14), C_FAINT);
    y += rh + FS(10);
    row_label("音量", (Rectangle){a.x, y, 0, rh});
    Rectangle sl = {x2 + FS(8), y + FS(10), FS(260), FS(24)};
    if (slider(sl, &cfg.volume))
        SetMasterVolume((float)cfg.volume / 100.0f);
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && mouse_in(sl)) {
        config_save();
        sfx_play(SFX_CAPTURE); /* a sample at the new volume */
    }
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", cfg.volume);
    text(pct, sl.x + sl.width + FS(20), y + FS(12), FS(17), C_DIM);
    y += rh + FS(10);
    if (button((Rectangle){x2, y + FS(4), FS(90), FS(36)}, "試聽", !g.muted, false))
        sfx_play(SFX_CAPTURE);
}

static void page_player(Rectangle a)
{
    static char name[NAME_LEN + 1], server[80];
    static bool filled;
    static int focus = -1;
    if (!filled || (focus < 0 && (strcmp(name, cfg.name) != 0 || strcmp(server, cfg.server) != 0))) {
        snprintf(name, sizeof name, "%s", cfg.name);
        snprintf(server, sizeof server, "%s", cfg.server);
        filled = true;
    }
    float w = fminf(a.width, FS(440));
    Rectangle f1 = {a.x, a.y + FS(26), w, FS(42)}, f2 = {a.x, a.y + FS(106), w, FS(42)};
    if (IsKeyPressed(KEY_TAB))
        focus = focus == 0 ? 1 : 0;
    text_field(f1, "預設名字（最多 16 個位元組）", name, sizeof name, &focus, 0, false);
    text_field(f2, "上次連線的 server 位址", server, sizeof server, &focus, 1, true);
    if (strcmp(name, cfg.name) != 0 || strcmp(server, cfg.server) != 0) {
        snprintf(cfg.name, sizeof cfg.name, "%s", name);
        snprintf(cfg.server, sizeof cfg.server, "%s", server);
        config_save();
    }
    text("改了就會存檔；建立或加入房間時也會記住。", a.x, a.y + FS(166), FS(14), C_FAINT);
}

static void page_keys(Rectangle a)
{
    static const char *rows[][2] = {
        {"拖曳 自己的城 → 相鄰城", "派兵（派 50%／100% 用面板按鈕或 / 切換）"},
        {"左鍵 自己的城，再點目標", "派兵；滾輪或 −／＋ 調整人數"},
        {"右鍵 城池", "動作選單：派兵、聯手、監視"},
        {"方向鍵／hjkl，Enter", "移動游標、選取或派兵；1–9 先選人數"},
        {"a / d / p", "聯手 / 倒戈 / 允許某人加入"},
        {"c / m / v", "密線 / 傳話 / 語音"},
        {"w / e", "情報卡：監視 / 監聽"},
        {"Esc", "取消選取；沒有選取時開啟選單"},
        {"S / T / F11 / Q", "音效開關 / 切換風格 / 全螢幕 / 離開"},
    };
    float y = a.y;
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        text(rows[i][0], a.x, y, FS(15), C_GOLD);
        text_fit(rows[i][1], a.x + FS(230), y, FS(15), a.width - FS(230), C_TEXT);
        y += FS(30);
    }
}

void settings_draw(Rectangle a)
{
    static const char *tabs[] = {"畫面", "音效", "玩家", "操作"};
    for (int i = 0; i < 4; i++) {
        Rectangle t = {a.x + (float)i * FS(104), a.y, FS(96), FS(36)};
        if (button(t, tabs[i], true, tab == i))
            tab = i;
    }
    DrawLineEx((Vector2){a.x, a.y + FS(48)}, (Vector2){a.x + a.width, a.y + FS(48)}, 1, Fade(C_EDGE, 0.7f));
    Rectangle body = {a.x, a.y + FS(66), a.width, a.height - FS(66)};
    switch (tab) {
    case 0: page_display(body); break;
    case 1: page_audio(body); break;
    case 2: page_player(body); break;
    default: page_keys(body); break;
    }
}

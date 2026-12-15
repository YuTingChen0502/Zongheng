/* gui_menu.c - what zh-gui shows before a match: main menu, 開始遊戲 (host or join), 設定
 *
 *   main menu   開始遊戲 / 設定 / 離開
 *   play        your name; 建立房間 (seats, length: runs zh-server for you, gui_host.c)
 *               or 加入房間 (server address)
 *   settings    gui_settings.c
 *
 * zh-gui --name ... skips all of this and connects straight away, as before.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

enum { SCR_MAIN, SCR_PLAY, SCR_SETTINGS };
static int screen, main_focus;
static int focus = -1; /* play screen text fields: 0 name, 1 server */
static double connect_at; /* host: when to connect to the server we just started (0 = not waiting) */
static char local_error[192];

bool text_field(Rectangle r, const char *label, char *buf, size_t cap, int *foc, int id, bool ascii_only)
{
    text(label, r.x, r.y - FS(22), FS(14), C_DIM);
    bool hot = mouse_in(r) && (ui_live() || g.in_modal);
    if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        *foc = id;
    if (hot)
        g.mouse_taken = true;
    float round = theme_is_gufeng() ? 0.10f : 0.25f;
    DrawRectangleRounded(r, round, 8, C_FIELD_BG);
    DrawRectangleRoundedLinesEx(r, round, 8, *foc == id ? FS(2) : 1, *foc == id ? C_GOLD : C_EDGE);
    char shown[128];
    bool caret = *foc == id && fmod(g.now, 1.0) < 0.55;
    snprintf(shown, sizeof shown, "%s%s", buf, caret ? "|" : "");
    text_fit(shown, r.x + FS(12), r.y + (r.height - FS(18)) / 2, FS(18), r.width - FS(24), C_TEXT);
    if (*foc != id)
        return false;
    bool changed = false;
    int cp;
    while ((cp = GetCharPressed()) > 0) {
        if (cp < 0x20 || (ascii_only && cp > 126))
            continue;
        int len = 0;
        const char *u = CodepointToUTF8(cp, &len);
        size_t n = strlen(buf);
        if (n + (size_t)len < cap) {
            memcpy(buf + n, u, (size_t)len);
            buf[n + (size_t)len] = '\0';
            changed = true;
        }
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
        size_t n = strlen(buf);
        while (n > 0 && ((unsigned char)buf[n - 1] & 0xC0) == 0x80)
            n--;
        if (n > 0)
            n--;
        buf[n] = '\0';
        changed = true;
    }
    return changed;
}

static Rectangle centered_box(float w, float h)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    return (Rectangle){W / 2 - FS(w) / 2, H / 2 - FS(h) / 2, FS(w), FS(h)};
}

/* A page title; on paper (水墨) it is ink with a small red seal, like the logo. */
void page_title(Rectangle box, const char *t)
{
    float x = box.x + FS(36), y = box.y + FS(26);
    text(t, x, y, FS(28), theme_is_gufeng() ? C_TEXT : C_GOLD);
    if (theme_is_gufeng()) {
        float w = text_size(t, FS(28)).x;
        draw_seal_stamp((Rectangle){x + w + FS(10), y + FS(4), FS(24), FS(24)}, "弈", C_SEAL);
        DrawLineEx((Vector2){x, y + FS(46)}, (Vector2){box.x + box.width - FS(36), y + FS(46)}, 1.0f,
                   Fade(C_EDGE, 0.55f));
    }
}

static bool back_button(Rectangle box)
{
    Rectangle b = {box.x + box.width - FS(132), box.y + FS(24), FS(96), FS(36)};
    return button(b, "返回 Esc", true, false) || (IsKeyPressed(KEY_ESCAPE) && focus < 0);
}

static void main_screen(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    float cy = H * 0.34f;
    float glow = 0.5f + 0.5f * sinf((float)g.now * 1.2f);
    bool gf = theme_is_gufeng();
    Color halo = gf ? C_BRONZE : C_GOLD;
    DrawCircleGradient((Vector2){W / 2, cy}, FS(260), Fade(halo, (gf ? 0.08f : 0.05f) + 0.03f * glow), Fade(halo, 0));
    Vector2 m = text_size("縱橫", FS(128));
    text("縱橫", W / 2 - m.x / 2, cy - m.y / 2, FS(128), gf ? C_TEXT : C_GOLD);
    if (gf)
        draw_seal_stamp((Rectangle){W / 2 + m.x / 2 + FS(16), cy - FS(48), FS(48), FS(48)}, "弈", C_SEAL);
    text_center("Zongheng · 即時外交策略 · 4–8 人", (Rectangle){0, cy + FS(78), W, FS(24)}, FS(18), C_DIM);

    static const char *items[] = {"開始遊戲", "設定", "離開"};
    if (IsKeyPressed(KEY_DOWN))
        main_focus = (main_focus + 1) % 3;
    if (IsKeyPressed(KEY_UP))
        main_focus = (main_focus + 2) % 3;
    int chosen = -1;
    for (int i = 0; i < 3; i++) {
        Rectangle b = {W / 2 - FS(150), cy + FS(150) + (float)i * FS(64), FS(300), FS(50)};
        if (mouse_in(b))
            main_focus = i;
        if (i == 2 ? button_colored(b, "", C_RED, true) : button(b, "", true, main_focus == i))
            chosen = i;
        text_center(items[i], b, FS(21), C_TEXT);
        if (main_focus == i) { /* a marker for the keyboard */
            float my = b.y + b.height / 2;
            DrawTriangle((Vector2){b.x - FS(26), my - FS(8)}, (Vector2){b.x - FS(26), my + FS(8)},
                         (Vector2){b.x - FS(13), my}, C_GOLD);
        }
    }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
        chosen = main_focus;
    text_center("↑↓ 選擇  Enter 確定", (Rectangle){0, H - FS(48), W, FS(20)}, FS(13), C_FAINT);
    if (chosen == 0) {
        screen = SCR_PLAY;
        focus = cfg.name[0] ? -1 : 0;
    } else if (chosen == 1) {
        screen = SCR_SETTINGS;
    } else if (chosen == 2 || IsKeyPressed(KEY_Q)) {
        ui_quit();
    }
}

static bool name_ok(void)
{
    if (!cfg.name[0]) {
        snprintf(local_error, sizeof local_error, "請先輸入名字");
        focus = 0;
        return false;
    }
    return true;
}

static void play_screen(void)
{
    Rectangle box = centered_box(860, 560);
    panel(box, C_PANEL);
    draw_ornate_frame(box, Fade(C_EDGE, 0.9f), Fade(C_GOLD, 0.3f));
    page_title(box, "開始遊戲");
    bool waiting = g.s.connecting || connect_at > 0;
    if (!waiting && back_button(box)) {
        screen = SCR_MAIN;
        local_error[0] = '\0';
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE))
        focus = -1;

    /* name, shared by both ways in */
    Rectangle fname = {box.x + FS(36), box.y + FS(110), FS(360), FS(42)};
    if (IsKeyPressed(KEY_TAB))
        focus = focus == 0 ? 1 : 0;
    if (text_field(fname, "你的名字（最多 16 個位元組）", cfg.name, sizeof cfg.name, &focus, 0, false))
        local_error[0] = '\0';

    float colw = (box.width - FS(36 * 2 + 32)) / 2, top = box.y + FS(186);
    Rectangle left = {box.x + FS(36), top, colw, FS(300)};
    Rectangle right = {left.x + colw + FS(32), top, colw, FS(300)};
    panel(left, C_PANEL2);
    panel(right, C_PANEL2);

    /* 建立房間 */
    float x = left.x + FS(22), y = left.y + FS(18);
    text("建立房間", x, y, FS(22), C_TEXT);
    text("在這台電腦開房，其他人輸入你的位址加入", x, y + FS(34), FS(13), C_FAINT);
    y += FS(74);
    text("人數", x, y + FS(8), FS(17), C_TEXT);
    Rectangle minus = {x + FS(90), y, FS(40), FS(36)}, plus = {x + FS(190), y, FS(40), FS(36)};
    if (button(minus, "−", !waiting && cfg.host_seats > 2, false))
        cfg.host_seats--;
    char seats[16];
    snprintf(seats, sizeof seats, "%d 人", cfg.host_seats);
    text_center(seats, (Rectangle){minus.x + minus.width, y, plus.x - minus.x - minus.width, FS(36)}, FS(18), C_GOLD);
    if (button(plus, "+", !waiting && cfg.host_seats < MAX_P, false))
        cfg.host_seats++;
    y += FS(52);
    text("時長", x, y + FS(8), FS(17), C_TEXT);
    if (button((Rectangle){x + FS(90), y, FS(110), FS(36)}, "短局 5 分", !waiting, !cfg.host_standard))
        cfg.host_standard = false;
    if (button((Rectangle){x + FS(208), y, FS(110), FS(36)}, "標準 15 分", !waiting, cfg.host_standard))
        cfg.host_standard = true;
    y += FS(52);
    char portline[48];
    snprintf(portline, sizeof portline, "空位由電腦玩家補上 · 埠 %d", cfg.host_port);
    text(portline, x, y + FS(4), FS(13), C_FAINT);
    Rectangle host_b = {x, left.y + left.height - FS(64), left.width - FS(44), FS(46)};
    if (button_colored(host_b, connect_at > 0 ? "啟動中…" : "建立房間", C_GOLD, !waiting) && name_ok()) {
        char err[160];
        local_error[0] = '\0';
        if (host_launch(cfg.host_seats, cfg.host_standard, cfg.host_port, err, sizeof err)) {
            connect_at = g.now + 0.5; /* let it open its port first */
            config_save();
        } else {
            snprintf(local_error, sizeof local_error, "%s", err);
        }
    }

    /* 加入房間 */
    x = right.x + FS(22);
    y = right.y + FS(18);
    text("加入房間", x, y, FS(22), C_TEXT);
    text("輸入房主畫面上顯示的位址", x, y + FS(34), FS(13), C_FAINT);
    Rectangle fsrv = {x, right.y + FS(130), right.width - FS(44), FS(42)};
    if (text_field(fsrv, "Server 位址（host:port）", cfg.server, sizeof cfg.server, &focus, 1, true))
        local_error[0] = '\0';
    Rectangle join_b = {x, right.y + right.height - FS(64), right.width - FS(44), FS(46)};
    bool go = button_colored(join_b, g.s.connecting ? "連線中…" : "加入  Enter", C_BLUE, !waiting && cfg.server[0]);
    if (!waiting && focus == 1 && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)))
        go = true;
    if (go && name_ok()) {
        local_error[0] = '\0';
        config_save();
        ui_connect(cfg.name, cfg.server);
    }

    /* host: connect once our server is listening */
    if (connect_at > 0 && g.now >= connect_at) {
        connect_at = 0;
        if (!host_alive()) {
            snprintf(local_error, sizeof local_error, "server 沒有啟動（埠 %d 可能被占用，看 build/zh-server.log）",
                     cfg.host_port);
        } else {
            char addr[32];
            snprintf(addr, sizeof addr, "127.0.0.1:%d", host_port());
            ui_connect(cfg.name, addr);
        }
    }
    if (!g.s.connecting && g.s.conn_error[0] && host_running() && !host_started())
        host_stop(); /* our own room turned us away (e.g. name taken): don't leave it running */

    const char *err = local_error[0] ? local_error : g.s.conn_error;
    if (err[0])
        text_center(err, (Rectangle){box.x, box.y + box.height - FS(46), box.width, FS(20)}, FS(14), C_RED);
}

static void settings_screen(void)
{
    Rectangle box = centered_box(860, 560);
    panel(box, C_PANEL);
    draw_ornate_frame(box, Fade(C_EDGE, 0.9f), Fade(C_GOLD, 0.3f));
    page_title(box, "設定");
    focus = -1;
    if (back_button(box)) {
        screen = SCR_MAIN;
        config_save();
        return;
    }
    settings_draw((Rectangle){box.x + FS(36), box.y + FS(90), box.width - FS(72), box.height - FS(120)});
}

void menu_draw(void)
{
    float W = (float)GetScreenWidth();
    if (screen != SCR_SETTINGS) /* the style switch, where the other screens have it; 設定 has its own row */
        draw_theme_button((Rectangle){W - FS(96), FS(16), FS(80), FS(32)});
    if (IsKeyPressed(KEY_T) && focus < 0 && screen != SCR_SETTINGS) {
        theme_toggle();
        cfg.theme = g.theme;
        config_save();
    }
    if (cfg.theme != g.theme) { /* switched with the button */
        cfg.theme = g.theme;
        config_save();
    }
    static bool first = true;
    if (first) { /* a failed connection brings us back here: straight to where it failed */
        first = false;
        if (!cfg.name[0] && strcmp(g.s.def_name, "player") != 0)
            snprintf(cfg.name, sizeof cfg.name, "%s", g.s.def_name);
        if (g.s.conn_error[0]) { /* --server failed: let them fix that address */
            screen = SCR_PLAY;
            snprintf(cfg.server, sizeof cfg.server, "%s", g.s.def_server);
        }
    }
    switch (screen) {
    case SCR_PLAY: play_screen(); break;
    case SCR_SETTINGS: settings_screen(); break;
    default: main_screen(); break;
    }
}

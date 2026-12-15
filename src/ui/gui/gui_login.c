/* gui_login.c - name and server form, shown when zh-gui starts without --name */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

static char name[NAME_LEN + 1], server[80];
static int focus; /* 0 name, 1 server */
static bool filled;

static void field(Rectangle r, const char *label, char *buf, size_t cap, int id, bool ascii_only)
{
    text(label, r.x, r.y - FS(22), FS(14), C_DIM);
    bool hot = mouse_in(r);
    if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        focus = id;
    if (hot)
        g.mouse_taken = true;
    float fround = theme_is_gufeng() ? 0.10f : 0.25f;
    DrawRectangleRounded(r, fround, 8, C_FIELD_BG);
    DrawRectangleRoundedLinesEx(r, fround, 8, focus == id ? FS(2) : 1, focus == id ? C_GOLD : C_EDGE);
    char shown[128];
    bool caret = focus == id && fmod(g.now, 1.0) < 0.55;
    snprintf(shown, sizeof shown, "%s%s", buf, caret ? "|" : "");
    text_fit(shown, r.x + FS(12), r.y + (r.height - FS(18)) / 2, FS(18), r.width - FS(24), C_TEXT);
    if (focus != id)
        return;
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
        }
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
        size_t n = strlen(buf);
        while (n > 0 && ((unsigned char)buf[n - 1] & 0xC0) == 0x80)
            n--;
        if (n > 0)
            n--;
        buf[n] = '\0';
    }
}

void login_draw(void)
{
    if (!filled) {
        snprintf(name, sizeof name, "%s", strcmp(g.s.def_name, "player") == 0 ? "" : g.s.def_name);
        snprintf(server, sizeof server, "%s", g.s.def_server);
        filled = true;
    }
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    draw_theme_button((Rectangle){W - FS(96), FS(16), FS(80), FS(32)});
    Rectangle box = {W / 2 - FS(240), H / 2 - FS(210), FS(480), FS(420)};
    panel(box, C_PANEL);
    draw_ornate_frame(box, Fade(C_EDGE, 0.9f), Fade(C_GOLD, 0.3f));
    Vector2 m = text_size("縱橫", FS(64));
    text("縱橫", W / 2 - m.x / 2, box.y + FS(28), FS(64), theme_is_gufeng() ? C_TEXT : C_GOLD);
    if (theme_is_gufeng()) {
        draw_seal_stamp((Rectangle){W / 2 + m.x / 2 + FS(10), box.y + FS(44), FS(30), FS(30)}, "弈", C_SEAL);
        DrawLineEx((Vector2){box.x + FS(64), box.y + FS(134)}, (Vector2){box.x + box.width - FS(64), box.y + FS(134)},
                   1.0f, Fade(C_EDGE, 0.55f));
    }
    text_center("即時外交策略  4–8 人  一局 15 分鐘", (Rectangle){box.x, box.y + FS(104), box.width, FS(20)}, FS(14), C_DIM);

    Rectangle f1 = {box.x + FS(40), box.y + FS(170), box.width - FS(80), FS(44)};
    Rectangle f2 = {box.x + FS(40), box.y + FS(250), box.width - FS(80), FS(44)};
    if (IsKeyPressed(KEY_TAB))
        focus = 1 - focus;
    field(f1, "你的名字（最多 16 個位元組）", name, sizeof name, 0, false);
    field(f2, "Server 位址（host:port）", server, sizeof server, 1, true);

    Rectangle go = {box.x + FS(40), box.y + FS(320), box.width - FS(80), FS(46)};
    bool can = name[0] && server[0] && !g.s.connecting;
    if (button_colored(go, g.s.connecting ? "連線中…" : "連線  Enter", C_GOLD, can) ||
        (can && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))))
        ui_connect(name, server);
    if (g.s.conn_error[0])
        text_center(g.s.conn_error, (Rectangle){box.x, box.y + FS(376), box.width, FS(20)}, FS(13), C_RED);
    else
        text_center("先在另一個終端機啟動 build/zh-server，再按連線", (Rectangle){box.x, box.y + FS(376), box.width, FS(20)},
                    FS(13), C_FAINT);
}

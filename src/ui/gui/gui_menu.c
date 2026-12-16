/* gui_menu.c - what zh-gui shows outside the board: main menu, 開始遊戲 (host or join), the lobby,
 * the settings card and the in-match menu (Esc)
 *
 *   main menu   開始遊戲 / 設定 / 離開
 *   play        your name; 建立房間 (seats, length: runs zh-server for you, gui_host.c)
 *               or 加入房間 (server address)
 *   lobby       seats, the host's address and 開始
 *   settings    gui_settings.c draws the pages inside settings_card()
 *
 * These screens share one small kit (mbutton, msegment, mswitch, mcard, mtitle) with fixed text
 * sizes, so they read alike in both themes: titles in the theme's display face (serif on paper),
 * everything else in the sans face, nothing smaller than M_HINT.
 * zh-gui --name ... skips the menu and connects straight away, as before.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gui.h"

/* ---------- kit ---------- */

static bool paper(void) { return theme_is_gufeng(); }
static Color on_primary(void) { return paper() ? (Color){250, 244, 232, 255} : C_DARK_TEXT; }
static Color primary(void) { return paper() ? C_SEAL : C_GOLD; }
Color mhint(void) { return C_DIM; }

static void box_fill(Rectangle r, Color c)
{
    if (paper())
        DrawRectangleRec(r, c);
    else
        DrawRectangleRounded(r, 0.18f, 6, c);
}

static void box_line(Rectangle r, float t, Color c)
{
    if (paper())
        DrawRectangleLinesEx(r, t, c);
    else
        DrawRectangleRoundedLinesEx(r, 0.18f, 6, t, c);
}

static bool reach(void) { return ui_live() || g.in_modal; }

bool mbutton(Rectangle r, const char *label, int kind, bool enabled)
{
    bool hot = enabled && reach() && mouse_in(r);
    if (reach() && mouse_in(r))
        g.mouse_taken = true;
    bool down = hot && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
    Color fg;
    switch (kind) {
    case MB_PRIMARY: {
        Color f = enabled ? primary() : Fade(C_FAINT, 0.35f);
        if (hot)
            f = ColorLerp(f, paper() ? BLACK : WHITE, down ? 0.18f : 0.10f);
        box_fill(r, f);
        fg = enabled ? on_primary() : C_FAINT;
        break;
    }
    case MB_DANGER:
        if (hot)
            box_fill(r, Fade(C_RED, down ? 0.16f : 0.08f));
        box_line(r, FS(1.2f), enabled ? Fade(C_RED, 0.8f) : Fade(C_FAINT, 0.5f));
        fg = enabled ? C_RED : C_FAINT;
        break;
    case MB_SELECTED:
        box_fill(r, paper() ? C_TEXT : Fade(C_GOLD, 0.22f));
        box_line(r, FS(1.2f), paper() ? C_TEXT : C_GOLD);
        fg = paper() ? on_primary() : C_GOLD;
        break;
    default: /* MB_SECONDARY */
        if (hot)
            box_fill(r, Fade(C_TEXT, down ? 0.12f : 0.06f));
        box_line(r, FS(1.2f), enabled ? Fade(C_TEXT, hot ? 0.6f : 0.32f) : Fade(C_FAINT, 0.4f));
        fg = enabled ? C_TEXT : C_FAINT;
        break;
    }
    float size = r.height >= FS(56) ? FS(M_BTN + 2) : FS(M_BTN);
    if (r.height < FS(40))
        size = FS(M_LABEL);
    if (strlen(label) <= 3) /* a lone sign such as − or + reads small at text size */
        size *= 1.4f;
    text_center(label, r, size, fg);
    if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        sfx_play(SFX_CLICK);
        return true;
    }
    return false;
}

int msegment(Rectangle r, const char *const *items, int n, int sel, bool enabled)
{
    float w = r.width / (float)n;
    int out = sel;
    for (int i = 0; i < n; i++) {
        Rectangle c = {r.x + (float)i * w, r.y, w, r.height};
        if (i > 0) { /* shared borders: one line between cells */
            c.x -= FS(1.2f);
            c.width += FS(1.2f);
        }
        if (mbutton(c, items[i], i == sel ? MB_SELECTED : MB_SECONDARY, enabled) && enabled)
            out = i;
    }
    return out;
}

bool mswitch(Rectangle r, bool *on)
{
    bool hot = reach() && mouse_in(r);
    if (hot)
        g.mouse_taken = true;
    Color track = *on ? primary() : Fade(C_TEXT, 0.18f);
    DrawRectangleRounded(r, 1.0f, 12, track);
    float kr = r.height / 2 - FS(3);
    float kx = *on ? r.x + r.width - r.height / 2 : r.x + r.height / 2;
    DrawCircleV((Vector2){kx, r.y + r.height / 2}, kr, paper() ? (Color){252, 248, 240, 255} : C_TEXT);
    text(*on ? "開" : "關", r.x + r.width + FS(12), r.y + (r.height - FS(M_BODY)) / 2, FS(M_BODY), C_TEXT);
    if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        *on = !*on;
        sfx_play(SFX_CLICK);
        return true;
    }
    return false;
}

void mcard(Rectangle r)
{
    panel(r, C_PANEL);
    draw_ornate_frame(r, Fade(C_EDGE, 0.9f), Fade(C_GOLD, 0.3f));
}

/* A card's title, top-left, in the display face; on paper with the red seal. Returns the rule under it. */
float mtitle(Rectangle card, const char *t)
{
    float x = card.x + FS(40), y = card.y + FS(30);
    font_face(FACE_THEME);
    text(t, x, y, FS(M_H1), paper() ? C_TEXT : C_GOLD);
    float w = text_size(t, FS(M_H1)).x;
    font_face(FACE_SANS);
    if (paper())
        draw_seal_stamp((Rectangle){x + w + FS(12), y + FS(4), FS(30), FS(30)}, "弈", C_SEAL);
    float rule = y + FS(M_H1 + 22);
    DrawLineEx((Vector2){x, rule}, (Vector2){card.x + card.width - FS(40), rule}, 1.0f, Fade(C_EDGE, 0.55f));
    return rule;
}

/* The card's 返回 in its top-right corner (also Esc when no text field has the keyboard). */
static bool mback(Rectangle card, bool esc)
{
    Rectangle b = {card.x + card.width - FS(40) - FS(124), card.y + FS(22), FS(124), FS(48)};
    return mbutton(b, "返回", MB_SECONDARY, true) || (esc && IsKeyPressed(KEY_ESCAPE));
}

static Rectangle centered(float w, float h)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    return (Rectangle){roundf(W / 2 - FS(w) / 2), roundf(H / 2 - FS(h) / 2), FS(w), FS(h)};
}

bool text_field(Rectangle r, const char *label, char *buf, size_t cap, int *foc, int id, bool ascii_only)
{
    /* one field has the keyboard at a time: it keeps the caret; a field gaining focus starts at its end */
    static const char *editing;
    static int cur;
    static double blink;
    if (label && label[0])
        text(label, r.x, r.y - FS(M_LABEL + 10), FS(M_LABEL), C_DIM);
    bool hot = mouse_in(r) && reach();
    bool clicked = hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    if (clicked)
        *foc = id;
    if (hot)
        g.mouse_taken = true;
    box_fill(r, C_FIELD_BG);
    box_line(r, *foc == id ? FS(2) : FS(1.2f), *foc == id ? primary() : Fade(C_TEXT, 0.32f));
    bool active = *foc == id;
    if (active && editing != buf) {
        editing = buf;
        cur = (int)strlen(buf);
        blink = g.now;
    }
    bool changed = false;
    if (active) {
        char before[256];
        snprintf(before, sizeof before, "%s", buf);
        text_edit_keys(buf, cap, &cur, ascii_only, &blink);
        changed = strcmp(before, buf) != 0;
    }
    Rectangle tr = {r.x + FS(4), r.y, r.width - FS(8), r.height};
    int end = (int)strlen(buf);
    text_edit_draw(tr, buf, active ? &cur : &end, FS(M_FIELD), active, &blink, C_TEXT, primary());
    if (!active && editing == buf)
        editing = NULL;
    return changed;
}

/* ---------- screens ---------- */

enum { SCR_MAIN, SCR_PLAY, SCR_SETTINGS };
static int screen, main_focus, play_tab; /* play_tab: 0 建立房間, 1 加入房間 */
static int focus = -1;                   /* play screen text fields: 0 name, 1 server */
static double connect_at;                /* host: when to connect to the server we just started (0 = not waiting) */
static char local_error[192];
static bool join_watch;                  /* 加入房間 as 觀戰 */

static void logo(float cy, float size)
{
    float W = (float)GetScreenWidth();
    float glow = 0.5f + 0.5f * sinf((float)g.now * 1.2f);
    Color halo = paper() ? C_BRONZE : C_GOLD;
    DrawCircleGradient((Vector2){W / 2, cy}, FS(size * 2.1f), Fade(halo, (paper() ? 0.08f : 0.05f) + 0.03f * glow),
                       Fade(halo, 0));
    font_face(FACE_THEME);
    Vector2 m = text_size("縱橫", FS(size));
    text("縱橫", W / 2 - m.x / 2, cy - m.y / 2, FS(size), paper() ? C_TEXT : C_GOLD);
    font_face(FACE_SANS);
    if (paper())
        draw_seal_stamp((Rectangle){W / 2 + m.x / 2 + FS(14), cy - m.y / 2 + FS(size * 0.1f), FS(size * 0.36f),
                                    FS(size * 0.36f)},
                        "弈", C_SEAL);
}

static void main_screen(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    float cy = H * 0.30f;
    logo(cy, 120);
    text_center("即時外交策略　·　4–8 人連線對戰", (Rectangle){0, cy + FS(78), W, FS(26)}, FS(M_BODY + 1), C_DIM);

    static const char *items[] = {"開始遊戲", "設定", "離開"};
    static const int kinds[] = {MB_PRIMARY, MB_SECONDARY, MB_SECONDARY};
    if (IsKeyPressed(KEY_DOWN))
        main_focus = (main_focus + 1) % 3;
    if (IsKeyPressed(KEY_UP))
        main_focus = (main_focus + 2) % 3;
    int chosen = -1;
    for (int i = 0; i < 3; i++) {
        Rectangle b = {roundf(W / 2 - FS(180)), cy + FS(150) + (float)i * FS(80), FS(360), FS(62)};
        if (mouse_in(b))
            main_focus = i;
        if (mbutton(b, items[i], kinds[i], true))
            chosen = i;
        if (main_focus == i) /* where Enter goes */
            DrawRectangleRec((Rectangle){b.x - FS(16), b.y + FS(10), FS(4), b.height - FS(20)}, primary());
    }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
        chosen = main_focus;
    text_center("↑ ↓ 選擇　　Enter 確定　　T 切換風格", (Rectangle){0, H - FS(56), W, FS(22)}, FS(M_HINT), C_DIM);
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

static void start_host(void)
{
    char err[160];
    local_error[0] = '\0';
    if (host_launch(cfg.host_seats, cfg.host_standard, cfg.host_map, cfg.host_intro, cfg.host_port, err, sizeof err)) {
        connect_at = g.now + 0.5; /* let it open its port first */
        config_save();
    } else {
        snprintf(local_error, sizeof local_error, "%s", err);
    }
}

static void play_screen(void)
{
    /* the card grows down from a fixed top, so the tabs stay put when its height changes */
    float ch = play_tab == 0 ? 640 : 680;
    Rectangle card = centered(640, 680);
    card.height = FS(ch);
    mcard(card);
    float y = mtitle(card, "開始遊戲");
    bool waiting = g.s.connecting || connect_at > 0;
    if (!waiting && mback(card, focus < 0)) {
        screen = SCR_MAIN;
        local_error[0] = '\0';
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE))
        focus = -1;
    float x = card.x + FS(40), w = card.width - FS(80);

    /* name, for both ways in */
    y += FS(28 + M_LABEL + 10);
    Rectangle fname = {x, y, w, FS(56)};
    if (IsKeyPressed(KEY_TAB))
        focus = play_tab == 1 ? (focus == 0 ? 1 : 0) : (focus == 0 ? -1 : 0);
    if (text_field(fname, "你的名字", cfg.name, sizeof cfg.name, &focus, 0, false))
        local_error[0] = '\0';
    y += FS(56 + 28);

    static const char *tabs[] = {"建立房間", "加入房間"};
    int t = msegment((Rectangle){x, y, w, FS(54)}, tabs, 2, play_tab, !waiting);
    if (t != play_tab) {
        play_tab = t;
        local_error[0] = '\0';
        if (focus == 1)
            focus = -1;
    }
    y += FS(54 + 30);

    bool go = false;
    if (play_tab == 0) {
        float cx = x + FS(110);
        text("時長", x, y + FS(15), FS(M_BODY), C_TEXT);
        static const char *len[] = {"短局 5 分鐘", "標準 15 分鐘"};
        cfg.host_standard = msegment((Rectangle){cx, y, w - FS(110), FS(54)}, len, 2, cfg.host_standard, !waiting) == 1;
        y += FS(74);
        text("開局介紹", x, y + FS(7), FS(M_BODY), C_TEXT);
        Rectangle sw = {cx, y + FS(2), FS(62), FS(34)};
        bool intro = cfg.host_intro;
        if (mswitch(sw, &intro) && !waiting)
            cfg.host_intro = intro;
        text_fit("開局前約 50 秒，用這局的地圖講目標、計分與城池", sw.x + sw.width + FS(52), y + FS(9), FS(M_HINT),
                 x + w - (sw.x + sw.width + FS(52)), mhint());
        y += FS(54);
        const char *hint = "人數和地圖進了房間再選，空位由電腦玩家補上。建立後，其他人在「加入房間」輸入你畫面上的位址。";
        text_wrap(hint, x, y, FS(M_HINT), w, mhint(), true);
    } else {
        float cx = x + FS(110);
        text("身分", x, y + FS(15), FS(M_BODY), C_TEXT);
        static const char *as[] = {"玩家", "觀戰"};
        bool was = join_watch;
        join_watch = msegment((Rectangle){cx, y, w - FS(110), FS(54)}, as, 2, join_watch, !waiting) == 1;
        if (join_watch != was)
            local_error[0] = '\0';
        y += FS(54 + 26);
        y += FS(M_LABEL + 10);
        Rectangle fsrv = {x, y, w, FS(56)};
        if (text_field(fsrv, "房主的位址", cfg.server, sizeof cfg.server, &focus, 1, true))
            local_error[0] = '\0';
        y += FS(56 + 14);
        text_wrap(join_watch ? "觀戰看得到所有人（沒有迷霧），不占座位；開局前、開局後都能進。"
                             : "房主的大廳畫面上會顯示，例如 192.168.1.23:7700。同一台電腦就用 127.0.0.1:7700。",
                  x, y, FS(M_HINT), w, mhint(), true);
        if (!waiting && focus == 1 && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)))
            go = true;
    }

    Rectangle act = {x, card.y + card.height - FS(40 + 60 + 30), w, FS(60)};
    const char *lab = play_tab == 0 ? (connect_at > 0 ? "建立中…" : "建立房間")
                      : join_watch  ? "開始觀戰"
                                    : (g.s.connecting ? "連線中…" : "加入房間");
    if (mbutton(act, lab, MB_PRIMARY, !waiting && (play_tab == 0 || cfg.server[0])))
        go = true;
    if (!waiting && focus < 0 && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)))
        go = true;
    if (go && play_tab == 1 && join_watch) {
        config_save();
        local_error[0] = '\0';
        spectate_launch(cfg.server, local_error, sizeof local_error);
    } else if (go && name_ok()) {
        config_save();
        if (play_tab == 0) {
            start_host();
        } else {
            host_clear_used();
            local_error[0] = '\0';
            ui_connect(cfg.name, cfg.server);
        }
    }

    /* host: connect once our server is listening */
    if (connect_at > 0 && g.now >= connect_at) {
        connect_at = 0;
        if (!host_alive()) {
            snprintf(local_error, sizeof local_error, "房間沒有開成：埠 %d 可能被別的程式占用（詳情見 build/zh-server.log）",
                     cfg.host_port);
        } else {
            char addr[32];
            snprintf(addr, sizeof addr, "127.0.0.1:%d", host_port());
            ui_connect(cfg.name, addr);
        }
    }
    if (!g.s.connecting && g.s.conn_error[0] && host_running() && !host_started())
        host_stop(); /* our own room turned us away (e.g. name taken): don't leave it running */

    const char *err = local_error[0] ? local_error : play_tab == 1 && join_watch ? "" : g.s.conn_error;
    char more[256];
    if (!local_error[0] && play_tab == 1 && !join_watch && (strstr(err, "沒有這個名稱") || strstr(err, "正在開局"))) {
        snprintf(more, sizeof more, "%s（想看這一局：身分選「觀戰」）", err); /* a match already under way */
        err = more;
    }
    if (err[0])
        text_center(err, (Rectangle){card.x, act.y + act.height + FS(8), card.width, FS(24)}, FS(M_HINT), C_RED);
}

/* The settings card, centred; true when its 返回 is pressed. Used by the menu and the in-match menu. */
bool settings_card(bool esc)
{
    Rectangle card = centered(860, 580);
    mcard(card);
    float y = mtitle(card, "設定");
    bool back = mback(card, esc && !settings_typing());
    settings_draw((Rectangle){card.x + FS(40), y + FS(24), card.width - FS(80), card.y + card.height - y - FS(56)});
    return back;
}

static void settings_screen(void)
{
    focus = -1;
    if (settings_card(true)) {
        screen = SCR_MAIN;
        config_save();
    }
}

/* ---------- lobby (phase 1, once the server has told us the room) ---------- */

/* What each room map is, for the lobby (room_maps[] ids). */
static const char *map_about(int id)
{
    switch (id) {
    case 0: return "問鼎：對稱的天下，主城在外圈，靠關隘守門，中間是重鎮。2 到 8 人。";
    case 1: return "合縱：戰國七雄照歷史位置，秦有函谷關天險，最多 7 人。";
    case 2: return "棋枰：舊版方格圖，只有 4、6、7、8 人；其他人數會改用問鼎。";
    case 3: return "赤壁：赤壁前夕，曹、孫、劉與四方諸侯，最多 7 人；3 人就是三國。";
    case 4: return "會盟：春秋晉楚爭霸，鄭、宋夾在中間，最多 8 人。";
    case 5: return "鴻門：項羽分封天下之後，2 人就是楚漢對決，最多 8 人。";
    default: return "房主用指令開的房間，人數和地圖已經定好。";
    }
}

/* The room before the match: its map and size on the left (the host sets them; everyone sees them), who is in
 * and where they start on the right, the way out and 開始 along the bottom. */
void lobby_card(void)
{
    /* what the host just asked for shows at once, before the room's answer comes back (and a quick second
     * click counts from it, not from the old size) */
    static int asked_seats = -1, asked_map = -1;
    static double asked_at;
    if (g.now - asked_at > 1.0 || (g.s.lobby_seats == asked_seats && g.s.lobby_map == asked_map))
        asked_seats = asked_map = -1;
    int seats = asked_seats >= 0 ? asked_seats : g.s.lobby_seats;
    int cur_map = asked_map >= 0 ? asked_map : g.s.lobby_map;
    bool host = host_running();
    bool can_set = host && !host_started() && cur_map >= 0 && cur_map < ROOM_MAPS;
    int nn = g.s.lobby_nnations;
    int nat_rows = nn > 0 ? (nn + 1 + 4) / 5 : 0; /* the nations plus 隨機, five to a row */
    float rows = (float)((seats + 1) / 2);
    float right_h = 32 + rows * 58 + (nn > 0 ? 16 + 36 + (float)nat_rows * 56 : 0);
    float left_h = 118 + 24 + 54 + 24 + 30 + 22 + 80 + (host ? 98 : 0);
    float h = 100 + fmaxf(left_h, right_h) + 28 + 60 + 40;
    Rectangle card = centered(1120, h);
    mcard(card);
    float top = mtitle(card, host ? "你的房間" : "房間");
    float x = card.x + FS(40), lw = FS(440), rx = x + lw + FS(40), rw = card.x + card.width - FS(40) - rx;

    /* ---- left: map, size, length ---- */
    float y = top;
    bool fixed = cur_map < 0 || cur_map >= ROOM_MAPS;
    float cx = x + FS(80), cw = lw - FS(80);
    text("地圖", x, y + FS(15), FS(M_BODY), C_TEXT);
    static const int id1[] = {0, 1, 3}, id2[] = {4, 5, 2}; /* 問鼎 合縱 赤壁 / 會盟 鴻門 棋枰 */
    for (int r = 0; r < 2; r++) {
        const int *ids = r ? id2 : id1;
        float bw = (cw - FS(2 * 8)) / 3;
        for (int i = 0; i < 3; i++) {
            Rectangle b = {cx + (float)i * (bw + FS(8)), y + (float)r * FS(64), bw, FS(54)};
            int id = ids[i];
            bool sel = !fixed && cur_map == id;
            bool fits = room_maps[id].max >= g.s.lobby_n; /* a map with fewer capitals than people here: blocked */
            if (mbutton(b, room_maps[id].name, sel ? MB_SELECTED : MB_SECONDARY, can_set && !sel && fits)) {
                cfg.host_map = id;
                if (cfg.host_seats > room_maps[id].max)
                    cfg.host_seats = room_maps[id].max;
                asked_seats = seats < room_maps[id].max ? seats : room_maps[id].max;
                asked_map = id;
                asked_at = g.now;
                host_set_room(asked_seats, id);
                config_save();
            }
        }
    }
    y += FS(118 + 24);
    text("人數", x, y + FS(15), FS(M_BODY), C_TEXT);
    int lo = g.s.lobby_n > 2 ? g.s.lobby_n : 2, hi = fixed ? seats : room_maps[cur_map].max;
    Rectangle minus = {cx, y, FS(60), FS(54)}, plus = {cx + FS(190), y, FS(60), FS(54)};
    int want = seats;
    if (mbutton(minus, "−", MB_SECONDARY, can_set && seats > lo))
        want = seats - 1;
    char sz[16];
    snprintf(sz, sizeof sz, "%d 人", seats);
    text_center(sz, (Rectangle){minus.x + minus.width, y, plus.x - minus.x - minus.width, FS(54)}, FS(26), C_TEXT);
    if (mbutton(plus, "+", MB_SECONDARY, can_set && seats < hi))
        want = seats + 1;
    if (want != seats) {
        cfg.host_seats = want;
        asked_seats = want;
        asked_map = cur_map;
        asked_at = g.now;
        host_set_room(want, cur_map);
        config_save();
    }
    const char *limit = seats >= hi && !fixed ? "已到這張圖的上限" : seats <= lo && g.s.lobby_n > 2 ? "不能少於房裡的人" : "";
    text_fit(limit, plus.x + plus.width + FS(14), y + (FS(54) - FS(M_HINT)) / 2, FS(M_HINT),
             x + lw - plus.x - plus.width - FS(14), mhint());
    y += FS(54 + 24);
    int minutes = g.s.lobby_ticks ? (int)(g.s.lobby_ticks / TICKS_PER_SEC + 59) / 60
                                  : g.s.lobby_preset == PRESET_STANDARD ? 15 : 5;
    char len[48];
    snprintf(len, sizeof len, "%d 分鐘一局%s", minutes, g.s.lobby_preset == PRESET_STANDARD ? "（標準）" : "（短局）");
    text("時長", x, y, FS(M_BODY), C_TEXT);
    text(len, cx, y, FS(M_BODY), C_DIM);
    y += FS(30 + 22);
    text_wrap(map_about(fixed ? -1 : cur_map), x, y, FS(M_HINT), lw, mhint(), true);
    y += FS(80);
    if (host) {
        char addrs[4][16], line[160] = "";
        int na = host_addresses(addrs, 4), n = 0;
        for (int i = 0; i < na && i < 2 && n < (int)sizeof line; i++)
            n += snprintf(line + n, sizeof line - (size_t)n, "%s%s:%d", i ? "　或　" : "", addrs[i], host_port());
        if (na == 0)
            snprintf(line, sizeof line, "127.0.0.1:%d（只有這台電腦）", host_port());
        text("其他人在「加入房間」輸入：", x, y, FS(M_LABEL), C_DIM);
        Rectangle ab = {x, y + FS(M_LABEL + 10), lw, FS(58)};
        box_fill(ab, C_FIELD_BG);
        box_line(ab, FS(1.2f), Fade(C_TEXT, 0.3f));
        text_center(line, ab, na > 1 ? FS(20) : FS(24), C_TEXT);
    }

    /* ---- right: seats and nations ---- */
    y = top;
    char joined[48];
    snprintf(joined, sizeof joined, "已加入 %d / %d", g.s.lobby_n, seats);
    text(joined, rx, y, FS(M_BODY), C_TEXT);
    y += FS(32);
    float sw = (rw - FS(14)) / 2;
    for (int k = 0; k < seats; k++) {
        Rectangle c = {rx + (float)(k % 2) * (sw + FS(14)), y + (float)(k / 2) * FS(58), sw, FS(48)};
        bool taken = k < g.s.lobby_n;
        if (taken) {
            bool me = strcmp(g.s.lobby_name[k], g.s.def_name) == 0;
            box_fill(c, Fade(C_FIELD_BG, 0.9f));
            box_line(c, FS(1.2f), me ? primary() : Fade(C_TEXT, 0.3f));
            Rectangle chip = {c.x + FS(10), c.y + FS(9), FS(30), FS(30)};
            box_fill(chip, player_color(k));
            text_center(name_initial(g.s.lobby_name[k]), chip, FS(M_LABEL), on_player());
            char nm[48];
            snprintf(nm, sizeof nm, "%s%s", g.s.lobby_name[k], me ? "（你）" : "");
            float nat_w = 0;
            if (nn > 0) { /* the nation this seat starts from */
                const char *nat = "隨機";
                for (int j = 0; j < nn; j++)
                    if (g.s.lobby_pick[k] && g.s.lobby_nation_digit[j] == g.s.lobby_pick[k])
                        nat = g.s.lobby_nation[j];
                nat_w = text_size(nat, FS(M_BODY)).x + FS(14);
                text_right(nat, c.x + c.width - FS(12), c.y + (c.height - FS(M_BODY)) / 2, FS(M_BODY),
                           g.s.lobby_pick[k] ? primary() : mhint());
            }
            text_fit(nm, c.x + FS(50), c.y + (c.height - FS(M_BODY + 1)) / 2, FS(M_BODY + 1),
                     c.width - FS(60) - nat_w, C_TEXT);
        } else {
            box_line(c, FS(1.0f), Fade(C_TEXT, 0.18f));
            text("等待加入…", c.x + FS(50), c.y + (c.height - FS(M_BODY)) / 2, FS(M_BODY), mhint());
        }
    }
    y += rows * FS(58) + FS(16);
    if (nn > 0) { /* pick the nation (capital) to start from; ones others hold are greyed out */
        int mine = -1;
        for (int k = 0; k < g.s.lobby_n; k++)
            if (strcmp(g.s.lobby_name[k], g.s.def_name) == 0)
                mine = k;
        text("選擇國家（出生地），沒選的由系統分配：", rx, y, FS(M_LABEL), C_DIM);
        y += FS(36);
        float bw = (rw - FS(4 * 10)) / 5;
        for (int j = 0; j <= nn; j++) {
            Rectangle b = {rx + (float)(j % 5) * (bw + FS(10)), y + (float)(j / 5) * FS(56), bw, FS(46)};
            int digit = j < nn ? g.s.lobby_nation_digit[j] : 0;
            const char *lab = j < nn ? g.s.lobby_nation[j] : "隨機";
            bool held = false;
            for (int k = 0; digit && k < g.s.lobby_n; k++)
                held = held || (k != mine && g.s.lobby_pick[k] == digit);
            bool sel = mine >= 0 && g.s.lobby_pick[mine] == digit;
            if (mbutton(b, lab, sel ? MB_SELECTED : MB_SECONDARY, mine >= 0 && !held && !sel))
                ui_pick_nation(digit);
        }
    }

    /* ---- bottom: leave, watch, start ---- */
    Rectangle q = {x, card.y + card.height - FS(40 + 60), (card.width - FS(80) - FS(28)) / 3, FS(60)};
    Rectangle mid = {q.x + q.width + FS(14), q.y, q.width, q.height};
    Rectangle go = {mid.x + mid.width + FS(14), q.y, q.width, q.height};
    if (host) {
        bool can = !host_started();
        const char *lab = host_started() ? "開局中…" : g.s.lobby_n < seats ? "開始（空位補電腦）" : "開始";
        if (mbutton(go, lab, MB_PRIMARY, can) || (can && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))))
            host_start_match();
    } else {
        int dots = (int)(g.now * 2) % 4;
        char wait[48];
        snprintf(wait, sizeof wait, "等房主開始%.*s", dots, "...");
        mbutton(go, wait, MB_SECONDARY, false);
        /* give up the seat and watch instead (the host's window runs the room, so it stays a player) */
        if (mbutton(mid, "改為觀戰", MB_SECONDARY, true) || IsKeyPressed(KEY_W)) {
            char err[160];
            if (!spectate_launch(g.s.def_server, err, sizeof err))
                snprintf(local_error, sizeof local_error, "%s", err);
        }
        if (local_error[0])
            text_center(local_error, (Rectangle){card.x, q.y - FS(30), card.width, FS(24)}, FS(M_HINT), C_RED);
    }
    if (mbutton(q, host ? "解散房間並離開" : "離開", MB_DANGER, true) || IsKeyPressed(KEY_Q))
        ui_quit();
}

/* ---------- in-match menu (Esc) ---------- */

/* Returns 1 to close it, 2 for 設定, 3 for 返回封面, 4 for 離開遊戲, 0 otherwise. */
int pause_card(void)
{
    Rectangle card = centered(440, 502);
    mcard(card);
    float W = card.width;
    font_face(FACE_THEME);
    text_center("選單", (Rectangle){card.x, card.y + FS(30), W, FS(M_H1 + 4)}, FS(M_H1), paper() ? C_TEXT : C_GOLD);
    font_face(FACE_SANS);
    text_center("對局仍在進行，不會暫停", (Rectangle){card.x, card.y + FS(78), W, FS(22)}, FS(M_HINT), mhint());
    Rectangle b = {card.x + FS(40), card.y + FS(124), W - FS(80), FS(60)};
    int out = 0;
    if (mbutton(b, "返回", MB_PRIMARY, true))
        out = 1;
    b.y += FS(78);
    if (mbutton(b, "設定", MB_SECONDARY, true))
        out = 2;
    b.y += FS(78);
    if (mbutton(b, "返回封面", MB_SECONDARY, true))
        out = 3;
    b.y += FS(78);
    if (mbutton(b, "離開遊戲", MB_DANGER, true))
        out = 4;
    return out;
}

/* ---------- entry ---------- */

/* The style switch in the top-right corner of the screens outside the match. */
void menu_theme_button(void)
{
    float W = (float)GetScreenWidth();
    Rectangle tb = {W - FS(24) - FS(184), FS(20), FS(184), FS(48)};
    if (mbutton(tb, paper() ? "風格：水墨" : "風格：玄銅", MB_SECONDARY, true))
        theme_toggle();
}

void menu_begin(void) { font_face(FACE_SANS); }
void menu_end(void) { font_face(FACE_THEME); }

void menu_draw(void)
{
    static bool first = true;
    if (first) {
        first = false;
        if (!cfg.name[0] && strcmp(g.s.def_name, "player") != 0)
            snprintf(cfg.name, sizeof cfg.name, "%s", g.s.def_name);
    }
    if (g.s.conn_error[0] && screen == SCR_MAIN) { /* failed connect or rematch: straight to where it failed */
        screen = SCR_PLAY;
        play_tab = host_was_used() ? 0 : 1;
        if (!cfg.server[0] || !host_was_used())
            snprintf(cfg.server, sizeof cfg.server, "%s", g.s.def_server);
    }
    menu_begin();
    if (screen != SCR_SETTINGS) /* 設定 has its own row for it */
        menu_theme_button();
    if (IsKeyPressed(KEY_T) && focus < 0 && screen != SCR_SETTINGS) {
        theme_toggle();
        cfg.theme = g.theme;
        config_save();
    }
    if (cfg.theme != g.theme) { /* switched with the button */
        cfg.theme = g.theme;
        config_save();
    }
    switch (screen) {
    case SCR_PLAY: play_screen(); break;
    case SCR_SETTINGS: settings_screen(); break;
    default: main_screen(); break;
    }
    menu_end();
}

/* gui_main.c - the raylib window: ui_run() and the screens
 *
 * The window belongs to the main thread (macOS insists); the client's network and tick
 * threads keep running underneath and are only seen through ui_snapshot().
 *
 *   menu      no --name: main menu, 開始遊戲 (host or join), 設定 (gui_menu.c), then ui_connect()
 *   waiting   connecting / lobby (who has joined, the host's 開始) / meshing / countdown (phases 0-3)
 *   match     board, side panel, log, status bar (phase 4; replays too)
 *   results   over the final board (phase 5), with the in-window replay
 */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"
#include "rlgl.h"

Gui g;
void (*gui_extra_draw)(void);

/* ui.h: provided by the interface */
bool (*ui_extra_key)(int ch);
void (*ui_seek)(int32_t tick);
const bool ui_needs_tty = false;
const char *ui_font;

static const char *phase_text[] = {"連線中", "等待其他玩家加入", "玩家互連中", "準備開始", "進行中", "本局結束"};

static void compute_view(void)
{
    make_view(&g.s.world, &g.s.map, g.s.me, &g.v);
    for (int r = 0; r < g.s.map.n; r++)
        g.v.visible[r] |= g.s.watched[r]; /* R6.6: our watch shows the region and its neighbours */
    if (g.s.no_fog)
        for (int r = 0; r < g.s.map.n; r++)
            g.v.visible[r] = true;
}

static void tick_clock(void)
{
    if (g.s.world.tick != g.last_tick) {
        g.last_tick = g.s.world.tick;
        g.tick_at = g.now;
    }
    double speed = 1;
    if (g.s.replay)
        speed = g.s.replay_paused ? 0 : g.s.replay_speed_x4 / 4.0;
    if (g.s.phase != 4)
        speed = 0;
    g.frac = (float)fmin(1.0, fmax(0.0, (g.now - g.tick_at) * speed / (TICK_MS / 1000.0)));
}

/* The room before the match (MSG_LOBBY): seats, who is in, the length; the host's 開始 and address. */
static void lobby_draw(float y)
{
    float W = (float)GetScreenWidth();
    int seats = g.s.lobby_seats;
    if (seats <= 0) {
        text_center("人數到齊、或房主按開始就會開局（空位補電腦玩家）", (Rectangle){0, y, W, FS(20)}, FS(14), C_FAINT);
        return;
    }
    char head[96];
    int minutes = g.s.lobby_ticks ? (int)(g.s.lobby_ticks / TICKS_PER_SEC + 59) / 60
                                  : g.s.lobby_preset == PRESET_STANDARD ? 15 : 5;
    snprintf(head, sizeof head, "%d / %d 人  ·  一局 %d 分鐘", g.s.lobby_n, seats, minutes);
    text_center(head, (Rectangle){0, y - FS(4), W, FS(22)}, FS(17), C_DIM);
    float cw = FS(120), gap = FS(10);
    int per_row = seats > 4 ? (seats + 1) / 2 : seats;
    for (int k = 0; k < seats; k++) {
        int row = k / per_row, col = k % per_row;
        int in_row = row == 0 ? per_row : seats - per_row;
        float x0 = W / 2 - ((float)in_row * cw + (float)(in_row - 1) * gap) / 2;
        Rectangle c = {x0 + (float)col * (cw + gap), y + FS(30) + (float)row * FS(48), cw, FS(38)};
        bool taken = k < g.s.lobby_n;
        bool me = taken && strcmp(g.s.lobby_name[k], g.s.def_name) == 0;
        float round = theme_is_gufeng() ? 0.12f : 0.3f;
        DrawRectangleRounded(c, round, 6, taken ? Fade(me ? C_GOLD : C_PANEL2, me ? 0.9f : 1) : Fade(C_FIELD_BG, 0.6f));
        DrawRectangleRoundedLinesEx(c, round, 6, 1, taken ? C_EDGE : Fade(C_EDGE, 0.4f));
        text_center(taken ? g.s.lobby_name[k] : "空位", c, FS(15), taken ? (me ? C_DARK_TEXT : C_TEXT) : C_FAINT);
    }
    float below = y + FS(30) + (seats > 4 ? 2 : 1) * FS(48) + FS(10);
    if (host_running()) {
        char addrs[4][16], line[160];
        int na = host_addresses(addrs, 4);
        int n = snprintf(line, sizeof line, "其他人用「加入房間」輸入：");
        for (int i = 0; i < na && n < (int)sizeof line; i++)
            n += snprintf(line + n, sizeof line - (size_t)n, "%s%s:%d", i ? "  或  " : "", addrs[i], host_port());
        if (na == 0)
            snprintf(line, sizeof line, "這台電腦沒有區網位址：只能本機加入（127.0.0.1:%d）", host_port());
        text_center(line, (Rectangle){0, below, W, FS(20)}, FS(15), C_TEXT);
        Rectangle go = {W / 2 - FS(150), below + FS(34), FS(300), FS(48)};
        bool can = !host_started();
        const char *lab = host_started() ? "開局中…"
                          : g.s.lobby_n < seats ? "開始（空位補電腦玩家）  Enter"
                                                 : "開始  Enter";
        if (button_colored(go, lab, C_GOLD, can) || (can && (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))))
            host_start_match();
    } else {
        text_center("等待房主開始…", (Rectangle){0, below, W, FS(20)}, FS(15), C_FAINT);
    }
}

void waiting_draw(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    draw_theme_button((Rectangle){W - FS(96), FS(16), FS(80), FS(32)});
    if (IsKeyPressed(KEY_T))
        theme_toggle();
    float cy = H * 0.42f;
    /* logo with a soft glow / subtle ink-wash halo */
    float glow = 0.5f + 0.5f * sinf((float)g.now * 1.6f);
    Color halo = theme_is_gufeng() ? C_BRONZE : C_GOLD;
    DrawCircleGradient((Vector2){W / 2, cy}, FS(220), Fade(halo, (theme_is_gufeng() ? 0.08f : 0.06f) + 0.04f * glow),
                       Fade(halo, 0));
    Vector2 m = text_size("縱橫", FS(110));
    text("縱橫", W / 2 - m.x / 2, cy - m.y / 2 - FS(30), FS(110), theme_is_gufeng() ? C_TEXT : C_GOLD);
    if (theme_is_gufeng()) {
        draw_seal_stamp((Rectangle){W / 2 + m.x / 2 + FS(14), cy - FS(42), FS(42), FS(42)}, "弈", C_SEAL);
    }
    text_center("Zongheng · 即時外交策略", (Rectangle){0, cy + FS(48), W, FS(24)}, FS(16), C_DIM);

    int ph = g.s.phase >= 0 && g.s.phase < 6 ? g.s.phase : 0;
    char status[160];
    int dots = (int)(g.now * 2) % 4;
    snprintf(status, sizeof status, "%s%.*s", g.s.connecting ? "連線到 server 中" : phase_text[ph], dots, "...");
    text_center(status, (Rectangle){0, cy + FS(100), W, FS(28)}, FS(22), C_TEXT);
    if (g.s.connecting || ph == 0) {
        char srv[120];
        snprintf(srv, sizeof srv, "%s @ %s", g.s.def_name, g.s.def_server);
        text_center(srv, (Rectangle){0, cy + FS(134), W, FS(20)}, FS(14), C_FAINT);
    }
    if (ph == 1)
        lobby_draw(cy + FS(134));
    if (g.s.n > 0) { /* players known once the game is set up */
        float x = W / 2 - (float)g.s.n * FS(70) / 2;
        for (int k = 0; k < g.s.n; k++) {
            Rectangle chip = {x + (float)k * FS(70), cy + FS(164), FS(62), FS(30)};
            DrawRectangleRounded(chip, 0.4f, 6, Fade(player_color(k), k == g.s.me ? 0.95f : 0.6f));
            char lab[32];
            snprintf(lab, sizeof lab, "%c %s", pletter(k), g.s.name[k]);
            text_fit(lab, chip.x + FS(6), chip.y + FS(7), FS(13), chip.width - FS(10), C_DARK_TEXT);
        }
    }
    static int last_sec = -1;
    if (g.s.countdown_ms > 0) {
        int sec = (int)((g.s.countdown_ms + 999) / 1000);
        char cd[16];
        snprintf(cd, sizeof cd, "%d", sec);
        float frac = (float)(g.s.countdown_ms % 1000) / 1000.0f;
        float size = FS(60) * (1 + 0.3f * frac);
        Vector2 cm = text_size(cd, size);
        text(cd, W / 2 - cm.x / 2, cy + FS(210), size, Fade(C_GOLD, 0.4f + 0.6f * frac));
        if (sec != last_sec)
            sfx_play(SFX_COUNT);
        last_sec = sec;
    } else {
        last_sec = -1;
    }
    if (g.s.conn_error[0] && !g.s.connecting)
        text_center(g.s.conn_error, (Rectangle){0, cy + FS(210), W, FS(20)}, FS(14), C_RED);
    Rectangle q = {W / 2 - FS(60), H - FS(70), FS(120), FS(38)};
    if (button_colored(q, "離開 Q", C_RED, true) || IsKeyPressed(KEY_Q))
        ui_quit();
}

static void match_draw(void)
{
    bool results = g.s.phase == 5 && !g.hide_results;
    g.blocked = results;
    input_keys();
    map_draw();
    fx_draw_board();
    overlays_draw();
    input_board();
    header_draw();
    side_draw();
    log_draw();
    bar_draw();
    transport_draw();
    map_draw_hover_card();
    fx_draw_overlay();
    if (g.s.phase == 5) {
        g.blocked = false;
        g.in_modal = results;
        results_draw();
        g.in_modal = false;
    }
    modals_draw();
    if (gui_extra_draw && g.modal == MODAL_NONE) {
        g.in_modal = true;
        gui_extra_draw();
        g.in_modal = false;
    } else {
        g.extra = (Rectangle){0};
    }
}

/* TakeScreenshot multiplies the size of a HighDPI framebuffer by the display scale a second time and
 * saves the picture in a corner of a too-large image, so read exactly the framebuffer instead. */
static void screenshot(const char *name)
{
    int w = GetRenderWidth(), h = GetRenderHeight();
    unsigned char *px = rlReadScreenPixels(w, h);
    if (!px)
        return;
    Image img = {px, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    ExportImage(img, name);
    UnloadImage(img);
}

int ui_run(void)
{
    SetTraceLogLevel(LOG_WARNING);
    /* FLAG_WINDOW_HIGHDPI: on a Retina screen we get a framebuffer at the display's real resolution, and
     * raylib scales our drawing (done in window points, as GetScreenWidth and the mouse report them) up
     * to it. Without it macOS stretches a 1x framebuffer and all text comes out blurred. */
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI | FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    InitWindow(1280, 800, "縱橫 Zongheng");
    if (!IsWindowReady()) {
        fprintf(stderr, "zh-gui: cannot open a window\n");
        ui_quit();
        return 1;
    }
    SetWindowMinSize(960, 640);
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);
    font_init(ui_font);
    draw_init();
    sfx_init();
    config_load();
    config_apply();
    input_reset();
    fx_reset();
    g.last_tick = -1;

    int last_phase = -1, last_left = -1;
    bool tried_connect = false, force_login = false;
    /* testing: ZH_GUI_SCREENSHOT=name saves name-1.png, name-2.png ... in the working directory at the
     * seconds listed in ZH_GUI_SCREENSHOT_AT ("3" by default, e.g. "5,20,45"), then quits */
    const char *shot = getenv("ZH_GUI_SCREENSHOT");
    const char *shot_list = getenv("ZH_GUI_SCREENSHOT_AT") ? getenv("ZH_GUI_SCREENSHOT_AT") : "3";
    int shot_n = 0;

    while (!ui_should_exit()) {
        if (WindowShouldClose()) {
            ui_quit();
            break;
        }
        g.now = GetTime();
        g.dt = GetFrameTime();
        g.frame++;
        ui_snapshot(&g.s);
        compute_view();
        tick_clock();

        /* phase changes */
        if (g.s.phase == 4 && last_phase != 4) {
            if (!g.s.replay && last_phase >= 0 && last_phase < 4)
                sfx_play(SFX_GO);
            if (last_phase == 5) { /* a replay started over */
                g.results_seen = false;
                g.hide_results = false;
            }
            if (g.cur < 0 && g.s.map.n > 0)
                g.cur = g.s.map.hq[g.s.me];
        }
        last_phase = g.s.phase;
        if (g.s.phase == 4 && !g.s.replay) {
            int left = (g.s.params.match_ticks - g.s.world.tick) / TICKS_PER_SEC;
            if (left != last_left && left <= 10 && left > 0)
                sfx_play(SFX_COUNT);
            last_left = left;
        }

        /* connect straight away when the command line named us; the form otherwise */
        if (!g.s.need_login && !tried_connect && g.s.phase == 0 && !g.s.connecting) {
            tried_connect = true;
            ui_connect(g.s.def_name, g.s.def_server);
        }
        if (g.s.phase == 0 && !g.s.connecting && g.s.conn_error[0] && tried_connect)
            force_login = true; /* it failed: let them fix the address */
        bool login = (g.s.need_login || force_login) && g.s.phase == 0 && !g.s.connecting;

        if (IsKeyPressed(KEY_F11))
            settings_toggle_fullscreen();
        layout_compute();
        g.mouse_taken = false;
        fx_events();
        fx_update(g.dt);
        if (!login && g.s.phase >= 4 && g.s.map.n > 0)
            map_prepare_3d();
        g.hover = g.s.phase >= 4 ? cell_at(GetMousePosition()) : -1;

        BeginDrawing();
        ClearBackground(C_BG);
        draw_background();
        if (login)
            menu_draw();
        else if (g.s.phase < 4 || g.s.map.n == 0)
            waiting_draw();
        else
            match_draw();
        widgets_frame_end();
        EndDrawing();
        font_frame_end();

        if (shot) {
            if (getenv("ZH_GUI_AUTOREPLAY") && g.s.phase == 5 && g.s.can_replay && !g.s.local_replay)
                ui_replay_start(); /* testing: press 觀看本局重播 by itself */
            const char *p = shot_list;
            for (int i = 0; i < shot_n && p; i++) {
                p = strchr(p, ',');
                p = p ? p + 1 : NULL;
            }
            if (!p) {
                ui_quit();
            } else if (g.now > atof(p)) {
                char name[128];
                snprintf(name, sizeof name, "%s-%d.png", shot, ++shot_n);
                screenshot(name);
            }
        }
    }
    host_stop(); /* our own room closes with the window */
    config_save();
    sfx_free();
    map_free();
    draw_free();
    font_free();
    CloseWindow();
    return 0;
}

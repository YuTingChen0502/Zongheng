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
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#endif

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
static double rematch_connect_at; /* host rematch: wait for the fresh zh-server to listen */
static bool force_login;          /* show the menu (after a connection error or returning to menu) */
static bool in_rematch;           /* waiting_draw() hint: waiting for the next match */

static void reset_gui_match(void)
{
    g.last_tick = -1;
    g.cur = -1;
    g.hide_results = false;
    g.results_seen = false;
    g.log_scroll = 0;
    input_reset();
    fx_reset();
    intro_reset();
}

void gui_rematch(void)
{
    char name[NAME_LEN + 1], srv[80];
    snprintf(name, sizeof name, "%s", g.s.def_name);
    snprintf(srv, sizeof srv, "%s", g.s.def_server);
    bool was_host = host_was_used();
    ui_reset();
    reset_gui_match();
    force_login = false;
    in_rematch = true;
    if (was_host) {
        host_stop();
        char err[160];
        if (host_launch(cfg.host_seats, cfg.host_standard, cfg.host_map, cfg.host_intro, cfg.host_port, err, sizeof err)) {
            rematch_connect_at = g.now + 0.5;
        } else {
            in_rematch = false;
            force_login = true;
        }
    } else {
        ui_connect(name, srv);
    }
}

void gui_to_menu(void)
{
    rematch_connect_at = 0;
    in_rematch = false;
    host_stop();
    host_clear_used();
    ui_reset();
    reset_gui_match();
    force_login = true;
}

static void compute_view(void)
{
    make_view(&g.s.world, &g.s.map, g.s.me, &g.v);
    for (int r = 0; r < g.s.map.n; r++)
        g.v.visible[r] |= g.s.watched[r]; /* R6.6: our watch shows the region and its neighbours */
    if (g.s.no_fog || intro_reveal()) /* the intro's opening scenes: before tick 0 nothing is secret yet */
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

void waiting_draw(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    menu_begin();
    menu_theme_button();
    menu_end();
    if (IsKeyPressed(KEY_T))
        theme_toggle();
    if (g.s.phase == 1 && g.s.lobby_seats > 0 && !g.s.connecting) { /* the room: who is in, the host's 開始 */
        menu_begin();
        lobby_card();
        menu_end();
        return;
    }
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
    const char *base = rematch_connect_at > 0           ? "正在建立新房間"
                       : g.s.connecting && in_rematch   ? "等待房主開啟下一局"
                       : g.s.connecting                 ? "連線到 server 中"
                                                        : phase_text[ph];
    snprintf(status, sizeof status, "%s%.*s", base, dots, "...");
    text_center(status, (Rectangle){0, cy + FS(100), W, FS(28)}, FS(22), C_TEXT);
    if (g.s.connecting || ph == 0) {
        char srv[120];
        snprintf(srv, sizeof srv, "%s @ %s", g.s.def_name, g.s.def_server);
        text_center(srv, (Rectangle){0, cy + FS(134), W, FS(20)}, FS(14), C_FAINT);
    }
    if (ph == 1)
        text_center("人數到齊、或房主按開始就會開局（空位補電腦玩家）", (Rectangle){0, cy + FS(134), W, FS(20)}, FS(15),
                    C_DIM);
    if (g.s.n > 0) { /* players known once the game is set up */
        float x = W / 2 - (float)g.s.n * FS(70) / 2;
        for (int k = 0; k < g.s.n; k++) {
            Rectangle chip = {x + (float)k * FS(70), cy + FS(164), FS(62), FS(30)};
            DrawRectangleRounded(chip, 0.4f, 6, Fade(player_color(k), k == g.s.me ? 0.95f : 0.6f));
            char lab[32];
            snprintf(lab, sizeof lab, "%s", pname(k));
            text_fit(lab, chip.x + FS(6), chip.y + FS(7), FS(13), chip.width - FS(10), C_DARK_TEXT);
        }
    }
    static int last_sec = -1;
    if (g.s.countdown_ms > 0) {
        int sec = (int)((g.s.countdown_ms + 999) / 1000);
        char cd[16];
        snprintf(cd, sizeof cd, "%d", sec);
        float frac = (float)(g.s.countdown_ms % 1000) / 1000.0f;
        /* Fixed size so the 3s countdown doesn't bake dozens of CJK font atlases across fractional sizes */
        float size = FS(74);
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
    if (ph == 0 && (g.s.connecting || rematch_connect_at > 0)) {
        Rectangle back = {W / 2 - FS(135), H - FS(70), FS(130), FS(38)};
        Rectangle q = {W / 2 + FS(5), H - FS(70), FS(130), FS(38)};
        if (button(back, "返回選單", true, false) || IsKeyPressed(KEY_ESCAPE))
            gui_to_menu();
        if (button_colored(q, "離開", C_RED, true) || IsKeyPressed(KEY_Q))
            ui_quit();
    } else {
        Rectangle q = {W / 2 - FS(60), H - FS(70), FS(120), FS(38)};
        if (button_colored(q, "離開", C_RED, true) || IsKeyPressed(KEY_Q))
            ui_quit();
    }
}

static void match_draw(void)
{
    bool results = g.s.phase == 5 && !g.hide_results;
    g.blocked = results || intro_active(); /* the intro has the board until it ends or is skipped */
    if (!intro_active())
        input_keys();
    map_draw();
    fx_draw_board();
    overlays_draw();
    splitter_input();
    input_board();
    header_draw();
    side_draw();
    log_draw();
    splitter_draw();
    bar_draw();
    transport_draw();
    map_draw_hover_card();
    fx_draw_overlay();
    intro_draw();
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

static bool str_contains_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return false;
    size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nlen && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nlen)
            return true;
    }
    return false;
}

static bool likely_sw_renderer_pre_init(void)
{
    const char *sw = getenv("LIBGL_ALWAYS_SOFTWARE");
    if (sw && sw[0] && strcmp(sw, "0") != 0 && strcmp(sw, "false") != 0)
        return true;
    const char *gd = getenv("GALLIUM_DRIVER");
    if (gd && (str_contains_ci(gd, "llvmpipe") || str_contains_ci(gd, "softpipe") || str_contains_ci(gd, "swrast")))
        return true;
#ifdef __linux__
    /* On WSL2 without /dev/dri/renderD128 and without an explicit GALLIUM_DRIVER override,
     * Mesa GLX defaults to llvmpipe. Skip 4x MSAA on the window to avoid 4x software fill cost. */
    if (!gd && access("/dev/dri/renderD128", F_OK) != 0 && access("/dev/dxg", F_OK) == 0)
        return true;
#endif
    return false;
}

int ui_run(void)
{
    SetTraceLogLevel(LOG_WARNING);
    /* FLAG_WINDOW_HIGHDPI: on a Retina screen we get a framebuffer at the display's real resolution, and
     * raylib scales our drawing (done in window points, as GetScreenWidth and the mouse report them) up
     * to it. Without it macOS stretches a 1x framebuffer and all text comes out blurred. */
    /* settings first: 畫質 decides the window's multisampling, which is fixed once it is open */
    config_load();
    unsigned int flags = FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI | FLAG_VSYNC_HINT;
    const char *q = getenv("ZH_QUALITY");
    bool low = q ? strcmp(q, "low") == 0
                 : cfg.quality == QUALITY_LOW || (cfg.quality == QUALITY_AUTO && likely_sw_renderer_pre_init());
    if (!low) /* 4x MSAA on a CPU renderer is 4x the fill cost for every pixel of the window */
        flags |= FLAG_MSAA_4X_HINT;
    SetConfigFlags(flags);
    gfx_detect_begin();
    InitWindow(1280, 800, "縱橫 Zongheng");
    gfx_detect_end();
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
    config_apply();
    input_reset();
    fx_reset();
    g.last_tick = -1;

    int last_phase = -1, last_left = -1;
    bool tried_connect = false;
    force_login = false;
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
        g.sw_renderer = gfx_low(); /* 畫質：低 (or a CPU renderer on 自動): the board's cheaper paths */
        ui_snapshot(&g.s);
        intro_update();
        compute_view();
        tick_clock();

        /* phase changes */
        if (g.s.phase == 4 && last_phase != 4) {
            if (!g.s.replay && last_phase >= 0 && last_phase < 4 && g.s.countdown_ms <= 0)
                sfx_play(SFX_GO); /* else gui_intro.c sounds it when the countdown runs out */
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

        /* host rematch: connect once the fresh zh-server has opened its port */
        if (rematch_connect_at > 0 && g.now >= rematch_connect_at) {
            rematch_connect_at = 0;
            if (!host_alive()) {
                in_rematch = false;
                force_login = true;
            } else {
                char addr[32];
                snprintf(addr, sizeof addr, "127.0.0.1:%d", host_port());
                ui_connect(cfg.name[0] ? cfg.name : g.s.def_name, addr);
            }
        }
        if (g.s.phase >= 1)
            in_rematch = false;

        /* connect straight away when the command line named us; the form otherwise */
        if (!g.s.need_login && !tried_connect && g.s.phase == 0 && !g.s.connecting && rematch_connect_at == 0) {
            tried_connect = true;
            ui_connect(g.s.def_name, g.s.def_server);
        }
        if (g.s.phase == 0 && !g.s.connecting && rematch_connect_at == 0 && g.s.conn_error[0]) {
            in_rematch = false;
            force_login = true; /* it failed: let them fix the address or retry */
        }
        bool login = (g.s.need_login || force_login) && g.s.phase == 0 && !g.s.connecting && rematch_connect_at == 0;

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
        sfx_flush();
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

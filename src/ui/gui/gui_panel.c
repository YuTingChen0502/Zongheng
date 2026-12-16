/* gui_panel.c - header, side panel, log, status bar, replay transport */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

/* ---------- header ---------- */

void header_draw(void)
{
    const World *w = &g.s.world;
    const Params *p = &g.s.params;
    Rectangle h = g.header;
    DrawRectangleRec(h, C_HEADER_BG);
    DrawLineEx((Vector2){0, h.height}, (Vector2){h.width, h.height}, theme_is_gufeng() ? FS(1.4f) : 1.0f,
               Fade(C_EDGE, 0.85f));
    text("縱橫", FS(18), FS(10), FS(30), theme_is_gufeng() ? C_TEXT : C_GOLD);
    float sub_x = FS(92);
    if (theme_is_gufeng()) {
        draw_seal_stamp((Rectangle){FS(86), FS(14), FS(24), FS(24)}, "弈", C_SEAL);
        sub_x = FS(118);
    }
    text(g.s.spectator ? "觀戰（即時）" : g.s.replay ? (g.s.local_replay ? "重播：剛才這一局" : "重播") : "即時外交策略", sub_x,
         FS(18), FS(16), C_DIM);

    if (g.s.phase >= 4 && p->match_ticks > 0) {
        int left = (p->match_ticks - w->tick) / TICKS_PER_SEC;
        if (left < 0)
            left = 0;
        char clock[32];
        snprintf(clock, sizeof clock, "%02d:%02d", left / 60, left % 60);
        bool endgame = w->tick >= p->match_ticks - p->endgame_ticks;
        bool last10 = left <= 10 && g.s.phase == 4;
        float cx = h.width / 2;
        float pulse = last10 ? 1.0f + 0.08f * sinf((float)g.now * 10) : 1.0f;
        Vector2 m = text_size(clock, FS(30) * pulse);
        text(clock, cx - m.x / 2, FS(6), FS(30) * pulse, last10 ? C_RED : C_TEXT);
        /* every owned castle grows on the same beat (R2.x spawn_interval): one countdown for all of them */
        if (p->spawn_interval > 0 && g.s.phase == 4) {
            int iv = p->spawn_interval;
            int rem = (iv - w->tick % iv + TICKS_PER_SEC - 1) / TICKS_PER_SEC;
            char sp[32];
            snprintf(sp, sizeof sp, "產兵 %d 秒", rem);
            text_right(sp, cx - m.x / 2 - FS(20), FS(15), FS(16), C_DIM);
        }
        /* match progress, endgame stretch in red */
        Rectangle bar = {cx - FS(150), FS(44), FS(300), FS(5)};
        DrawRectangleRounded(bar, 1, 4, C_TRACK_BG);
        float eg = fmaxf(0, 1.0f - (float)p->endgame_ticks / (float)p->match_ticks);
        DrawRectangleRounded((Rectangle){bar.x + bar.width * eg, bar.y, bar.width * (1 - eg), bar.height}, 1, 4,
                             Fade(C_RED, 0.35f));
        float prog = fminf(1, (float)w->tick / (float)p->match_ticks);
        DrawRectangleRounded((Rectangle){bar.x, bar.y, bar.width * prog, bar.height}, 1, 4, endgame ? C_RED : C_GOLD);
        if (endgame) {
            char eg_text[48];
            snprintf(eg_text, sizeof eg_text, "收網中 得分 ×%d", p->endgame_mult);
            Rectangle tag = {cx + m.x / 2 + FS(16), FS(12), text_size(eg_text, FS(16)).x + FS(20), FS(28)};
            DrawRectangleRounded(tag, theme_is_gufeng() ? 0.16f : 0.5f, 6,
                                 Fade(C_RED, 0.80f + 0.20f * sinf((float)g.now * 5)));
            text_center(eg_text, tag, FS(16), WHITE);
        }
    }

    float bx = h.width - FS(14);
    Rectangle q = {bx - FS(84), FS(8), FS(84), FS(40)};
    bool live_match = !g.s.replay && g.s.phase == 4;
    if (live_match ? button(q, "選單", true, false) : button_colored(q, "離開", C_RED, true))
        open_pause();
    if (live_match && mouse_in(q) && ui_live())
        tooltip("繼續、設定、離開（Esc）");
    Rectangle snd = {q.x - FS(104), FS(8), FS(96), FS(40)};
    if (button(snd, g.muted ? "音效 關" : "音效 開", true, !g.muted))
        g.muted = !g.muted;
    if (mouse_in(snd) && ui_live())
        tooltip("切換音效（S）");
    Rectangle thm = {snd.x - FS(104), FS(8), FS(96), FS(40)};
    draw_theme_button(thm);
}

/* ---------- side panel ---------- */

static float section(const char *title, float x, float y, float w)
{
    text(title, x, y, FS(16), C_DIM);
    DrawLineEx((Vector2){x + text_size(title, FS(16)).x + FS(10), y + FS(10)}, (Vector2){x + w, y + FS(10)}, 1,
               Fade(C_EDGE, 0.7f));
    return y + FS(26);
}

static int score_order(int *order)
{
    for (int k = 0; k < g.s.n; k++)
        order[k] = k;
    for (int i = 1; i < g.s.n; i++) /* by score, ties by id (R1.4) */
        for (int j = i; j > 0 && ui_final_score(&g.s, order[j]) > ui_final_score(&g.s, order[j - 1]); j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    return g.s.n;
}

static void fmt_score(int64_t s, char *out, size_t n)
{
    snprintf(out, n, "%lld.%02lld", (long long)(s / CENTI), (long long)(s % CENTI));
}

static float scoreboard(float x, float y, float w)
{
    const World *wd = &g.s.world;
    y = section("積分榜", x, y, w);
    int order[MAX_P];
    score_order(order);
    float row = g.s.n > 6 ? FS(26) : FS(30);
    float ty = (row - FS(2) - FS(17)) / 2; /* text inset in a row */
    int nspot = 0; /* when everyone is tied the spotlight is on everyone: no tag then */
    for (int k = 0; k < g.s.n; k++)
        nspot += g.v.spotlit[k] && wd->score[k] > 0;
    for (int i = 0; i < g.s.n; i++) {
        int k = order[i];
        Rectangle r = {x, y, w, row - FS(2)};
        bool me = k == g.s.me;
        if (me)
            DrawRectangleRounded(r, 0.4f, 6, Fade(player_color(k), 0.16f));
        char rank[4];
        snprintf(rank, sizeof rank, "%d", i + 1);
        text(rank, x + FS(6), y + ty + FS(1), FS(15), C_FAINT);
        Vector2 dot = {x + FS(32), y + (row - FS(2)) / 2};
        DrawCircleV(dot, FS(10), player_color(k));
        char lt[4] = {pletter(k), 0};
        text_center(lt, (Rectangle){dot.x - FS(10), dot.y - FS(10), FS(20), FS(20)}, FS(14), on_player());
        text_fit(g.s.name[k], x + FS(50), y + ty, FS(18), w * 0.40f,
                 (wd->offline[k] || wd->eliminated[k]) ? C_FAINT : C_TEXT);
        /* one tag at most, and only for something out of the ordinary */
        float tx = x + FS(50) + w * 0.42f;
        if (wd->eliminated[k])
            text("淘汰", tx, y + ty + FS(1), FS(15), C_RED);
        else if (wd->offline[k])
            text("離線", tx, y + ty + FS(1), FS(15), C_RED);
        else if (wd->tick < wd->exposed_until[k])
            text("倒戈曝光", tx, y + ty + FS(1), FS(15), C_RED);
        else if (g.v.spotlit[k] && wd->score[k] > 0 && nspot < g.s.n)
            text("領先·全場可見", tx, y + ty + FS(1), FS(15), C_GOLD);
        else if (!g.s.replay && k != g.s.me && !(wd->allow[g.s.me] >> k & 1))
            text("不准加入", tx, y + ty + FS(1), FS(15), C_FAINT);
        char sc[24];
        fmt_score(ui_final_score(&g.s, k), sc, sizeof sc);
        text_right(sc, x + w - FS(8), y + ty, FS(17), C_TEXT);
        if (mouse_in(r) && ui_live()) {
            char tip[160];
            snprintf(tip, sizeof tip, "%c %s：%s 分%s%s%s", pletter(k), g.s.name[k], sc,
                     g.v.spotlit[k] && wd->score[k] > 0 ? "\n領先者：這位玩家的人馬所有人都看得到" : "",
                     wd->tick < wd->exposed_until[k] ? "\n剛倒戈：一段時間內全場都看得到這位玩家" : "",
                     wd->line[k] >= 0 ? "\n正在講密線" : "");
            tooltip(tip);
        }
        y += row;
    }
    return y + FS(6);
}

/* one status line: a coloured label, then plain text */
static float status_line(float x, float y, float w, const char *label, Color lc, const char *body)
{
    text(label, x, y, FS(15), lc);
    text_fit(body, x + FS(50), y, FS(15), w - FS(50), C_TEXT);
    return y + FS(22);
}

static float me_block(float x, float y, float w)
{
    const World *wd = &g.s.world;
    int me = g.s.me;
    y = section(g.s.replay ? "焦點玩家" : "你", x, y, w);
    Color pc = player_color(me);
    Rectangle chip = {x, y, FS(36), FS(36)};
    DrawRectangleRounded(chip, 0.3f, 6, pc);
    char lt[4] = {pletter(me), 0};
    text_center(lt, chip, FS(20), on_player());
    text_fit(g.s.name[me], x + FS(46), y - FS(2), FS(20), w * 0.45f, C_TEXT);
    int castles = 0;
    for (int r = 0; r < g.s.map.n; r++)
        castles += wd->region[r].owner == me;
    char units[48];
    snprintf(units, sizeof units, "兵 %d　城 %d", engine_total_units(wd, me), castles);
    text(units, x + FS(46), y + FS(21), FS(15), C_DIM);

    /* hand (R6.6): each card is the button that plays it; one still on its way shows as ? */
    float cx = x + w;
    int hc = wd->hand_count[me];
    for (int i = hc - 1; i >= 0 && i < 4; i--) {
        bool known = i < g.s.nhand;
        bool watch = known && g.s.hand[i] == CARD_WATCH;
        Rectangle card = {cx - FS(80), y, FS(76), FS(36)};
        cx -= FS(82);
        Color cc = !known ? C_FAINT : watch ? C_GOLD : C_MAGENTA;
        bool can = known && !g.s.replay && g.s.phase == 4;
        const char *lab = !known ? "?" : watch ? "監視 W" : "監聽 E";
        if (can ? button_colored(card, lab, cc, true) : (button_colored(card, lab, cc, false), false)) {
            if (watch)
                act_watch(g.cur);
            else
                act_mode(MODE_TAP1);
        }
        if (mouse_in(card) && ui_live())
            tooltip(!known ? "卡種還在路上"
                    : watch ? "監視游標所在城（W）：它和鄰城一段時間內可見，從那裡出發的行軍會露出目的地"
                            : "監聽兩人的密線（E）：他們的訊息會複製給你，對方可能聽到雜音");
    }
    y += FS(46);

    /* what is going on for us right now; nothing listed when nothing is */
    char b[96];
    if (g.s.watch_until > wd->tick) {
        snprintf(b, sizeof b, "剩 %d 秒", (g.s.watch_until - wd->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        y = status_line(x, y, w, "監視", C_GOLD, b);
    }
    for (int i = 0; i < g.s.ntap; i++) {
        bool dup = false; /* several cards on one pair: show the one that lasts longest */
        for (int j = 0; j < g.s.ntap; j++)
            if (j != i && g.s.tap[j].a == g.s.tap[i].a && g.s.tap[j].b == g.s.tap[i].b &&
                (g.s.tap[j].until > g.s.tap[i].until || (g.s.tap[j].until == g.s.tap[i].until && j < i)))
                dup = true;
        if (dup)
            continue;
        snprintf(b, sizeof b, "%c↔%c 的密線，剩 %d 秒", pletter(g.s.tap[i].a), pletter(g.s.tap[i].b),
                 (g.s.tap[i].until - wd->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        y = status_line(x, y, w, "監聽", C_MAGENTA, b);
    }
    /* alliances we are in (R4.3), leader first */
    int shown = 0;
    for (int i = 0; i < MAX_P && shown < 2; i++) {
        const Alliance *al = &wd->alliance[i];
        bool in = al->used && al->leader == me;
        for (int j = 0; al->used && j < al->nmembers; j++)
            in = in || al->members[j] == me;
        if (!in)
            continue;
        char where[16], who[48];
        if (al->region == MARCHING)
            snprintf(where, sizeof where, "行軍中");
        else
            gui_region_name(al->region, where);
        int n = snprintf(who, sizeof who, "%c", pletter(al->leader));
        for (int j = 0; j < al->nmembers && n < (int)sizeof who - 3; j++)
            n += snprintf(who + n, sizeof who - (size_t)n, "+%c", pletter(al->members[j]));
        snprintf(b, sizeof b, "%s 在 %s（%c 帶頭）", who, where, pletter(al->leader));
        y = status_line(x, y, w, "聯手", C_GREEN, b);
        shown++;
    }
    if (!g.s.replay) {
        int peer = wd->line[me];
        if (peer >= 0) {
            snprintf(b, sizeof b, "與 %c %s %s", pletter(peer), g.s.name[peer],
                     g.s.voice_on ? "語音中（V 關麥克風）" : "（V 開語音，M 傳話）");
            y = status_line(x, y, w, "密線", C_MAGENTA, b);
        }
    }
    return y + FS(6);
}

static float actions(float x, float y, float w)
{
    y = section("行動", x, y, w);
    bool live = g.s.phase == 4 && !g.s.replay && !g.s.world.eliminated[g.s.me];
    int cur = g.cur;
    bool in_line = g.s.world.line[g.s.me] >= 0;
    const char *pct_label = g.send_pct == 50 ? "派兵：一半" : "派兵：全部";
    struct {
        const char *label, *tip;
        Color tint;
    } b[6] = {
        {"聯手 A", "選游標那座城裡的一方加入；人不在那裡就先派過去，抵達時聯手（R4.2）", C_GREEN},
        {"倒戈 D", "離開所有聯手並立刻開火：不拿戰功且全場曝光（R4.7）", C_RED},
        {"允許 P", "選一位玩家，允許/取消他加入你（R4.1）", C_GREEN},
        {in_line ? "掛斷 C" : "密線 C", "打密線給一位玩家，或掛斷目前的密線（R6.4）；通話中按 V 開語音（需要 sox）",
         C_MAGENTA},
        {"傳話 M", "在密線上傳一句話（直接送到對方，不經過 server）", C_MAGENTA},
        {pct_label, "拖曳派兵時預設帶走一半或全部（快捷鍵 /；數字鍵可指定人數）", C_BLUE},
    };
    float bw = (w - FS(8) * 2) / 3, bh = FS(40);
    for (int i = 0; i < 6; i++) {
        Rectangle r = {x + (float)(i % 3) * (bw + FS(8)), y + (float)(i / 3) * (bh + FS(8)), bw, bh};
        bool en = live && (i != 4 || in_line);
        if (button_colored(r, b[i].label, b[i].tint, en)) {
            switch (i) {
            case 0: act_join(cur); break;
            case 1: act_defect(); break;
            case 2: act_mode(MODE_ALLOW); break;
            case 3: act_mode(MODE_CALL); break;
            case 4: act_compose(); break;
            case 5:
                g.send_pct = g.send_pct == 50 ? 100 : 50;
                flash(g.send_pct == 50 ? "預設派兵：一半" : "預設派兵：全部");
                break;
            }
        }
        if (mouse_in(r) && ui_live())
            tooltip(b[i].tip);
    }
    y += 2 * (bh + FS(8));
    /* whom we let join us (R4.1): say so only when it is not everyone */
    if (!g.s.replay) {
        char allow[32] = "";
        int n = 0, ok = 0, others = 0;
        for (int k = 0; k < g.s.n; k++) {
            if (k == g.s.me || g.s.world.eliminated[k])
                continue;
            others++;
            if (g.s.world.allow[g.s.me] >> k & 1) {
                n += snprintf(allow + n, sizeof allow - (size_t)n, "%c ", pletter(k));
                ok++;
            }
        }
        char line[64];
        if (ok == 0)
            snprintf(line, sizeof line, "目前不讓任何人加入你（P 修改）");
        else if (ok < others)
            snprintf(line, sizeof line, "只讓 %s加入你（P 修改）", allow);
        else
            line[0] = '\0';
        if (line[0])
            text(line, x, y, FS(15), C_DIM);
        y += FS(22);
    }
    return y;
}

static float replay_controls(float x, float y, float w)
{
    y = section("視角", x, y, w);
    float bw = (w - FS(6) * 3) / 4, bh = FS(36);
    for (int k = 0; k < g.s.n; k++) {
        Rectangle r = {x + (float)(k % 4) * (bw + FS(6)), y + (float)(k / 4) * (bh + FS(6)), bw, bh};
        char lab[32];
        bool letter_only = g.s.name[k][0] == pletter(k) && g.s.name[k][1] == '\0'; /* .zhlog names */
        snprintf(lab, sizeof lab, letter_only ? "%c" : "%c %s", pletter(k), g.s.name[k]);
        if (button_colored(r, lab, player_color(k), k != g.s.me) && ui_extra_key)
            for (int i = 0; i < (k - g.s.me + g.s.n) % g.s.n; i++)
                ui_extra_key('\t');
    }
    y += (float)((g.s.n + 3) / 4) * (bh + FS(6));
    Rectangle fog = {x, y, w, bh};
    if (button(fog, g.s.no_fog ? "全知視角（V 切換成玩家視角）" : "玩家視角（V 切換成全知）", true, g.s.no_fog) &&
        ui_extra_key)
        ui_extra_key('v');
    return y + bh + FS(10);
}

void side_draw(void)
{
    Rectangle r = g.side;
    panel(r, C_PANEL);
    float x = r.x + FS(14), w = r.width - FS(28), y = r.y + FS(10);
    y = scoreboard(x, y, w);
    y = me_block(x, y, w);
    float room = r.y + r.height - y;
    if (g.s.replay) {
        if (room > FS(80))
            replay_controls(x, y, w);
    } else if (room > FS(140)) {
        actions(x, y, w);
    }
}

/* ---------- log ---------- */

/* lines the board shows better (tick_thread.c writes them for the terminal client too) */
static bool log_is_noise(const char *l)
{
    return strstr(l, "目的地不明") || strstr(l, " 抵達 ") || strncmp(l, "城池產兵", strlen("城池產兵")) == 0;
}

void log_draw(void)
{
    Rectangle r = g.log;
    panel(r, C_PANEL);
    float x = r.x + FS(14), w = r.width - FS(28);
    float y = section("戰報", x, r.y + FS(8), w);
    float line = FS(22);
    int rows = (int)((r.y + r.height - FS(8) - y) / line);
    if (rows < 1)
        return;
    if (mouse_in(r) && ui_live()) {
        float wheel = GetMouseWheelMove();
        g.log_scroll += (int)(wheel * 2);
    }
    /* the board already shows marches leaving, arriving and castles growing: leave those lines out here */
    static int keep[UI_LOG_LINES];
    int nk = 0;
    for (int i = 0; i < g.s.nlog; i++)
        if (!log_is_noise(g.s.log[i]))
            keep[nk++] = i;
    int maxscroll = nk > rows ? nk - rows : 0;
    if (g.log_scroll > maxscroll)
        g.log_scroll = maxscroll;
    if (g.log_scroll < 0)
        g.log_scroll = 0;
    int last = nk - g.log_scroll;
    int first = last > rows ? last - rows : 0;
    for (int q = first; q < last; q++) {
        int i = keep[q];
        Color c = tone_color(g.s.tone[i]);
        float yy = y + (float)(q - first) * line;
        DrawRectangle((int)x, (int)(yy + FS(3)), (int)FS(3), (int)(line - FS(6)), Fade(c, 0.8f));
        float drawn = text_fit(g.s.log[i], x + FS(9), yy, FS(16), w - FS(10), c);
        Rectangle lr = {x, yy, w, line};
        if (mouse_in(lr) && ui_live() && drawn >= w - FS(30))
            tooltip(g.s.log[i]);
    }
    if (g.log_scroll > 0) {
        char b[32];
        snprintf(b, sizeof b, "↑ 往上 %d 行（滾輪）", g.log_scroll);
        text_right(b, x + w, r.y + FS(8), FS(15), C_FAINT);
    }
}

/* ---------- status bar ---------- */

void bar_draw(void)
{
    Rectangle b = g.bar;
    DrawRectangleRec(b, C_BAR_BG);
    DrawLineEx((Vector2){0, b.y}, (Vector2){b.width, b.y}, 1, Fade(C_BRONZE, 0.7f));
    float y = b.y + (b.height - FS(15)) / 2 - FS(1);
    if (g.s.replay || g.s.replay_status[0]) { /* a replay, or zh-lab (no network to show) */
        text_fit(g.s.replay_status, FS(12), y, FS(15), b.width - FS(24), C_CYAN);
        return;
    }
    float x = FS(14);
    char t[96];
    if (g.s.waiting_on >= 0)
        snprintf(t, sizeof t, "● 等待 %c %s", pletter(g.s.waiting_on), g.s.name[g.s.waiting_on]);
    else
        snprintf(t, sizeof t, "● 連線正常");
    text(t, x, y, FS(15), g.s.waiting_on >= 0 ? C_GOLD : C_GREEN);
    x += text_size(t, FS(15)).x + FS(18);
    snprintf(t, sizeof t, "直連 %d/%d", g.s.peers_up, g.s.n > 0 ? g.s.n - 1 : 0);
    text(t, x, y, FS(15), g.s.n > 0 && g.s.peers_up < g.s.n - 1 ? C_GOLD : C_DIM);
    x += text_size(t, FS(15)).x + FS(18);
    if (!g.s.server_alive)
        snprintf(t, sizeof t, "server 離線");
    else if (g.s.server_rtt >= 0)
        snprintf(t, sizeof t, "server %dms", g.s.server_rtt);
    else
        snprintf(t, sizeof t, "server 正常");
    text(t, x, y, FS(15), g.s.server_alive ? C_DIM : C_RED);
    x += text_size(t, FS(15)).x + FS(18);
    snprintf(t, sizeof t, "對帳 %s", g.s.desync ? "不一致!" : "一致");
    text(t, x, y, FS(15), g.s.desync ? C_RED : C_DIM);
    x += text_size(t, FS(15)).x + FS(18);
    /* 5.12: every player's round trip, in full on hover; on the bar only the links that need attention
     * (over 150 ms, relayed through the server, or down) */
    char all[256];
    int na = snprintf(all, sizeof all, "第 %d 拍\n各玩家延遲：", g.s.world.tick);
    for (int k = 0; k < g.s.n; k++) {
        if (k == g.s.me)
            continue;
        bool relayed = (g.s.relayed >> k) & 1;
        if (g.s.rtt[k] >= 0)
            snprintf(t, sizeof t, "%c %dms", pletter(k), g.s.rtt[k]);
        else if (relayed) /* no direct link: the server relays (5.7) */
            snprintf(t, sizeof t, "%c 經 server 轉送", pletter(k));
        else
            snprintf(t, sizeof t, "%c 未連上", pletter(k));
        if (na < (int)sizeof all - 24)
            na += snprintf(all + na, sizeof all - (size_t)na, "%s%s", k == (g.s.me == 0 ? 1 : 0) ? "" : "、", t);
        if (g.s.rtt[k] < 0 || g.s.rtt[k] > 150) {
            text(t, x, y, FS(15), C_GOLD);
            x += text_size(t, FS(15)).x + FS(12);
        }
    }
    Rectangle net = {0, b.y, x, b.height};
    if (mouse_in(net) && ui_live())
        tooltip(all);
    const char *help = "Enter 選取/出發  數字 人數  右鍵 選單  Esc 取消  Q 離開";
    if (x + FS(24) + text_size(help, FS(15)).x < b.width)
        text_right(help, b.width - FS(14), y, FS(15), C_FAINT);
}

/* ---------- replay transport ---------- */

static bool dragging;
static float drag_p;

void transport_draw(void)
{
    if (!g.s.replay)
        return;
    Rectangle t = g.transport;
    DrawRectangleRec(t, C_TRANSPORT_BG);
    DrawLineEx((Vector2){0, t.y}, (Vector2){t.width, t.y}, 1, Fade(C_BRONZE, 0.7f));
    float x = FS(14), y = t.y + FS(12), bh = FS(34);
    struct {
        const char *label;
        int key;
        float w;
    } b[] = {
        {"從頭", 0, 58},     {"−10 秒", '[', 70}, {"上一拍", ',', 66}, {g.s.replay_paused ? "播放" : "暫停", ' ', 70},
        {"下一拍", '.', 66}, {"+10 秒", ']', 70}, {"慢", '-', 40},     {"快", '+', 40},
    };
    for (size_t i = 0; i < sizeof b / sizeof b[0]; i++) {
        Rectangle r = {x, y, FS(b[i].w), bh};
        if (button(r, b[i].label, true, b[i].key == ' ' && !g.s.replay_paused)) {
            if (b[i].key == 0) {
                if (ui_seek)
                    ui_seek(0);
            } else if (ui_extra_key) {
                ui_extra_key(b[i].key);
            }
        }
        x += FS(b[i].w) + FS(6);
    }
    char sp[16];
    int x4 = g.s.replay_speed_x4;
    if (x4 % 4)
        snprintf(sp, sizeof sp, "%.2gx", x4 / 4.0);
    else
        snprintf(sp, sizeof sp, "%dx", x4 / 4);
    text(sp, x + FS(4), y + FS(8), FS(16), C_GOLD);
    x += FS(56);

    /* timeline */
    int32_t total = g.s.replay_ticks > 0 ? g.s.replay_ticks : 1;
    Rectangle line = {x, y + bh / 2 - FS(4), t.width - x - FS(110), FS(8)};
    Rectangle hit = {line.x, y, line.width, bh};
    DrawRectangleRounded(line, 1, 6, C_TRACK_BG);
    float eg = fmaxf(0, 1.0f - (float)g.s.params.endgame_ticks / (float)total);
    DrawRectangleRounded((Rectangle){line.x + line.width * eg, line.y, line.width * (1 - eg), line.height}, 1, 6,
                         Fade(C_RED, 0.3f));
    float p = fminf(1, (float)g.s.world.tick / (float)total);
    if (ui_live() && mouse_in(hit) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))
        dragging = true;
    if (dragging) {
        drag_p = fminf(1, fmaxf(0, (GetMousePosition().x - line.x) / line.width));
        p = drag_p;
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) {
            dragging = false;
            if (ui_seek)
                ui_seek((int32_t)(drag_p * (float)total));
        }
    }
    if (mouse_in(hit))
        g.mouse_taken = true;
    DrawRectangleRounded((Rectangle){line.x, line.y, line.width * p, line.height}, 1, 6, C_GOLD);
    DrawCircleV((Vector2){line.x + line.width * p, line.y + line.height / 2}, FS(9), C_TEXT);
    int32_t shown = (int32_t)(p * (float)total);
    char tt[32];
    snprintf(tt, sizeof tt, "%02d:%02d / %02d:%02d", shown / TICKS_PER_SEC / 60, shown / TICKS_PER_SEC % 60,
             total / TICKS_PER_SEC / 60, total / TICKS_PER_SEC % 60);
    text_right(tt, t.width - FS(14), y + FS(8), FS(15), C_DIM);
}

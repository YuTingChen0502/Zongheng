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
    DrawRectangleRec(h, Fade(BLACK, 0.25f));
    DrawLineEx((Vector2){0, h.height}, (Vector2){h.width, h.height}, 1, Fade(C_EDGE, 0.8f));
    text("縱橫", FS(18), FS(10), FS(30), C_GOLD);
    text(g.s.replay ? (g.s.local_replay ? "重播：剛才這一局" : "重播") : "即時外交策略", FS(92), FS(20), FS(14), C_DIM);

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
        /* match progress, endgame stretch in red */
        Rectangle bar = {cx - FS(150), FS(44), FS(300), FS(5)};
        DrawRectangleRounded(bar, 1, 4, Fade(WHITE, 0.08f));
        float eg = fmaxf(0, 1.0f - (float)p->endgame_ticks / (float)p->match_ticks);
        DrawRectangleRounded((Rectangle){bar.x + bar.width * eg, bar.y, bar.width * (1 - eg), bar.height}, 1, 4,
                             Fade(C_RED, 0.35f));
        float prog = fminf(1, (float)w->tick / (float)p->match_ticks);
        DrawRectangleRounded((Rectangle){bar.x, bar.y, bar.width * prog, bar.height}, 1, 4, endgame ? C_RED : C_GOLD);
        if (endgame) {
            char eg_text[48];
            snprintf(eg_text, sizeof eg_text, "收網中 得分 ×%d", p->endgame_mult);
            Rectangle tag = {cx + m.x / 2 + FS(16), FS(12), text_size(eg_text, FS(15)).x + FS(20), FS(26)};
            DrawRectangleRounded(tag, 0.5f, 6, Fade(C_RED, 0.75f + 0.25f * sinf((float)g.now * 5)));
            text_center(eg_text, tag, FS(15), WHITE);
        }
        /* global castle spawn countdown pill (left of the clock) */
        if (g.s.phase == 4 && p->spawn_interval > 0) {
            float iv = (float)p->spawn_interval;
            float elapsed = (float)(w->tick % p->spawn_interval) + g.frac;
            if (elapsed < 0.0f)
                elapsed = 0.0f;
            if (elapsed > iv)
                elapsed = iv;
            float s_prog = elapsed / iv;
            float rem_s = fmaxf(0.0f, (iv - elapsed) / (float)TICKS_PER_SEC);
            int rem_ceil = (int)ceilf(rem_s);
            if (rem_ceil < 1)
                rem_ceil = 1;
            bool soon = rem_s <= 1.0f;
            bool just_popped = (w->tick > 0 && elapsed < 0.7f * (float)TICKS_PER_SEC);
            float beat = soon ? (0.5f + 0.5f * sinf((float)g.now * 16.0f)) : 0.0f;

            char sbuf[32];
            if (just_popped)
                snprintf(sbuf, sizeof sbuf, "產兵 +1");
            else
                snprintf(sbuf, sizeof sbuf, "產兵 %ds", rem_ceil);

            float pw = FS(106), ph = FS(28);
            Rectangle pill = {cx - FS(150) - pw - FS(16), FS(14), pw, ph};
            if (pill.x > FS(196)) {
                Color me_c = player_color(g.s.me);
                Color acc = just_popped ? C_GOLD : soon ? ColorLerp(me_c, C_GOLD, 0.7f) : me_c;
                Color bg = just_popped ? ColorLerp(C_INK, C_GOLD, 0.24f) : Fade(C_INK, 0.90f);
                DrawRectangleRounded(pill, 0.5f, 8, bg);
                DrawRectangleRoundedLinesEx(pill, 0.5f, 8, just_popped || soon ? FS(1.6f) : 1.0f,
                                            Fade(acc, just_popped ? 0.95f : soon ? (0.70f + 0.30f * beat) : 0.75f));

                /* circular countdown dial on the left of the pill */
                Vector2 dc = {pill.x + FS(16), pill.y + ph * 0.5f};
                float dr = FS(8.5f);
                DrawRing(dc, dr - FS(2.4f), dr, 0, 360, 24, Fade(C_EDGE, 0.45f));
                DrawRing(dc, dr - FS(2.4f), dr, -90.0f, -90.0f + 360.0f * s_prog, 24,
                         just_popped ? C_GOLD : ColorLerp(acc, WHITE, beat * 0.35f));

                Rectangle tr = {pill.x + FS(28), pill.y, pill.width - FS(32), pill.height};
                Color tc = just_popped ? C_GOLD : soon ? ColorLerp(C_TEXT, C_GOLD, 0.65f + 0.35f * beat) : C_TEXT;
                text_center(sbuf, tr, FS(13), tc);

                if (mouse_in(pill) && ui_live()) {
                    char tip[96];
                    snprintf(tip, sizeof tip, "每 %.0f 秒未滿編城池自動產兵 +1（下次：%.1f 秒）",
                             iv / (float)TICKS_PER_SEC, rem_s);
                    tooltip(tip);
                    g.mouse_taken = true;
                }
            }
        }
    }

    float bx = h.width - FS(14);
    Rectangle q = {bx - FS(70), FS(12), FS(70), FS(32)};
    if (button_colored(q, "離開", C_RED, true))
        ask_quit();
    Rectangle snd = {q.x - FS(86), FS(12), FS(78), FS(32)};
    if (button(snd, g.muted ? "音效 關" : "音效 開", true, !g.muted))
        g.muted = !g.muted;
    if (mouse_in(snd) && ui_live())
        tooltip("切換音效（S）");
}

/* ---------- side panel ---------- */

static float section(const char *title, float x, float y, float w)
{
    text(title, x, y, FS(13), C_FAINT);
    DrawLineEx((Vector2){x + text_size(title, FS(13)).x + FS(8), y + FS(8)}, (Vector2){x + w, y + FS(8)}, 1,
               Fade(C_EDGE, 0.7f));
    return y + FS(20);
}

static int score_order(int *order)
{
    for (int k = 0; k < g.s.n; k++)
        order[k] = k;
    for (int i = 1; i < g.s.n; i++) /* by score, ties by id (R1.4); missions count at the end (R1.6) */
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
    float row = FS(24);
    for (int i = 0; i < g.s.n; i++) {
        int k = order[i];
        Rectangle r = {x, y, w, row - FS(2)};
        bool me = k == g.s.me;
        if (me)
            DrawRectangleRounded(r, 0.4f, 6, Fade(player_color(k), 0.16f));
        char rank[4];
        snprintf(rank, sizeof rank, "%d", i + 1);
        text(rank, x + FS(6), y + FS(3), FS(14), C_FAINT);
        DrawCircleV((Vector2){x + FS(30), y + row / 2 - FS(1)}, FS(7), player_color(k));
        char lt[4] = {pletter(k), 0};
        text_center(lt, (Rectangle){x + FS(23), y + FS(1), FS(14), row - FS(4)}, FS(11), C_DARK_TEXT);
        text_fit(g.s.name[k], x + FS(44), y + FS(3), FS(15), w * 0.40f,
                 (wd->offline[k] || wd->eliminated[k]) ? C_FAINT : C_TEXT);
        float tx = x + FS(44) + w * 0.41f;
        if (wd->eliminated[k])
            text("淘汰", tx, y + FS(4), FS(12), C_RED);
        else if (wd->offline[k])
            text("離線", tx, y + FS(4), FS(12), C_RED);
        else if (wd->line[k] >= 0)
            text("密線", tx, y + FS(4), FS(12), C_MAGENTA);
        if (!g.s.replay && k != g.s.me && (wd->allow[g.s.me] >> k & 1))
            text("允", tx + FS(30), y + FS(4), FS(12), C_GREEN);
        char sc[24];
        fmt_score(ui_final_score(&g.s, k), sc, sizeof sc);
        if (wd->tick < wd->exposed_until[k]) {
            text_right("曝", x + w - FS(8), y + FS(3), FS(13), C_RED);
            text_right(sc, x + w - FS(26), y + FS(3), FS(15), C_TEXT);
        } else if (g.v.spotlit[k] && wd->score[k] > 0) {
            text_right("★", x + w - FS(8), y + FS(2), FS(15), C_GOLD);
            text_right(sc, x + w - FS(26), y + FS(3), FS(15), C_TEXT);
        } else {
            text_right(sc, x + w - FS(8), y + FS(3), FS(15), C_TEXT);
        }
        if (mouse_in(r) && ui_live()) {
            char tip[160];
            snprintf(tip, sizeof tip, "%c %s：%s 分%s%s", pletter(k), g.s.name[k], sc,
                     g.v.spotlit[k] && wd->score[k] > 0 ? "\n★ 被盯上：領先者的人馬所有人都看得到" : "",
                     wd->line[k] >= 0 ? "\n正在講密線" : "");
            tooltip(tip);
        }
        y += row;
    }
    return y + FS(6);
}

static float me_block(float x, float y, float w)
{
    const World *wd = &g.s.world;
    int me = g.s.me;
    y = section(g.s.replay ? "焦點玩家" : "你", x, y, w);
    Color pc = player_color(me);
    Rectangle chip = {x, y, FS(30), FS(30)};
    DrawRectangleRounded(chip, 0.3f, 6, pc);
    char lt[4] = {pletter(me), 0};
    text_center(lt, chip, FS(18), C_DARK_TEXT);
    text_fit(g.s.name[me], x + FS(40), y, FS(17), w * 0.5f, C_TEXT);
    char units[48];
    snprintf(units, sizeof units, "總人數 %d", engine_total_units(wd, me));
    text(units, x + FS(40), y + FS(19), FS(12), C_DIM);

    /* hand (R6.6): kinds the server told us; one still on its way shows as ? */
    float cx = x + w;
    int hc = wd->hand_count[me];
    for (int i = hc - 1; i >= 0 && i < 4; i--) {
        bool known = i < g.s.nhand;
        bool watch = known && g.s.hand[i] == CARD_WATCH;
        Rectangle card = {cx - FS(54), y - FS(2), FS(50), FS(34)};
        cx -= FS(56);
        Color cc = !known ? C_FAINT : watch ? C_GOLD : C_MAGENTA;
        bool can = known && !g.s.replay && g.s.phase == 4;
        if (can ? button_colored(card, known ? (watch ? "監視" : "監聽") : "?", cc, true)
                : (button_colored(card, known ? (watch ? "監視" : "監聽") : "?", cc, false), false)) {
            if (watch)
                act_watch(g.cur);
            else
                act_mode(MODE_TAP1);
        }
        if (mouse_in(card) && ui_live())
            tooltip(!known ? "卡種還在路上" : watch ? "監視游標所在格（W）：它和相鄰格一段時間內可見，離開那裡的行軍會露出目的地"
                                                    : "監聽兩人的密線（E）：他們的訊息會複製給你，對方可能聽到雜音");
    }
    if (hc == 0)
        text_right("手牌：無", x + w, y + FS(8), FS(13), C_FAINT);
    y += FS(38);

    /* active intel */
    if (g.s.watch_until > wd->tick) {
        char b[48];
        snprintf(b, sizeof b, "監視中  剩 %d 秒", (g.s.watch_until - wd->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        text(b, x, y, FS(13), C_GOLD);
        y += FS(18);
    }
    for (int i = 0; i < g.s.ntap; i++) {
        char b[48];
        snprintf(b, sizeof b, "監聽 %c↔%c  剩 %d 秒", pletter(g.s.tap[i].a), pletter(g.s.tap[i].b),
                 (g.s.tap[i].until - wd->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        text(b, x, y, FS(13), C_MAGENTA);
        y += FS(18);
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
        char where[8], who[48];
        if (al->region == MARCHING)
            snprintf(where, sizeof where, "行軍");
        else
            gui_region_name(al->region, where);
        int n = snprintf(who, sizeof who, "%c", pletter(al->leader));
        for (int j = 0; j < al->nmembers && n < (int)sizeof who - 3; j++)
            n += snprintf(who + n, sizeof who - (size_t)n, "+%c", pletter(al->members[j]));
        char b[80];
        snprintf(b, sizeof b, "聯手 %s：%s（%c 帶頭）", where, who, pletter(al->leader));
        text(b, x, y, FS(13), C_GREEN);
        y += FS(18);
        shown++;
    }
    if (!g.s.replay) {
        char allow[32] = "";
        int n = 0;
        for (int k = 0; k < g.s.n; k++)
            if (k != me && (wd->allow[me] >> k & 1))
                n += snprintf(allow + n, sizeof allow - (size_t)n, "%c ", pletter(k));
        char b[96];
        int peer = wd->line[me];
        if (peer >= 0)
            snprintf(b, sizeof b, "允許加入：%s   密線：與 %c %s", n ? allow : "無", pletter(peer),
                     g.s.voice_on ? "語音中（V 關麥克風）" : "通話中（V 開語音）");
        else
            snprintf(b, sizeof b, "允許加入：%s   密線：無", n ? allow : "無");
        text(b, x, y, FS(13), peer >= 0 ? C_MAGENTA : C_DIM);
        y += FS(18);
    }
    return y + FS(6);
}

static float actions(float x, float y, float w)
{
    y = section("行動（滑鼠或快捷鍵）", x, y, w);
    bool live = g.s.phase == 4 && !g.s.replay && !g.s.world.eliminated[g.s.me];
    int cur = g.cur;
    bool in_line = g.s.world.line[g.s.me] >= 0;
    const char *pct_label = g.send_pct == 50 ? "派 50%" : "派 100%";
    struct {
        const char *label, *tip;
        Color tint;
    } b[8] = {
        {"聯手 A", "加入游標城裡最強的另一方；人不在那裡就先派過去，抵達時聯手（R4.2）", C_GREEN},
        {"倒戈 D", "離開所有聯手並立刻開火：不拿戰功且全場曝光（R4.7）", C_RED},
        {"允許 P", "選一位玩家，允許/取消他加入你（R4.1）", C_GREEN},
        {"密線 C", "打密線給一位玩家，或掛斷目前的密線（R6.4）；通話中按 V 開語音（需要 sox）", C_MAGENTA},
        {"傳話 M", "在密線上傳一句話（直接送到對方，不經過 server）", C_MAGENTA},
        {pct_label, "切換預設派兵比例：50% 或 100%（快捷鍵 /）", C_CYAN},
        {"監視 W", "用一張監視卡看游標城和它的鄰城", C_GOLD},
        {"監聽 E", "用一張監聽卡聽兩位玩家的密線", C_GOLD},
    };
    float bw = (w - FS(6) * 3) / 4, bh = FS(34);
    for (int i = 0; i < 8; i++) {
        Rectangle r = {x + (float)(i % 4) * (bw + FS(6)), y + (float)(i / 4) * (bh + FS(6)), bw, bh};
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
                flash(g.send_pct == 50 ? "預設派兵：50%" : "預設派兵：100%");
                break;
            case 6: act_watch(cur); break;
            case 7: act_mode(MODE_TAP1); break;
            }
        }
        if (mouse_in(r) && ui_live())
            tooltip(b[i].tip);
    }
    return y + 2 * (bh + FS(6)) + FS(4);
}

static float replay_controls(float x, float y, float w)
{
    y = section("視角", x, y, w);
    float bw = (w - FS(6) * 3) / 4, bh = FS(30);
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
    } else if (room > FS(90)) {
        actions(x, y, w);
    }
}

/* ---------- log ---------- */

void log_draw(void)
{
    Rectangle r = g.log;
    panel(r, C_PANEL);
    float x = r.x + FS(14), w = r.width - FS(28);
    float y = section("戰報", x, r.y + FS(8), w);
    float line = FS(19);
    int rows = (int)((r.y + r.height - FS(8) - y) / line);
    if (rows < 1)
        return;
    if (mouse_in(r) && ui_live()) {
        float wheel = GetMouseWheelMove();
        g.log_scroll += (int)(wheel * 2);
    }
    int maxscroll = g.s.nlog > rows ? g.s.nlog - rows : 0;
    if (g.log_scroll > maxscroll)
        g.log_scroll = maxscroll;
    if (g.log_scroll < 0)
        g.log_scroll = 0;
    int last = g.s.nlog - g.log_scroll;
    int first = last > rows ? last - rows : 0;
    for (int i = first; i < last; i++) {
        Color c = tone_color(g.s.tone[i]);
        float yy = y + (float)(i - first) * line;
        DrawRectangle((int)x, (int)(yy + FS(3)), (int)FS(3), (int)(line - FS(6)), Fade(c, 0.8f));
        float drawn = text_fit(g.s.log[i], x + FS(9), yy, FS(14), w - FS(10), c);
        Rectangle lr = {x, yy, w, line};
        if (mouse_in(lr) && ui_live() && drawn >= w - FS(30))
            tooltip(g.s.log[i]);
    }
    if (g.log_scroll > 0) {
        char b[32];
        snprintf(b, sizeof b, "↑ 往上 %d 行（滾輪）", g.log_scroll);
        text_right(b, x + w, r.y + FS(8), FS(12), C_FAINT);
    }
}

/* ---------- status bar ---------- */

void bar_draw(void)
{
    Rectangle b = g.bar;
    DrawRectangleRec(b, (Color){11, 9, 8, 252});
    DrawLineEx((Vector2){0, b.y}, (Vector2){b.width, b.y}, 1, Fade(C_BRONZE, 0.7f));
    float y = b.y + (b.height - FS(14)) / 2 - FS(1);
    if (g.s.replay || g.s.replay_status[0]) { /* a replay, or zh-lab (no network to show) */
        text_fit(g.s.replay_status, FS(12), y, FS(14), b.width - FS(24), C_CYAN);
        return;
    }
    float x = FS(14);
    char t[96];
    snprintf(t, sizeof t, "第 %d 拍", g.s.world.tick);
    text(t, x, y, FS(14), C_DIM);
    x += text_size(t, FS(14)).x + FS(18);
    if (g.s.waiting_on >= 0)
        snprintf(t, sizeof t, "● 等待 %c %s", pletter(g.s.waiting_on), g.s.name[g.s.waiting_on]);
    else
        snprintf(t, sizeof t, "● 無人延遲");
    text(t, x, y, FS(14), g.s.waiting_on >= 0 ? C_GOLD : C_GREEN);
    x += text_size(t, FS(14)).x + FS(18);
    snprintf(t, sizeof t, "直連 %d/%d", g.s.peers_up, g.s.n > 0 ? g.s.n - 1 : 0);
    text(t, x, y, FS(14), g.s.n > 0 && g.s.peers_up < g.s.n - 1 ? C_GOLD : C_DIM);
    x += text_size(t, FS(14)).x + FS(18);
    if (!g.s.server_alive)
        snprintf(t, sizeof t, "server 離線");
    else if (g.s.server_rtt >= 0)
        snprintf(t, sizeof t, "server %dms", g.s.server_rtt);
    else
        snprintf(t, sizeof t, "server 正常");
    text(t, x, y, FS(14), g.s.server_alive ? C_DIM : C_RED);
    x += text_size(t, FS(14)).x + FS(18);
    snprintf(t, sizeof t, "對帳 %s", g.s.desync ? "不一致!" : "一致");
    text(t, x, y, FS(14), g.s.desync ? C_RED : C_DIM);
    x += text_size(t, FS(14)).x + FS(18);
    /* 5.12: every player's round trip; slow links (over 150 ms) in gold */
    text("延遲", x, y, FS(14), C_DIM);
    x += text_size("延遲", FS(14)).x + FS(6);
    for (int k = 0; k < g.s.n; k++) {
        if (k == g.s.me)
            continue;
        if (g.s.rtt[k] >= 0)
            snprintf(t, sizeof t, "%c%d", pletter(k), g.s.rtt[k]);
        else if ((g.s.relayed >> k) & 1) /* no direct link: the server relays (5.7) */
            snprintf(t, sizeof t, "%c轉", pletter(k));
        else
            snprintf(t, sizeof t, "%c-", pletter(k));
        text(t, x, y, FS(14), g.s.rtt[k] < 0 ? C_FAINT : g.s.rtt[k] > 150 ? C_GOLD : C_DIM);
        x += text_size(t, FS(14)).x + FS(8);
    }
    const char *help = "Enter 選取/出發  數字 人數  右鍵 選單  Esc 取消  Q 離開";
    if (x + FS(24) + text_size(help, FS(13)).x < b.width)
        text_right(help, b.width - FS(14), y, FS(13), C_FAINT);
}

/* ---------- replay transport ---------- */

static bool dragging;
static float drag_p;

void transport_draw(void)
{
    if (!g.s.replay)
        return;
    Rectangle t = g.transport;
    DrawRectangleRec(t, (Color){16, 13, 11, 250});
    DrawLineEx((Vector2){0, t.y}, (Vector2){t.width, t.y}, 1, Fade(C_BRONZE, 0.7f));
    float x = FS(14), y = t.y + FS(12), bh = FS(34);
    struct {
        const char *label;
        int key;
        float w;
    } b[] = {
        {"從頭", 0, 58}, {"−10 秒", '[', 70}, {"上一拍", ',', 66}, {g.s.replay_paused ? "播放" : "暫停", ' ', 70},
        {"下一拍", '.', 66}, {"+10 秒", ']', 70}, {"慢", '-', 40}, {"快", '+', 40},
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
    DrawRectangleRounded(line, 1, 6, Fade(WHITE, 0.08f));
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

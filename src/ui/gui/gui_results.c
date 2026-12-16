/* gui_results.c - the end of a match: podium, statistics table, score chart, replay buttons */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

static double shown_at;

static void fmt_score(int64_t s, char *out, size_t n)
{
    snprintf(out, n, "%lld.%02lld", (long long)(s / CENTI), (long long)(s % CENTI));
}

static void ranking(int *order)
{
    for (int k = 0; k < g.s.n; k++)
        order[k] = k;
    for (int i = 1; i < g.s.n; i++) /* final points (R1.4) */
        for (int j = i; j > 0 && ui_final_score(&g.s, order[j]) > ui_final_score(&g.s, order[j - 1]); j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
}

static void podium(Rectangle r, const int *order, float grow)
{
    int slots[3] = {1, 0, 2}; /* 2nd, 1st, 3rd from left */
    float hs[3] = {0.62f, 0.9f, 0.45f};
    float cw = r.width / 3;
    for (int i = 0; i < 3; i++) {
        int rank = slots[i];
        if (rank >= g.s.n)
            continue;
        int k = order[rank];
        Color pc = player_color(k);
        float h = (r.height - FS(64)) * hs[i] * grow;
        Rectangle col = {r.x + cw * (float)i + FS(8), r.y + r.height - h, cw - FS(16), h};
        DrawRectangleRounded(col, 0.12f, 6, Fade(pc, 0.85f));
        DrawRectangleGradientV((int)col.x, (int)col.y, (int)col.width, (int)col.height, Fade(WHITE, 0.18f), Fade(WHITE, 0));
        char num[4];
        snprintf(num, sizeof num, "%d", rank + 1);
        text_center(num, (Rectangle){col.x, col.y + FS(6), col.width, FS(40)}, FS(34), Fade(C_DARK_TEXT, 0.86f));
        char sc[24];
        fmt_score(ui_final_score(&g.s, k), sc, sizeof sc);
        float ty = col.y - FS(46);
        char who[40];
        snprintf(who, sizeof who, "%c %s", pletter(k), g.s.name[k]);
        Vector2 m = text_size(who, FS(17));
        text(who, col.x + col.width / 2 - m.x / 2, ty, FS(17), k == g.s.me ? C_GOLD : C_TEXT);
        m = text_size(sc, FS(15));
        text(sc, col.x + col.width / 2 - m.x / 2, ty + FS(22), FS(15), C_DIM);
    }
}

static void table(Rectangle r, const int *order)
{
    const UiStats *st = &g.s.stats;
    static const char *head[] = {"名次", "玩家", "分數", "最多人數", "交火勝", "戰功", "佔領", "行軍", "聯手", "倒戈", "情報卡", "密線"};
    float wcol[] = {0.06f, 0.18f, 0.11f, 0.09f, 0.07f, 0.09f, 0.07f, 0.06f, 0.06f, 0.06f, 0.08f, 0.07f};
    int ncol = (int)(sizeof head / sizeof head[0]);
    float row = fminf(FS(26), r.height / (float)(g.s.n + 1));
    float x = r.x;
    for (int c = 0; c < ncol; c++) {
        text(head[c], x + FS(4), r.y, FS(15), C_FAINT);
        x += r.width * wcol[c];
    }
    for (int i = 0; i < g.s.n; i++) {
        int k = order[i];
        float y = r.y + row * (float)(i + 1);
        if (k == g.s.me)
            DrawRectangleRounded((Rectangle){r.x, y - FS(3), r.width, row}, 0.4f, 6, Fade(player_color(k), 0.15f));
        char cell[12][48];
        snprintf(cell[0], 48, "%d", i + 1);
        snprintf(cell[1], 48, "%c %s%s", pletter(k), g.s.name[k],
                 g.s.world.eliminated[k] ? "（淘汰）" : g.s.world.offline[k] ? "（離線）" : "");
        fmt_score(ui_final_score(&g.s, k), cell[2], 48);
        snprintf(cell[3], 48, "%d", st->peak_units[k]);
        snprintf(cell[4], 48, "%d", st->won[k]);
        fmt_score(st->merit[k], cell[5], 48);
        snprintf(cell[6], 48, "%d", st->captures[k]);
        snprintf(cell[7], 48, "%d", st->departs[k]);
        snprintf(cell[8], 48, "%d", st->joins[k]);
        snprintf(cell[9], 48, "%d", st->defects[k]);
        snprintf(cell[10], 48, "%d", st->cards[k]);
        snprintf(cell[11], 48, "%d", st->lines[k]);
        x = r.x;
        for (int c = 0; c < ncol; c++) {
            Color col = c == 1 ? player_color(k) : c == 2 ? C_TEXT : C_DIM;
            text_fit(cell[c], x + FS(4), y, FS(15), r.width * wcol[c] - FS(6), col);
            x += r.width * wcol[c];
        }
    }
}

static void chart(Rectangle r)
{
    const UiStats *st = &g.s.stats;
    panel(r, C_CHART_BG);
    text("分數走勢", r.x + FS(14), r.y + FS(10), FS(15), C_DIM);
    Rectangle plot = {r.x + FS(58), r.y + FS(40), r.width - FS(76), r.height - FS(76)};
    int32_t total = g.s.params.match_ticks > 0 ? g.s.params.match_ticks : 1;
    int64_t maxs = CENTI;
    for (int i = 0; i < st->nhist; i++)
        for (int k = 0; k < g.s.n; k++)
            if (st->hist[i][k] > maxs)
                maxs = st->hist[i][k];
    for (int k = 0; k < g.s.n; k++)
        if (g.s.world.score[k] > maxs)
            maxs = g.s.world.score[k];
    float ymax = (float)maxs * 1.1f;
    /* endgame stretch */
    float eg = fmaxf(0, 1.0f - (float)g.s.params.endgame_ticks / (float)total);
    DrawRectangleRec((Rectangle){plot.x + plot.width * eg, plot.y, plot.width * (1 - eg), plot.height}, Fade(C_RED, 0.08f));
    text("收網", plot.x + plot.width * eg + FS(4), plot.y + FS(2), FS(13), Fade(C_RED, 0.8f));
    for (int i = 0; i <= 4; i++) {
        float y = plot.y + plot.height * (1 - (float)i / 4);
        DrawLineEx((Vector2){plot.x, y}, (Vector2){plot.x + plot.width, y}, 1, C_GRID_LINE);
        char lab[24];
        snprintf(lab, sizeof lab, "%.0f", ymax / CENTI * (float)i / 4);
        text_right(lab, plot.x - FS(6), y - FS(8), FS(13), C_FAINT);
    }
    int minutes = total / TICKS_PER_SEC / 60;
    for (int m = 0; m <= minutes; m++) {
        float x = plot.x + plot.width * (float)(m * 60 * TICKS_PER_SEC) / (float)total;
        char lab[16];
        snprintf(lab, sizeof lab, "%d:00", m);
        Vector2 sz = text_size(lab, FS(13));
        text(lab, x - sz.x / 2, plot.y + plot.height + FS(6), FS(13), C_FAINT);
    }
    if (st->nhist == 0) {
        text_center("（沒有資料）", plot, FS(14), C_FAINT);
        return;
    }
    /* lines: us last and thicker */
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < g.s.n; k++) {
            if ((k == g.s.me) != (pass == 1))
                continue;
            Vector2 prev = {plot.x, plot.y + plot.height};
            for (int i = 0; i < st->nhist; i++) {
                float tx = (float)((i + 1) * st->hist_every) / (float)total;
                Vector2 p = {plot.x + plot.width * fminf(1, tx), plot.y + plot.height * (1 - (float)st->hist[i][k] / ymax)};
                DrawLineEx(prev, p, k == g.s.me ? FS(3) : FS(1.8f), Fade(player_color(k), k == g.s.me ? 1 : 0.8f));
                prev = p;
            }
        }
    /* hover: the scores at that moment */
    Vector2 mp = GetMousePosition();
    if (CheckCollisionPointRec(mp, plot) && ui_live()) {
        float tx = (mp.x - plot.x) / plot.width;
        int i = (int)(tx * (float)total / (float)st->hist_every + 0.5f) - 1;
        if (i < 0)
            i = 0;
        if (i >= st->nhist)
            i = st->nhist - 1;
        float x = plot.x + plot.width * (float)((i + 1) * st->hist_every) / (float)total;
        DrawLineEx((Vector2){x, plot.y}, (Vector2){x, plot.y + plot.height}, 1, Fade(C_TEXT, 0.35f));
        char tip[400];
        int sec = (i + 1) * st->hist_every / TICKS_PER_SEC;
        int n = snprintf(tip, sizeof tip, "%d:%02d", sec / 60, sec % 60);
        for (int k = 0; k < g.s.n && n < (int)sizeof tip - 40; k++) {
            char sc[24];
            fmt_score(st->hist[i][k], sc, sizeof sc);
            n += snprintf(tip + n, sizeof tip - (size_t)n, "\n%c %s  %s", pletter(k), g.s.name[k], sc);
            DrawCircleV((Vector2){x, plot.y + plot.height * (1 - (float)st->hist[i][k] / ymax)}, FS(4), player_color(k));
        }
        tooltip(tip);
    }
    /* legend */
    float lx = r.x + FS(110);
    for (int k = 0; k < g.s.n; k++) {
        DrawRectangleRounded((Rectangle){lx, r.y + FS(14), FS(14), FS(6)}, 1, 4, player_color(k));
        char lab[4] = {pletter(k), 0};
        text(lab, lx + FS(18), r.y + FS(7), FS(15), C_DIM);
        lx += FS(40);
    }
}

void results_draw(void)
{
    if (g.hide_results) {
        Rectangle b = {g.map.x + g.map.width / 2 - FS(70), g.map.y + FS(8), FS(140), FS(34)};
        if (button(b, "顯示結果", true, true))
            g.hide_results = false;
        return;
    }
    if (!g.results_seen) {
        g.results_seen = true;
        shown_at = g.now;
        sfx_play(SFX_WIN);
    }
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    float t = (float)(g.now - shown_at);
    float a = fminf(1, t / 0.4f);
    DrawRectangle(0, 0, (int)W, (int)H, Fade(C_SCRIM, a));
    Rectangle box = {FS(40), g.header.height + FS(16), W - FS(80), H - g.header.height - FS(32) - g.bar.height};
    box.y += (1 - a) * FS(30);
    panel(box, C_PANEL);
    draw_ornate_frame(box, Fade(C_EDGE, 0.9f), Fade(C_GOLD, 0.28f));
    if (mouse_in(box))
        g.mouse_taken = true;

    int order[MAX_P];
    ranking(order);
    const char *title = g.s.replay ? "重播結束" : "本局結束";
    text(title, box.x + FS(28), box.y + FS(20), FS(30), theme_is_gufeng() ? C_TEXT : C_GOLD);
    if (g.s.n > 0) {
        char champ[64];
        snprintf(champ, sizeof champ, "冠軍  %c %s", pletter(order[0]), g.s.name[order[0]]);
        float cx = box.x + FS(28) + text_size(title, FS(30)).x + FS(20);
        if (theme_is_gufeng()) {
            draw_seal_stamp((Rectangle){cx, box.y + FS(25), FS(24), FS(24)}, "魁", C_SEAL);
            cx += FS(32);
        }
        text(champ, cx, box.y + FS(30), FS(18), player_color(order[0]));
        if (!g.s.replay) {
            int my_rank = 0;
            for (int i = 0; i < g.s.n; i++)
                if (order[i] == g.s.me)
                    my_rank = i + 1;
            char mine[48];
            snprintf(mine, sizeof mine, "你是第 %d 名", my_rank);
            text_right(mine, box.x + box.width - FS(28), box.y + FS(30), FS(18), my_rank == 1 ? C_GOLD : C_TEXT);
        }
    }

    float inner_y = box.y + FS(74);
    float left_w = box.width * 0.42f;
    float bottom_bar = FS(64);
    float avail = box.y + box.height - bottom_bar - inner_y;
    float grow = fminf(1, t / 0.9f);
    grow = 1 - (1 - grow) * (1 - grow);
    podium((Rectangle){box.x + FS(28), inner_y, left_w - FS(28), avail * 0.48f}, order, grow);
    chart((Rectangle){box.x + left_w + FS(16), inner_y, box.width - left_w - FS(44), avail * 0.48f + FS(8)});
    char fights[64];
    snprintf(fights, sizeof fights, "全場交火 %d 次", g.s.stats.fights);
    text(fights, box.x + FS(28), inner_y + avail * 0.48f + FS(20), FS(15), C_FAINT);
    table((Rectangle){box.x + FS(28), inner_y + avail * 0.48f + FS(44), box.width - FS(56), avail * 0.52f - FS(44)}, order);

    /* buttons */
    float by = box.y + box.height - bottom_bar + FS(12), bw = FS(120), bh = FS(40);
    float bx = box.x + box.width - FS(28);
    Rectangle quit = {bx - FS(100), by, FS(100), bh};
    bx -= FS(100) + FS(10);
    if (button_colored(quit, "離開", C_RED, true))
        ui_quit();
    Rectangle look = {bx - FS(130), by, FS(130), bh};
    bx -= FS(130) + FS(10);
    if (button(look, "看最後的地圖", true, false))
        g.hide_results = true;
    if (g.s.local_replay) {
        Rectangle back = {bx - bw, by, bw, bh};
        bx -= bw + FS(10);
        if (button(back, "回到結果", true, false)) {
            ui_replay_stop();
            g.results_seen = true; /* no fanfare again */
        }
        Rectangle again = {bx - bw, by, bw, bh};
        if (button_colored(again, "再看一次", C_GOLD, ui_seek != NULL) && ui_seek)
            ui_seek(0);
    } else if (g.s.replay) {
        Rectangle again = {bx - bw, by, bw, bh};
        if (button_colored(again, "從頭播放", C_GOLD, ui_seek != NULL) && ui_seek)
            ui_seek(0);
    } else {
        Rectangle rp = {bx - FS(144), by, FS(144), bh};
        bx -= FS(144) + FS(10);
        if (button_colored(rp, "觀看本局重播", C_GOLD, g.s.can_replay)) {
            if (ui_replay_start())
                g.results_seen = false;
        }
        if (!g.s.can_replay && mouse_in(rp))
            tooltip("這一局的紀錄不完整，無法重播");
        if (!gui_extra_draw) {
            Rectangle again = {bx - bw, by, bw, bh};
            if (button_colored(again, "再來一局", C_GREEN, true))
                gui_rematch();
        }
    }
    text("重播時可暫停、調速、拖時間軸，V 切換全知/玩家視角", box.x + FS(28), by + FS(12), FS(15), C_FAINT);
}

/* ui_curses.c - terminal interface (ncursesw). Fits an 80x24 terminal.
 *
 *   map (7 x 7 cells, 8 columns x 2 rows each)   | side panel: clock, scoreboard, you, keys
 *   event log (fights, captures, alerts...)       |
 *   network status bar: tick, who we wait for, peers, server, reconciliation
 *
 * Reads only UiSnapshot (fogged through make_view) and acts only through ui_queue_*.
 */
#include <locale.h>
#include <ncurses.h>
#include <stdio.h>
#include <string.h>

#include "net.h"
#include "ui.h"

#define CELL_W 8
#define CELL_H 2
#define MAP_X 3
#define MAP_Y 2
#define SIDE_X 60

enum { PAIR_P0 = 1, PAIR_FOG = 9, PAIR_BAD, PAIR_GOOD, PAIR_ALERT, PAIR_NET, PAIR_OBJ };

static const char *phase_text[] = {"連線中", "等待其他玩家加入", "玩家互連中", "準備開始", "進行中", "本局結束"};

static UiSnapshot snap; /* ~20 KB: keep it off the stack */

static int pcolor(int k) { return COLOR_PAIR(PAIR_P0 + k % 8); }
static char pletter(int k) { return (char)('A' + k); }

static void init_colors(void)
{
    if (!has_colors())
        return;
    start_color();
    use_default_colors();
    short fg[8] = {COLOR_RED, COLOR_GREEN, COLOR_YELLOW, COLOR_BLUE, COLOR_MAGENTA, COLOR_CYAN, COLOR_WHITE, COLOR_RED};
    for (int k = 0; k < 8; k++)
        init_pair((short)(PAIR_P0 + k), fg[k], -1);
    init_pair(PAIR_FOG, COLOR_BLACK, -1);
    init_pair(PAIR_BAD, COLOR_WHITE, COLOR_RED);
    init_pair(PAIR_GOOD, COLOR_GREEN, -1);
    init_pair(PAIR_ALERT, COLOR_BLACK, COLOR_YELLOW);
    init_pair(PAIR_NET, COLOR_BLACK, COLOR_CYAN);
    init_pair(PAIR_OBJ, COLOR_YELLOW, -1);
}

/* ---------- map ---------- */

static void draw_cell(const View *v, int r, bool cursor, bool source)
{
    const Map *m = &snap.map;
    const Region *g = &snap.world.region[r];
    int y = MAP_Y + (r / m->w) * CELL_H, x = MAP_X + (r % m->w) * CELL_W;
    bool vis = v->visible[r];
    attr_t base = cursor ? A_REVERSE : 0;

    /* row 1: what the region is, who owns it (public: R6.2), and any object (public) */
    move(y, x);
    attron(base);
    addstr("       ");
    move(y, x);
    if (m->type[r] == REGION_HQ || m->type[r] == REGION_NEUTRAL) {
        addstr(m->type[r] == REGION_HQ ? "總" : "地");
        if (g->owner >= 0) {
            attron(pcolor(g->owner) | A_BOLD);
            addch((chtype)pletter(g->owner));
            attroff(pcolor(g->owner) | A_BOLD);
        } else {
            addch('-');
        }
    } else {
        attron(vis ? 0 : COLOR_PAIR(PAIR_FOG) | A_BOLD);
        addstr(vis ? " ." : " .");
        attroff(COLOR_PAIR(PAIR_FOG) | A_BOLD);
    }
    if (g->object) {
        move(y, x + 4);
        attron(COLOR_PAIR(PAIR_OBJ) | A_BOLD);
        addstr(g->object == OBJ_RECRUIT ? "人" : "檔");
        attroff(COLOR_PAIR(PAIR_OBJ) | A_BOLD);
    }
    if (source) {
        move(y, x + 6);
        addch('*');
    }

    /* row 2: units. Visible regions show everyone; fogged ones only the spotlit leader (被盯上). */
    move(y + 1, x);
    addstr("       ");
    move(y + 1, x);
    int shown = 0;
    for (int k = 0; k < snap.n && shown < 2; k++) {
        if (!g->units[k] || !(vis || v->spotlit[k]))
            continue;
        attron(pcolor(k) | (k == snap.me ? A_BOLD : 0));
        printw("%c%d ", pletter(k), g->units[k] > 99 ? 99 : g->units[k]);
        attroff(pcolor(k) | A_BOLD);
        shown++;
    }
    if (!vis && !shown) {
        attron(COLOR_PAIR(PAIR_FOG) | A_BOLD);
        addstr(" ░░░ ");
        attroff(COLOR_PAIR(PAIR_FOG) | A_BOLD);
    }
    if (g->standoff_since >= 0 && vis) {
        move(y + 1, x + 5);
        attron(COLOR_PAIR(PAIR_BAD));
        addstr("!!");
        attroff(COLOR_PAIR(PAIR_BAD));
    }
    attroff(base);
}

static void draw_map(const View *v, int cur, int src)
{
    const Map *m = &snap.map;
    for (int c = 0; c < m->w; c++)
        mvprintw(MAP_Y - 1, MAP_X + c * CELL_W + 2, "%c", 'a' + c);
    for (int row = 0; row < m->h; row++)
        mvprintw(MAP_Y + row * CELL_H, 0, "%d", row + 1);
    for (int r = 0; r < m->n; r++)
        draw_cell(v, r, r == cur, r == src);
}

/* ---------- side panel ---------- */

static void draw_side(int src, int count)
{
    const World *w = &snap.world;
    const Params *p = &snap.params;
    int y = 0;
    int left = (p->match_ticks - w->tick) / TICKS_PER_SEC;
    if (left < 0)
        left = 0;
    attron(A_BOLD);
    mvprintw(y++, SIDE_X, "縱橫  剩餘 %02d:%02d", left / 60, left % 60);
    attroff(A_BOLD);
    if (w->tick >= p->match_ticks - p->endgame_ticks) {
        attron(COLOR_PAIR(PAIR_BAD) | A_BOLD);
        mvprintw(y, SIDE_X, " 收網中 得分 x%d ", p->endgame_mult);
        attroff(COLOR_PAIR(PAIR_BAD) | A_BOLD);
    }
    y += 2;

    mvprintw(y++, SIDE_X, "積分榜");
    View v;
    make_view(w, &snap.map, snap.me, &v);
    int order[MAX_P];
    for (int k = 0; k < snap.n; k++)
        order[k] = k;
    for (int i = 1; i < snap.n; i++) /* insertion sort by score, ties by id (R1.4 ranks on score) */
        for (int j = i; j > 0 && w->score[order[j]] > w->score[order[j - 1]]; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (int i = 0; i < snap.n; i++) {
        int k = order[i];
        attron(pcolor(k) | (k == snap.me ? A_BOLD : 0));
        mvprintw(y++, SIDE_X, "%c %-8.8s%6lld.%02lld%s", pletter(k), snap.name[k],
                 (long long)(w->score[k] / CENTI), (long long)(w->score[k] % CENTI),
                 v.spotlit[k] && w->score[k] > 0 ? " ★" : "");
        attroff(pcolor(k) | A_BOLD);
    }
    y++;
    attron(pcolor(snap.me) | A_BOLD);
    mvprintw(y++, SIDE_X, "你是 %c  人馬 %d  手牌 %d", pletter(snap.me), engine_total_units(w, snap.me),
             w->hand_count[snap.me]);
    attroff(pcolor(snap.me) | A_BOLD);
    if (src >= 0) {
        char n[8];
        snprintf(n, sizeof n, "%d", count);
        mvprintw(y++, SIDE_X, "已選 %c%d，派 %s 人", 'a' + src % snap.map.w, src / snap.map.w + 1,
                 count ? n : "全部");
    } else {
        y++;
    }
    y++;
    mvprintw(y++, SIDE_X, "方向鍵/hjkl 移動游標");
    mvprintw(y++, SIDE_X, "Enter 選自己的人馬，");
    mvprintw(y++, SIDE_X, "      再選相鄰格出發");
    mvprintw(y++, SIDE_X, "1-9 派幾人  Esc 取消");
    mvprintw(y++, SIDE_X, "f 在對峙中交火 q 離開");
}

/* ---------- log and network bar ---------- */

static void draw_log(void)
{
    int top = MAP_Y + snap.map.h * CELL_H;
    int rows = LINES - 1 - top; /* everything between the map and the network bar */
    if (rows < 1)
        return;
    int first = snap.nlog > rows ? snap.nlog - rows : 0;
    for (int i = 0; i < rows; i++) {
        move(top + i, 0);
        clrtoeol();
        int idx = first + i;
        if (idx >= snap.nlog)
            continue;
        int pair = snap.tone[idx] == TONE_BAD ? PAIR_BAD
                 : snap.tone[idx] == TONE_ALERT ? PAIR_ALERT
                 : snap.tone[idx] == TONE_GOOD ? PAIR_GOOD : 0;
        attron(COLOR_PAIR(pair));
        mvaddnstr(top + i, 1, snap.log[idx], COLS - 2);
        attroff(COLOR_PAIR(pair));
    }
}

static void draw_netbar(void)
{
    char wait[48];
    if (snap.waiting_on >= 0)
        snprintf(wait, sizeof wait, "等待 %c %s", pletter(snap.waiting_on), snap.name[snap.waiting_on]);
    else
        snprintf(wait, sizeof wait, "無人延遲");
    attron(COLOR_PAIR(PAIR_NET));
    move(LINES - 1, 0);
    clrtoeol();
    mvprintw(LINES - 1, 0, " 第 %d 拍 | %s | 直連 %d/%d | server %s | 對帳 %s ", snap.world.tick, wait,
             snap.peers_up, snap.n > 0 ? snap.n - 1 : 0, snap.server_alive ? "正常" : "離線",
             snap.desync ? "不一致!" : "一致");
    attroff(COLOR_PAIR(PAIR_NET));
}

/* ---------- main loop ---------- */

int ui_run(void)
{
    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    timeout(50); /* redraw ~20 times a second even without keys */
    init_colors();

    int cur = -1, src = -1, count = 0;
    while (!ui_should_exit()) {
        ui_snapshot(&snap);
        erase();
        if (snap.phase < 4 || snap.map.n == 0) {
            mvprintw(LINES / 2, 4, "縱橫：%s", phase_text[snap.phase]);
            if (snap.countdown_ms > 0)
                mvprintw(LINES / 2 + 1, 4, "%lld 秒後開始", (long long)(snap.countdown_ms + 999) / 1000);
            mvprintw(LINES / 2 + 3, 4, "q 離開");
        } else {
            if (cur < 0)
                cur = snap.map.hq[snap.me];
            View v;
            make_view(&snap.world, &snap.map, snap.me, &v);
            draw_map(&v, cur, src);
            draw_side(src, count);
            draw_log();
            draw_netbar();
            if (COLS < 80 || LINES < 24)
                mvprintw(0, 0, "視窗太小，請放大到 80x24 以上");
            if (snap.phase == 5) {
                attron(COLOR_PAIR(PAIR_ALERT) | A_BOLD);
                mvprintw(0, MAP_X, " 本局結束，按 q 離開 ");
                attroff(COLOR_PAIR(PAIR_ALERT) | A_BOLD);
            }
        }
        refresh();

        int ch = getch();
        if (ch == ERR)
            continue;
        if (ch == 'q' || ch == 'Q') {
            ui_quit();
            break;
        }
        if (snap.phase != 4 || cur < 0)
            continue;
        int w = snap.map.w, h = snap.map.h;
        int cx = cur % w, cy = cur / w;
        switch (ch) {
        case KEY_LEFT: case 'h': if (cx > 0) cur--; break;
        case KEY_RIGHT: case 'l': if (cx < w - 1) cur++; break;
        case KEY_UP: case 'k': if (cy > 0) cur -= w; break;
        case KEY_DOWN: case 'j': if (cy < h - 1) cur += w; break;
        case 27: case 'x': src = -1; count = 0; break; /* Esc */
        case 'f': ui_queue_fire(cur); break;
        case '\n': case '\r': case KEY_ENTER: case ' ':
            if (src < 0) {
                if (snap.world.region[cur].units[snap.me] > 0)
                    src = cur;
            } else if (cur == src) {
                src = -1;
                count = 0;
            } else if (map_adjacent(&snap.map, src, cur)) {
                int have = snap.world.region[src].units[snap.me];
                int n = count > 0 && count < have ? count : have;
                if (n > 0)
                    ui_queue_move(src, n, cur);
                src = -1;
                count = 0;
            }
            break;
        default:
            if (ch >= '0' && ch <= '9' && src >= 0)
                count = (count * 10 + (ch - '0')) % 100;
        }
    }
    endwin();
    return 0;
}

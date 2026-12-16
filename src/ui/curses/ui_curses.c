/* ui_curses.c - terminal interface (ncursesw). Fits an 80x24 terminal.
 *
 *   map (7 x 7 cells, 8 columns x 2 rows each)   | side panel: clock, scoreboard, you, keys
 *   event log (fights, captures, alerts...)       |
 *   network status bar: tick, who we wait for, peers, server, reconciliation
 *
 * Reads only UiSnapshot (fogged through make_view) and acts only through ui_queue_*.
 */
#define _XOPEN_SOURCE 700 /* wcwidth */
#include <locale.h>
#include <ncurses.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "net.h"
#include "ui.h"

#define CELL_W 8
#define CELL_H 2
#define MAP_X 3
#define MAP_Y 2
#define SIDE_X 60

enum { PAIR_P0 = 1, PAIR_FOG = 9, PAIR_BAD, PAIR_GOOD, PAIR_ALERT, PAIR_NET, PAIR_OBJ, PAIR_LINE };

/* Input modes: plain map keys, waiting for a player letter (p / c), or typing a line message. */
enum { MODE_MAP = 0, MODE_ALLOW, MODE_CALL, MODE_COMPOSE, MODE_TAP1, MODE_TAP2 };

static const char *quick[] = {"一起打 %s", "我要去 %s", "別碰 %s", "你要去哪？"};
#define NQUICK ((int)(sizeof quick / sizeof quick[0]))

static const char *phase_text[] = {"連線中", "等待其他玩家加入", "玩家互連中", "準備開始", "進行中", "本局結束"};

static UiSnapshot snap; /* ~20 KB: keep it off the stack */

bool (*ui_extra_key)(int ch);
void (*ui_seek)(int32_t tick);
const bool ui_needs_tty = true; /* ncurses draws on the terminal it was started from */
const char *ui_font;            /* unused here */

/* make_view, or everything visible for a replay spectator */
static void view_of(View *v)
{
    make_view(&snap.world, &snap.map, snap.me, v);
    for (int r = 0; r < snap.map.n; r++)
        v->visible[r] |= snap.watched[r]; /* R6.6: our watch shows the region and its neighbours */
    if (snap.no_fog)
        for (int r = 0; r < snap.map.n; r++)
            v->visible[r] = true;
}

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
    init_pair(PAIR_LINE, COLOR_MAGENTA, -1);
}

/* Print UTF-8 text at (y, x) using at most `cols` screen columns (CJK counts two). */
static void put_cols(int y, int x, const char *s, int cols)
{
    mbstate_t st;
    memset(&st, 0, sizeof st);
    move(y, x);
    const char *p = s, *end = s + strlen(s);
    while (p < end) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, p, (size_t)(end - p), &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0)
            break;
        int wd = wcwidth(wc);
        if (wd < 0)
            wd = 1;
        if (wd > cols)
            break;
        addnstr(p, (int)n);
        cols -= wd;
        p += n;
    }
}

static void region_name(int r, char *out, size_t n)
{
    (void)n;
    map_region_name(&snap.map, r, out);
}

/* ---------- map ---------- */

static void draw_graph_map(const View *v, int cur, int src)
{
    const Map *m = &snap.map;
    mvprintw(MAP_Y - 1, 1, "城池  城主  兵力 / 守軍            相鄰城池");
    for (int r = 0; r < m->n && MAP_Y + r < LINES - 4; r++) {
        const Region *g = &snap.world.region[r];
        bool vis = v->visible[r];
        int y = MAP_Y + r;
        char rn[REGION_NAME_LEN];
        region_name(r, rn, sizeof rn);
        attr_t base = (r == cur) ? A_REVERSE : 0;
        move(y, 1);
        attron(base);
        printw("%-4s%c ", rn, r == src ? '*' : ' ');
        if (g->owner >= 0) {
            attron(pcolor(g->owner) | A_BOLD);
            printw("%-4c", pletter(g->owner));
            attroff(pcolor(g->owner) | A_BOLD);
        } else {
            printw("-   ");
        }
        char buf[32] = "";
        int pos = 0;
        if (vis) {
            if (g->neutral_units > 0)
                pos += snprintf(buf + pos, sizeof buf - (size_t)pos, "守%d ", g->neutral_units);
            for (int k = 0; k < snap.n && pos < (int)sizeof buf - 6; k++)
                if (g->units[k] > 0)
                    pos += snprintf(buf + pos, sizeof buf - (size_t)pos, "%c%d ", pletter(k), g->units[k]);
        } else {
            pos += snprintf(buf + pos, sizeof buf - (size_t)pos, "?");
        }
        if (engine_hq_protected(&snap.world, m, &snap.params, r) != NO_PLAYER && pos < (int)sizeof buf - 6)
            snprintf(buf + pos, sizeof buf - (size_t)pos, "保 "); /* R2.10 opening protection */
        printw("%-22s", buf[0] ? buf : "0");
        for (int j = 0; j < m->nadj[r]; j++) {
            char nb[REGION_NAME_LEN];
            region_name(m->adj[r][j], nb, sizeof nb);
            printw("%s%s", j ? "," : "", nb);
        }
        attroff(base);
    }
}

static void draw_cell(const View *v, int r, bool cursor, bool source)
{
    const Map *m = &snap.map;
    const Region *g = &snap.world.region[r];
    int y = MAP_Y + (r / m->w) * CELL_H, x = MAP_X + (r % m->w) * CELL_W;
    bool vis = v->visible[r];
    attr_t base = cursor ? A_REVERSE : 0;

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
        addstr(" .");
        attroff(COLOR_PAIR(PAIR_FOG) | A_BOLD);
    }
    if (source) {
        move(y, x + 6);
        addch('*');
    }

    move(y + 1, x);
    addstr("       ");
    move(y + 1, x);
    int shown = 0, used = 0, last_side = -1;
    for (int s = 0; s < snap.n; s++)
        for (int k = 0; k < snap.n; k++) {
            if (!g->units[k] || !(vis || v->spotlit[k]) || engine_side_of(&snap.world, r, k) != s)
                continue;
            int u = g->units[k] > 99 ? 99 : g->units[k];
            int wid = (shown ? 1 : 0) + 1 + (u > 9 ? 2 : 1);
            if (used + wid > CELL_W - 1)
                continue;
            if (shown)
                addch(last_side == s ? '+' : ' ');
            attron(pcolor(k) | (k == snap.me ? A_BOLD : 0));
            printw("%c%d", pletter(k), u);
            attroff(pcolor(k) | A_BOLD);
            used += wid;
            shown++;
            last_side = s;
        }
    if (!vis && !shown) {
        attron(COLOR_PAIR(PAIR_FOG) | A_BOLD);
        addstr(" ░░░ ");
        attroff(COLOR_PAIR(PAIR_FOG) | A_BOLD);
    }
    attroff(base);
}

static void draw_map(const View *v, int cur, int src)
{
    const Map *m = &snap.map;
    if (m->graph || m->w <= 0) {
        draw_graph_map(v, cur, src);
        return;
    }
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

    mvprintw(y++, SIDE_X, "功勳榜");
    View v;
    view_of(&v);
    int order[MAX_P];
    for (int k = 0; k < snap.n; k++)
        order[k] = k;
    for (int i = 1; i < snap.n; i++) /* insertion sort by score, ties by id (R1.4) */
        for (int j = i; j > 0 && ui_final_score(&snap, order[j]) > ui_final_score(&snap, order[j - 1]); j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (int i = 0; i < snap.n; i++) {
        int k = order[i];
        attron(pcolor(k) | (k == snap.me ? A_BOLD : 0));
        int64_t sc = ui_final_score(&snap, k);
        mvprintw(y++, SIDE_X, "%c %-6.6s%7lld.%02lld%s", pletter(k), snap.name[k], (long long)(sc / CENTI),
                 (long long)(sc % CENTI),
                 w->eliminated[k] ? " 覆滅" : (v.spotlit[k] && w->score[k] > 0 ? " ★" : ""));
        attroff(pcolor(k) | A_BOLD);
    }
    y++;
    attron(pcolor(snap.me) | A_BOLD);
    mvprintw(y++, SIDE_X, "%s %c  人馬 %d", snap.replay ? "焦點" : "你是", pletter(snap.me), engine_total_units(w, snap.me));
    attroff(pcolor(snap.me) | A_BOLD);

    /* hand (R6.6): kinds the server told us; a card still on its way shows as ? */
    char hand[40] = "";
    int known = 0;
    for (int i = 0; i < snap.nhand && i < w->hand_count[snap.me]; i++, known++) {
        strcat(hand, snap.hand[i] == CARD_WATCH ? "斥候 " : "細作 ");
    }
    for (int i = known; i < w->hand_count[snap.me] && i < 4; i++)
        strcat(hand, "? ");
    mvprintw(y++, SIDE_X, "手牌：%s", hand[0] ? hand : "無");
    if (snap.watch_until > w->tick) {
        attron(COLOR_PAIR(PAIR_OBJ));
        mvprintw(y++, SIDE_X, "斥候  剩 %d 秒", (snap.watch_until - w->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        attroff(COLOR_PAIR(PAIR_OBJ));
    }
    for (int i = 0; i < snap.ntap; i++) {
        attron(COLOR_PAIR(PAIR_LINE));
        mvprintw(y++, SIDE_X, "細作 %c↔%c 剩 %d 秒", pletter(snap.tap[i].a), pletter(snap.tap[i].b),
                 (snap.tap[i].until - w->tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC);
        attroff(COLOR_PAIR(PAIR_LINE));
    }

    /* alliances we are in: one per region (R4.3), the leader first */
    int shown_al = 0;
    for (int i = 0; i < MAX_P && shown_al < 2; i++) {
        const Alliance *al = &w->alliance[i];
        bool in = al->used && al->leader == snap.me;
        for (int j = 0; al->used && j < al->nmembers; j++)
            in = in || al->members[j] == snap.me;
        if (!in)
            continue;
        char where[REGION_NAME_LEN], who[24];
        if (al->region == MARCHING)
            snprintf(where, sizeof where, "行軍");
        else
            region_name(al->region, where, sizeof where);
        int n = 0;
        who[n++] = pletter(al->leader); /* leader first, then members in join order */
        for (int j = 0; j < al->nmembers && n < (int)sizeof who - 3; j++) {
            who[n++] = '+';
            who[n++] = pletter(al->members[j]);
        }
        who[n] = 0;
        mvprintw(y++, SIDE_X, "結盟 %s：%s", where, who);
        shown_al++;
    }
    if (!shown_al)
        mvprintw(y++, SIDE_X, "結盟：無");

    char allow[24];
    int n = 0;
    for (int k = 0; k < snap.n; k++)
        if (k != snap.me && (w->allow[snap.me] >> k & 1) && n < (int)sizeof allow - 2) {
            allow[n++] = pletter(k);
        }
    allow[n] = 0;
    mvprintw(y++, SIDE_X, "已准：%s", n ? allow : "無");
    char asks[24];
    n = 0;
    for (int k = 0; k < snap.n; k++) /* R4.8: p + their letter grants it */
        if (k != snap.me && engine_asking(w, k, snap.me) && n < (int)sizeof asks - 2)
            asks[n++] = pletter(k);
    asks[n] = 0;
    if (n)
        mvprintw(y++, SIDE_X, "求盟：%s（p+字母 准）", asks);

    int peer = w->line[snap.me];
    if (peer >= 0) {
        attron(COLOR_PAIR(PAIR_LINE) | A_BOLD);
        mvprintw(y++, SIDE_X, "密使：與 %c 互通密函", pletter(peer));
        attroff(COLOR_PAIR(PAIR_LINE) | A_BOLD);
    } else {
        mvprintw(y++, SIDE_X, "密使：無");
    }

    if (src >= 0) {
        char c[8], name[REGION_NAME_LEN];
        snprintf(c, sizeof c, "%d", count);
        region_name(src, name, sizeof name);
        mvprintw(y++, SIDE_X, "已選 %s，派 %s 人", name, count ? c : "全部");
    }
    y++;
    static const char *help[] = {
        "方向鍵/hjkl 游標",  "Enter 選人馬/出發", "1-9 人數  Esc 取消", "a 結盟",
        "d 倒戈 p+字母 准盟", "c+字母 遣使/召回",  "m 寫密函  q 離開",    "w 斥候 e+兩字母細作",
    };
    static const char *replay_help[] = {
        "空白 暫停/播放",    "+ - 速度",          ", . 單步（暫停時）", "[ ] 倒退/快進 10 秒",
        "v 全知/玩家視角",   "Tab 換玩家",        "q 離開",
    };
    static const char *watch_help[] = {"空白 暫停/跟上",  "v 全知/玩家視角",   "Tab 換玩家", "q 離開"};
    const char **h = snap.spectator ? watch_help : snap.replay ? replay_help : help;
    int nh = snap.spectator ? (int)(sizeof watch_help / sizeof watch_help[0])
           : snap.replay    ? (int)(sizeof replay_help / sizeof replay_help[0])
                            : (int)(sizeof help / sizeof help[0]);
    for (int i = 0; i < nh && y < LINES - 2; i++)
        mvprintw(y++, SIDE_X, "%s", h[i]);
}

/* ---------- log and network bar ---------- */

static void draw_log(void)
{
    int top = (snap.map.graph || snap.map.w <= 0) ? MAP_Y + snap.map.n + 1 : MAP_Y + snap.map.h * CELL_H;
    int rows = LINES - 1 - top; /* everything between the map and the network bar */
    if (rows < 1)
        return;
    int first = snap.nlog > rows ? snap.nlog - rows : 0;
    for (int i = 0; i < rows; i++) {
        mvprintw(top + i, 0, "%*s", SIDE_X - 1, ""); /* the side panel keeps the right-hand columns */
        int idx = first + i;
        if (idx >= snap.nlog)
            continue;
        int pair = snap.tone[idx] == TONE_BAD ? PAIR_BAD
                 : snap.tone[idx] == TONE_ALERT ? PAIR_ALERT
                 : snap.tone[idx] == TONE_GOOD ? PAIR_GOOD
                 : snap.tone[idx] == TONE_LINE ? PAIR_LINE : 0;
        attron(COLOR_PAIR(pair));
        put_cols(top + i, 1, snap.log[idx], SIDE_X - 2);
        attroff(COLOR_PAIR(pair));
    }
}

static void draw_netbar(void)
{
    if (snap.replay) {
        attron(COLOR_PAIR(PAIR_NET));
        move(LINES - 1, 0);
        clrtoeol();
        put_cols(LINES - 1, 0, snap.replay_status, COLS - 1);
        attroff(COLOR_PAIR(PAIR_NET));
        return;
    }
    char wait[48];
    if (snap.waiting_on >= 0)
        snprintf(wait, sizeof wait, "等待 %c %s", pletter(snap.waiting_on), snap.name[snap.waiting_on]);
    else
        snprintf(wait, sizeof wait, "無人延遲");
    char srv[24], lat[96];
    if (!snap.server_alive)
        snprintf(srv, sizeof srv, "離線");
    else if (snap.server_rtt >= 0)
        snprintf(srv, sizeof srv, "%dms", snap.server_rtt);
    else
        snprintf(srv, sizeof srv, "正常");
    int at = 0; /* 5.12: every player's delay, so a slow link is visible at a glance */
    lat[0] = '\0';
    for (int k = 0; k < snap.n && at < (int)sizeof lat - 12; k++) {
        if (k == snap.me)
            continue;
        if (snap.rtt[k] >= 0)
            at += snprintf(lat + at, sizeof lat - (size_t)at, " %c%d", pletter(k), snap.rtt[k]);
        else if ((snap.relayed >> k) & 1) /* no direct link: the server relays (5.7) */
            at += snprintf(lat + at, sizeof lat - (size_t)at, " %c轉", pletter(k));
        else
            at += snprintf(lat + at, sizeof lat - (size_t)at, " %c-", pletter(k));
    }
    char bar[320];
    snprintf(bar, sizeof bar, " 第 %d 拍 | %s | 直連 %d/%d | server %s | 對帳 %s | 延遲ms%s ", snap.world.tick, wait,
             snap.peers_up, snap.n > 0 ? snap.n - 1 : 0, srv, snap.desync ? "不一致!" : "一致", lat);
    attron(COLOR_PAIR(PAIR_NET));
    move(LINES - 1, 0);
    clrtoeol();
    put_cols(LINES - 1, 0, bar, COLS - 1);
    attroff(COLOR_PAIR(PAIR_NET));
}

/* ---------- main loop ---------- */

static char draft[LINE_TEXT_MAX + 1];
static int draft_len, draft_cur, quick_next;
static char flash_msg[96];
static int tap_first;
static int flash_frames;

static void say_flash(const char *msg)
{
    snprintf(flash_msg, sizeof flash_msg, "%s", msg);
    flash_frames = 60; /* about three seconds at 20 frames a second */
}

/* The prompt row just above the network bar, while choosing a player or typing a message. */
static void draw_prompt(int mode)
{
    int y = LINES - 2;
    char buf[LINE_TEXT_MAX + 64];
    if (mode == MODE_ALLOW)
        snprintf(buf, sizeof buf, " 許誰結盟？按對方字母 A-%c（再按一次撤回），Esc 取消 ", pletter(snap.n - 1));
    else if (mode == MODE_CALL)
        snprintf(buf, sizeof buf, " 遣密使去見誰？按對方字母 A-%c（正在往來的會召回），Esc 取消 ", pletter(snap.n - 1));
    else if (mode == MODE_TAP1)
        snprintf(buf, sizeof buf, " 派細作盯誰？按第一個人的字母 A-%c，Esc 取消 ", pletter(snap.n - 1));
    else if (mode == MODE_TAP2)
        snprintf(buf, sizeof buf, " 盯 %c 和誰？按第二個人的字母，Esc 取消 ", pletter(tap_first));
    else if (mode == MODE_COMPOSE)
        snprintf(buf, sizeof buf, " 密函→%c> %.*s|%s   (Tab 快捷短句 Enter 送出 Esc 取消)",
                 snap.world.line[snap.me] >= 0 ? pletter(snap.world.line[snap.me]) : '?', draft_cur, draft,
                 draft + draft_cur);
    else if (flash_frames > 0)
        snprintf(buf, sizeof buf, " %s ", flash_msg);
    else
        return;
    mvprintw(y, 0, "%*s", COLS - 1, "");
    attron(mode == MODE_COMPOSE ? COLOR_PAIR(PAIR_LINE) | A_BOLD : COLOR_PAIR(PAIR_ALERT));
    put_cols(y, 0, buf, COLS - 1);
    attroff(COLOR_PAIR(PAIR_LINE) | COLOR_PAIR(PAIR_ALERT) | A_BOLD);
}

/* Handle one key while composing; returns the next mode. Text is kept as raw UTF-8 bytes. */
static int compose_key(int ch, int cur)
{
    if (ch == 27)
        return MODE_MAP;
    if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
        if (draft_len > 0 && !ui_send_line(draft))
            say_flash("密使已斷，密函沒送出");
        draft_len = 0;
        draft_cur = 0;
        draft[0] = 0;
        return MODE_MAP;
    }
    if (ch == KEY_LEFT) {
        if (draft_cur > 0) {
            draft_cur--;
            while (draft_cur > 0 && ((unsigned char)draft[draft_cur] & 0xC0) == 0x80)
                draft_cur--;
        }
        return MODE_COMPOSE;
    }
    if (ch == KEY_RIGHT) {
        if (draft_cur < draft_len) {
            draft_cur++;
            while (draft_cur < draft_len && ((unsigned char)draft[draft_cur] & 0xC0) == 0x80)
                draft_cur++;
        }
        return MODE_COMPOSE;
    }
    if (ch == KEY_HOME) {
        draft_cur = 0;
        return MODE_COMPOSE;
    }
    if (ch == KEY_END) {
        draft_cur = draft_len;
        return MODE_COMPOSE;
    }
    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (draft_cur > 0) {
            int prev = draft_cur - 1;
            while (prev > 0 && ((unsigned char)draft[prev] & 0xC0) == 0x80)
                prev--;
            memmove(draft + prev, draft + draft_cur, (size_t)(draft_len - draft_cur + 1));
            draft_len -= draft_cur - prev;
            draft_cur = prev;
        }
        return MODE_COMPOSE;
    }
    if (ch == KEY_DC) {
        if (draft_cur < draft_len) {
            int next = draft_cur + 1;
            while (next < draft_len && ((unsigned char)draft[next] & 0xC0) == 0x80)
                next++;
            memmove(draft + draft_cur, draft + next, (size_t)(draft_len - next + 1));
            draft_len -= next - draft_cur;
        }
        return MODE_COMPOSE;
    }
    if (ch == '\t') {
        char where[REGION_NAME_LEN];
        region_name(cur, where, sizeof where);
        snprintf(draft, sizeof draft, quick[quick_next], where);
        quick_next = (quick_next + 1) % NQUICK;
        draft_len = (int)strlen(draft);
        draft_cur = draft_len;
        return MODE_COMPOSE;
    }
    if (ch >= 0x20 && ch <= 0xFF && ch != 0x7F && draft_len < LINE_TEXT_MAX - 1) {
        memmove(draft + draft_cur + 1, draft + draft_cur, (size_t)(draft_len - draft_cur + 1));
        draft[draft_cur++] = (char)ch;
        draft_len++;
    }
    return MODE_COMPOSE;
}

int ui_run(void)
{
    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    set_escdelay(25);
    curs_set(0);
    timeout(50); /* redraw ~20 times a second even without keys */
    init_colors();

    int cur = -1, src = -1, count = 0, mode = MODE_MAP;
    while (!ui_should_exit()) {
        ui_snapshot(&snap);
        erase();
        if (snap.phase < 4 || snap.map.n == 0) {
            mvprintw(LINES / 2, 4, "縱橫%s：%s", snap.spectator ? "觀戰" : "", phase_text[snap.phase]);
            if (snap.countdown_ms > 0)
                mvprintw(LINES / 2 + 1, 4, "%lld 秒後開始", (long long)(snap.countdown_ms + 999) / 1000);
            mvprintw(LINES / 2 + 3, 4, "q 離開");
        } else {
            if (cur < 0)
                cur = snap.map.hq[snap.me];
            if (mode == MODE_COMPOSE && snap.world.line[snap.me] < 0) {
                mode = MODE_MAP; /* the other end hung up while we were typing */
                say_flash("對方召回了密使");
            }
            View v;
            view_of(&v);
            draw_map(&v, cur, src);
            draw_side(src, count);
            draw_log();
            draw_prompt(mode);
            draw_netbar();
            if (COLS < 80 || LINES < 24)
                mvprintw(0, 0, "視窗太小，請放大到 80x24 以上");
            if (snap.phase == 5) {
                attron(COLOR_PAIR(PAIR_ALERT) | A_BOLD);
                mvprintw(0, MAP_X, " 本局結束，按 q 離開 ");
                attroff(COLOR_PAIR(PAIR_ALERT) | A_BOLD);
            }
        }
        if (flash_frames > 0)
            flash_frames--;
        refresh();

        int ch = getch();
        if (ch == ERR)
            continue;
        if (ui_extra_key && mode == MODE_MAP && ui_extra_key(ch))
            continue;
        if (mode == MODE_COMPOSE && snap.phase == 4) {
            mode = compose_key(ch, cur);
            continue;
        }
        if (ch == 'q' || ch == 'Q') {
            ui_quit();
            break;
        }
        if (snap.phase != 4 || cur < 0)
            continue;
        if (mode == MODE_TAP1 || mode == MODE_TAP2) {
            int k = ch >= 'a' && ch <= 'z' ? ch - 'a' : ch >= 'A' && ch <= 'Z' ? ch - 'A' : -1;
            if (k < 0 || k >= snap.n) {
                mode = MODE_MAP;
            } else if (mode == MODE_TAP1) {
                tap_first = k;
                mode = MODE_TAP2;
            } else {
                if (k != tap_first && !ui_use_tap(tap_first, k))
                    say_flash("手上沒有細作卡");
                mode = MODE_MAP;
            }
            continue;
        }
        if (mode == MODE_ALLOW || mode == MODE_CALL) {
            int k = ch >= 'a' && ch <= 'z' ? ch - 'a' : ch >= 'A' && ch <= 'Z' ? ch - 'A' : -1;
            if (k >= 0 && k < snap.n && k != snap.me) {
                if (mode == MODE_ALLOW)
                    ui_toggle_allow(k);
                else
                    ui_call(k);
            }
            mode = MODE_MAP;
            continue;
        }
        if (snap.map.graph || snap.map.w <= 0) {
            switch (ch) {
            case KEY_UP: case 'k': case KEY_LEFT: case 'h':
                if (cur > 0) cur--;
                break;
            case KEY_DOWN: case 'j': case KEY_RIGHT: case 'l':
                if (cur < snap.map.n - 1) cur++;
                break;
            }
        } else {
            int w = snap.map.w, h = snap.map.h;
            int cx = cur % w, cy = cur / w;
            switch (ch) {
            case KEY_LEFT: case 'h': if (cx > 0) cur--; break;
            case KEY_RIGHT: case 'l': if (cx < w - 1) cur++; break;
            case KEY_UP: case 'k': if (cy > 0) cur -= w; break;
            case KEY_DOWN: case 'j': if (cy < h - 1) cur += w; break;
            }
        }
        switch (ch) {
        case 27: case 'x': src = -1; count = 0; break; /* Esc */
        case 'a':
            if (!ui_queue_join(cur, -1))
                say_flash("這格沒有可以加入的一方");
            else if (snap.world.region[cur].units[snap.me] == 0)
                say_flash("已表明要結盟，人馬到了這座城就會會合");
            break;
        case 'd': ui_queue_defect(); break;
        case 'p': mode = MODE_ALLOW; break;
        case 'w':
            if (!ui_use_watch(cur))
                say_flash("手上沒有斥候卡（卡種還沒送到時請稍等）");
            break;
        case 'e':
            if (snap.n >= 2)
                mode = MODE_TAP1;
            break;
        case 'c': mode = MODE_CALL; break;
        case 'm':
            if (snap.world.line[snap.me] >= 0)
                mode = MODE_COMPOSE;
            else
                say_flash("先按 c 加對方字母遣密使");
            break;
        case '\n': case '\r': case KEY_ENTER: case ' ':
            if (src < 0) {
                if (snap.world.region[cur].units[snap.me] > 0)
                    src = cur;
            } else if (cur == src) {
                src = -1;
                count = 0;
            } else if (engine_reach(&snap.world, &snap.map, snap.me, src) >> cur & 1u) {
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

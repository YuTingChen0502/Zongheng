/* gui_input.c - mouse and keyboard
 *
 * Every key of ui_curses.c works the same here (arrows/hjkl, Enter, 1-9, Esc, f a d p c m w e q),
 * and the mouse does the same things directly: click your stack to pick it up, click a
 * neighbour to send it (wheel or the +/- chooser sets how many), right-click a region for
 * its actions, and the side panel buttons open player pickers for 允許 / 密線 / 監聽.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

static const char *quick[] = {"一起打 %s", "我要去 %s", "別碰 %s", "你要去哪？"};
#define NQUICK ((int)(sizeof quick / sizeof quick[0]))

static char flash_msg[128];
static double flash_until;

void flash(const char *msg)
{
    snprintf(flash_msg, sizeof flash_msg, "%s", msg);
    flash_until = g.now + 3.0;
}

void input_reset(void)
{
    g.cur = g.src = g.drag_src = -1;
    g.count = 0;
    g.dragging = false;
    if (g.send_pct != 50 && g.send_pct != 100)
        g.send_pct = 50;
    g.mode = MODE_MAP;
    g.modal = MODAL_NONE;
    g.draft_len = 0;
    g.draft_cur = 0;
    g.draft[0] = '\0';
}

static bool playing(void) { return g.s.phase == 4 && !g.s.replay; }

/* ---------- actions (shared by keys, buttons and the context menu) ---------- */

/* The sides in castle r we could join (R4.2): count[s] = units of the side led by s, 0 if none or ours. */
static int join_sides(int r, int count[MAX_P])
{
    const World *w = &g.s.world;
    int mine = engine_side_of(w, r, g.s.me), n = 0;
    memset(count, 0, sizeof(int) * MAX_P);
    for (int k = 0; k < g.s.n; k++) {
        int u = w->region[r].units[k], s = engine_side_of(w, r, k);
        if (u > 0 && s >= 0 && s < MAX_P && s != mine && s != g.s.me) {
            n += count[s] == 0;
            count[s] += u;
        }
    }
    return n;
}

static void join_side(int r, int leader)
{
    if (!ui_queue_join(r, leader)) {
        flash("這座城沒有可以加入的一方");
        sfx_play(SFX_ERROR);
        return;
    }
    char m[96];
    if (g.s.world.region[r].units[g.s.me] == 0)
        snprintf(m, sizeof m, "已表明要加入 %c，派人馬到這座城就會聯手（要他允許你）", pletter(leader));
    else
        snprintf(m, sizeof m, "已送出：加入 %c 帶頭的聯手", pletter(leader));
    flash(m);
}

/* 聯手 at castle r: the picker lists every player, the ones leading a side there to choose from, so it is
 * always clear whom we join and who is elsewhere. */
void act_join(int r)
{
    if (!playing() || r < 0)
        return;
    int count[MAX_P];
    if (join_sides(r, count) == 0) {
        flash("這座城沒有可以加入的一方：把游標移到對方人馬所在的城");
        sfx_play(SFX_ERROR);
        return;
    }
    g.join_region = r;
    act_mode(MODE_JOIN);
}

void act_watch(int r)
{
    if (!playing() || r < 0)
        return;
    if (!ui_use_watch(r)) {
        flash("手上沒有監視卡（卡種還沒送到時請稍等）");
        sfx_play(SFX_ERROR);
    } else {
        sfx_play(SFX_CARD);
    }
}

void act_defect(void)
{
    if (!playing())
        return;
    ui_queue_defect();
    flash("已倒戈：離開所有聯手");
}

void act_mode(int mode)
{
    if (!playing() || g.s.n < 2)
        return;
    g.mode = mode;
    g.modal = MODAL_PICK;
    g.modal_frame = g.frame;
}

void act_compose(void)
{
    if (!playing())
        return;
    if (g.s.world.line[g.s.me] >= 0) {
        g.mode = MODE_COMPOSE;
        g.draft_blink = g.now;
    } else {
        flash("先按 C（或「密線」）打密線給對方");
        sfx_play(SFX_ERROR);
    }
}

static void leave_match(void)
{
    if (g.s.replay || gui_extra_draw) /* standalone replay / lab have no main menu */
        ui_quit();
    else
        gui_to_menu();
}

void ask_quit(void)
{
    if (g.s.local_replay) { /* q in our own replay: back to the results, not out of the program */
        ui_replay_stop();
        return;
    }
    if (g.s.phase == 4 && !g.s.replay) {
        g.modal = MODAL_QUIT;
        g.modal_frame = g.frame;
    } else {
        ui_quit();
    }
}

static void pick_player(int k)
{
    if (k < 0 || k >= g.s.n) {
        g.mode = MODE_MAP;
        g.modal = MODAL_NONE;
        return;
    }
    if (g.mode == MODE_TAP1) {
        g.tap_first = k;
        g.mode = MODE_TAP2;
        return;
    }
    if (g.mode == MODE_TAP2) {
        if (k != g.tap_first) {
            if (!ui_use_tap(g.tap_first, k)) {
                flash("手上沒有監聽卡");
                sfx_play(SFX_ERROR);
            } else {
                sfx_play(SFX_CARD);
            }
        }
    } else if (k != g.s.me) {
        int jc[MAX_P];
        if (g.mode == MODE_JOIN && join_sides(g.join_region, jc) > 0 && jc[k] == 0)
            return; /* not a side there: keep asking */
        if (g.mode == MODE_JOIN)
            join_side(g.join_region, k);
        else if (g.mode == MODE_ALLOW)
            ui_toggle_allow(k);
        else if (g.mode == MODE_CALL)
            ui_call(k);
    }
    g.mode = MODE_MAP;
    g.modal = MODAL_NONE;
}

static int default_send_count(int src)
{
    int have = g.s.world.region[src].units[g.s.me];
    if (have <= 0)
        return 0;
    if (g.count > 0 && g.count < have)
        return g.count;
    if (g.send_pct == 50 && have > 1)
        return (have + 1) / 2;
    return have;
}

/* select / send, exactly like Enter in ui_curses.c */
static void select_or_send(int r)
{
    if (r < 0 || !playing())
        return;
    int me = g.s.me;
    if (g.src < 0) {
        if (g.s.world.region[r].units[me] > 0) {
            g.src = r;
            g.count = 0;
        }
    } else if (r == g.src) {
        g.src = -1;
        g.count = 0;
    } else if (map_adjacent(&g.s.map, g.src, r)) {
        int n = default_send_count(g.src);
        if (n > 0 && ui_queue_move(g.src, n, r))
            sfx_play(SFX_SEND);
        g.src = -1;
        g.count = 0;
    } else if (g.s.world.region[r].units[me] > 0) {
        g.src = r; /* another of our stacks: pick that one instead */
        g.count = 0;
    } else {
        flash("只能派到相鄰的城池");
        sfx_play(SFX_ERROR);
    }
}

/* ---------- keyboard ---------- */

/* ---------- UTF-8 text editing (shared by compose box and login form) ---------- */

static int utf8_prev(const char *s, int pos)
{
    if (pos <= 0)
        return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80)
        pos--;
    return pos;
}

static int utf8_next(const char *s, int len, int pos)
{
    if (pos >= len)
        return len;
    pos++;
    while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80)
        pos++;
    return pos;
}

static int utf8_clamp(const char *s, int len, int pos)
{
    if (pos < 0)
        return 0;
    if (pos > len)
        return len;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80)
        pos--;
    return pos;
}

static void text_edit_insert(char *buf, size_t cap, int *len, int *cur, const char *s, bool ascii_only)
{
    for (const char *p = s; *p;) {
        int clen = 0;
        int cp = GetCodepointNext(p, &clen);
        if (clen <= 0)
            break;
        char space = ' ';
        const char *src = p;
        int slen = clen;
        if (cp == '\n' || cp == '\r' || cp == '\t') {
            cp = ' ';
            src = &space;
            slen = 1;
        }
        if (cp >= 0x20 && cp != 0x7F && (!ascii_only || cp <= 126) && *len + slen < (int)cap) {
            memmove(buf + *cur + slen, buf + *cur, (size_t)(*len - *cur + 1));
            memcpy(buf + *cur, src, (size_t)slen);
            *len += slen;
            *cur += slen;
        }
        p += clen;
    }
}

int text_edit_keys(char *buf, size_t cap, int *cursor, bool ascii_only, double *blink_reset)
{
    int len = (int)strlen(buf);
    int cur = utf8_clamp(buf, len, *cursor);
    bool moved = false;

    int cp;
    while ((cp = GetCharPressed()) > 0) {
        if (cp < 0x20 || cp == 0x7F || (ascii_only && cp > 126))
            continue;
        int clen = 0;
        const char *u = CodepointToUTF8(cp, &clen);
        if (clen > 0 && len + clen < (int)cap) {
            memmove(buf + cur + clen, buf + cur, (size_t)(len - cur + 1));
            memcpy(buf + cur, u, (size_t)clen);
            len += clen;
            cur += clen;
            moved = true;
        }
    }

    bool super = IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
    bool mod = super || IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    if (mod && IsKeyPressed(KEY_V)) {
        const char *clip = GetClipboardText();
        if (clip) {
            int before = len;
            text_edit_insert(buf, cap, &len, &cur, clip, ascii_only);
            if (len != before)
                moved = true;
        }
    }
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT)) {
        cur = super ? 0 : utf8_prev(buf, cur);
        moved = true;
    }
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT)) {
        cur = super ? len : utf8_next(buf, len, cur);
        moved = true;
    }
    if (IsKeyPressed(KEY_HOME)) {
        cur = 0;
        moved = true;
    }
    if (IsKeyPressed(KEY_END)) {
        cur = len;
        moved = true;
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
        if (cur > 0) {
            int prev = utf8_prev(buf, cur);
            memmove(buf + prev, buf + cur, (size_t)(len - cur + 1));
            len -= cur - prev;
            cur = prev;
            moved = true;
        }
    }
    if (IsKeyPressed(KEY_DELETE) || IsKeyPressedRepeat(KEY_DELETE)) {
        if (cur < len) {
            int next = utf8_next(buf, len, cur);
            memmove(buf + cur, buf + next, (size_t)(len - next + 1));
            len -= next - cur;
            moved = true;
        }
    }

    *cursor = cur;
    if (moved && blink_reset)
        *blink_reset = g.now;
    return len;
}

static float prefix_width(const char *buf, int n, float font_size)
{
    if (n <= 0)
        return 0;
    char tmp[LINE_TEXT_MAX + 64];
    if (n >= (int)sizeof tmp)
        n = (int)sizeof tmp - 1;
    memcpy(tmp, buf, (size_t)n);
    tmp[n] = '\0';
    return text_size(tmp, font_size).x;
}

void text_edit_draw(Rectangle r, const char *buf, int *cursor, float font_size, bool active, double *blink_reset,
                    Color text_col, Color caret_col)
{
    int len = (int)strlen(buf);
    int cur = utf8_clamp(buf, len, *cursor);
    float pad = FS(10);
    float tx = r.x + pad;
    float maxw = r.width - pad * 2;
    if (maxw < FS(8))
        maxw = FS(8);
    float ty = r.y + (r.height - font_size) / 2;

    float caret_x = prefix_width(buf, cur, font_size);
    float total_w = len > 0 ? text_size(buf, font_size).x : 0;
    float scroll = 0;
    if (total_w > maxw && caret_x > maxw - FS(2))
        scroll = caret_x - (maxw - FS(2));

    if (active && ui_live() && mouse_in(r) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        float rel = GetMousePosition().x - (tx - scroll);
        int best = 0;
        float best_d = fabsf(rel);
        int pos = 0;
        while (pos < len) {
            pos = utf8_next(buf, len, pos);
            float w = prefix_width(buf, pos, font_size);
            float d = fabsf(w - rel);
            if (d < best_d) {
                best_d = d;
                best = pos;
            }
        }
        cur = best;
        caret_x = prefix_width(buf, cur, font_size);
        if (blink_reset)
            *blink_reset = g.now;
    }
    *cursor = cur;

    BeginScissorMode((int)ceilf(tx - FS(2)), (int)ceilf(r.y), (int)floorf(maxw + FS(4)), (int)floorf(r.height));
    if (buf[0])
        text(buf, tx - scroll, ty, font_size, text_col);
    if (active) {
        double dt = blink_reset ? g.now - *blink_reset : g.now;
        if (dt < 0)
            dt = 0;
        if (fmod(dt, 1.0) < 0.55) {
            float cw = fmaxf(1.5f, FS(1.8f));
            DrawRectangleRec((Rectangle){tx + caret_x - scroll, ty, cw, font_size}, caret_col);
        }
    }
    EndScissorMode();
}

static void compose_keys(void)
{
    g.draft_len = text_edit_keys(g.draft, sizeof g.draft, &g.draft_cur, false, &g.draft_blink);
    if (IsKeyPressed(KEY_TAB)) {
        char where[8];
        gui_region_name(g.cur, where);
        snprintf(g.draft, sizeof g.draft, quick[g.quick_next], where);
        g.quick_next = (g.quick_next + 1) % NQUICK;
        g.draft_len = (int)strlen(g.draft);
        g.draft_cur = g.draft_len;
        g.draft_blink = g.now;
    }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
        if (g.draft_len > 0 && !ui_send_line(g.draft)) {
            flash("密線已斷，訊息沒送出");
            sfx_play(SFX_ERROR);
        }
        g.draft_len = 0;
        g.draft_cur = 0;
        g.draft[0] = '\0';
        g.mode = MODE_MAP;
    }
    if (IsKeyPressed(KEY_ESCAPE))
        g.mode = MODE_MAP;
}

static int letter(int ch)
{
    return ch >= 'a' && ch <= 'z' ? ch - 'a' : ch >= 'A' && ch <= 'Z' ? ch - 'A' : -1;
}

static void move_cursor(int dx, int dy)
{
    if (g.s.map.n <= 0)
        return;
    if (g.cur < 0 || g.cur >= g.s.map.n) {
        g.cur = g.s.map.hq[g.s.me];
        return;
    }
    if (g.s.map.graph || g.s.map.w <= 0) {
        float x0 = g.s.map.x[g.cur], y0 = g.s.map.y[g.cur];
        int best = -1;
        float best_score = 1e9f;
        for (int r = 0; r < g.s.map.n; r++) {
            if (r == g.cur)
                continue;
            float vx = g.s.map.x[r] - x0, vy = g.s.map.y[r] - y0;
            float dot = vx * (float)dx + vy * (float)dy;
            if (dot <= 0.01f)
                continue;
            float dist = vx * vx + vy * vy;
            float score = dist / dot;
            if (score < best_score) {
                best_score = score;
                best = r;
            }
        }
        if (best >= 0)
            g.cur = best;
        return;
    }
    int w = g.s.map.w, h = g.s.map.h;
    int cx = g.cur % w + dx, cy = g.cur / w + dy;
    if (cx >= 0 && cx < w && cy >= 0 && cy < h)
        g.cur = cy * w + cx;
}

static void map_key(int ch)
{
    switch (ch) {
    case 'h': move_cursor(-1, 0); break;
    case 'l': move_cursor(1, 0); break;
    case 'k': move_cursor(0, -1); break;
    case 'j': move_cursor(0, 1); break;
    case 'x': g.src = -1; g.count = 0; break;
    case 'a': act_join(g.cur); break;
    case 'd': act_defect(); break;
    case 'p': act_mode(MODE_ALLOW); break;
    case 'c': act_mode(MODE_CALL); break;
    case 'e': act_mode(MODE_TAP1); break;
    case 'w': act_watch(g.cur); break;
    case 'm': act_compose(); break;
    case '/':
    case '%':
        g.send_pct = g.send_pct == 50 ? 100 : 50;
        flash(g.send_pct == 50 ? "預設派兵：50%" : "預設派兵：100%");
        break;
    case 'v':
        if (!ui_voice())
            flash("語音要先開密線（C），而且電腦要裝 sox");
        break;
    case ' ': select_or_send(g.cur); break;
    default:
        if (ch >= '0' && ch <= '9' && g.src >= 0)
            g.count = (g.count * 10 + (ch - '0')) % 100;
    }
}

void input_keys(void)
{
    if (g.modal == MODAL_PAUSE) {
        if (IsKeyPressed(KEY_ESCAPE) && g.modal_frame != g.frame && !settings_typing())
            pause_back();
        return; /* typed characters stay for the settings page's text fields */
    }
    if (g.modal == MODAL_QUIT) {
        if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_Y))
            leave_match();
        if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_N))
            g.modal = MODAL_NONE;
        while (GetCharPressed() > 0) {
        }
        return;
    }
    if (g.mode == MODE_COMPOSE && playing()) {
        if (g.s.world.line[g.s.me] < 0) {
            g.mode = MODE_MAP; /* the other end hung up while we were typing */
            flash("對方已掛斷密線");
        } else {
            compose_keys();
            return;
        }
    }
    if (g.modal == MODAL_PICK) {
        int ch;
        while ((ch = GetCharPressed()) > 0) {
            int k = letter(ch);
            if (k >= 0 && k < g.s.n)
                pick_player(k);
        }
        if (IsKeyPressed(KEY_ESCAPE)) {
            g.mode = MODE_MAP;
            g.modal = MODAL_NONE;
        }
        return;
    }
    if (g.modal == MODAL_MENU) {
        if (IsKeyPressed(KEY_ESCAPE))
            g.modal = MODAL_NONE;
        while (GetCharPressed() > 0) {
        }
        return;
    }

    /* replay controls first, like ui_curses.c */
    if (ui_extra_key && IsKeyPressed(KEY_TAB))
        ui_extra_key('\t');
    int ch;
    while ((ch = GetCharPressed()) > 0) {
        if (ch > 127)
            continue;
        if (ui_extra_key && ui_extra_key(ch))
            continue;
        if (ch == 'q' || ch == 'Q') {
            ask_quit();
            continue;
        }
        if (ch == 's' || ch == 'S') {
            g.muted = !g.muted;
            flash(g.muted ? "音效已關閉" : "音效已開啟");
            continue;
        }
        if (ch == 't' || ch == 'T') {
            theme_toggle();
            flash(theme_is_gufeng() ? "已切換：宣紙水墨古風" : "已切換：暗黑青銅沙盤");
            continue;
        }
        if (g.s.phase != 4 || g.s.map.n == 0)
            continue;
        if (g.cur < 0)
            g.cur = g.s.map.hq[g.s.me];
        if (g.s.replay) {
            if (strchr("hjkl", ch))
                map_key(ch);
            continue;
        }
        map_key(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    }
    if (g.s.phase != 4 || g.s.map.n == 0)
        return;
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT))
        move_cursor(-1, 0);
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT))
        move_cursor(1, 0);
    if (IsKeyPressed(KEY_UP) || IsKeyPressedRepeat(KEY_UP))
        move_cursor(0, -1);
    if (IsKeyPressed(KEY_DOWN) || IsKeyPressedRepeat(KEY_DOWN))
        move_cursor(0, 1);
    if (IsKeyPressed(KEY_ESCAPE)) {
        if (g.src < 0 && g.count == 0 && g.mode == MODE_MAP)
            open_pause(); /* nothing to cancel: the menu */
        g.src = -1;
        g.count = 0;
    }
    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER))
        select_or_send(g.cur);
}

/* ---------- mouse on the board ---------- */

void input_board(void)
{
    if (!ui_live() || g.mouse_taken || g.s.phase != 4) {
        if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            g.drag_src = -1;
            g.dragging = false;
        }
        return;
    }
    int r = g.hover;
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && r >= 0) {
        if (g.s.replay) {
            g.cur = r;
            return;
        }
        g.cur = r;
        if (g.s.world.region[r].units[g.s.me] > 0 && !(g.src >= 0 && map_adjacent(&g.s.map, g.src, r))) {
            g.drag_src = r;
            g.drag_start = GetMousePosition();
            g.dragging = false;
        } else {
            g.drag_src = -1;
            g.dragging = false;
            select_or_send(r);
        }
    }
    if (g.drag_src >= 0 && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
        Vector2 mp = GetMousePosition();
        float dx = mp.x - g.drag_start.x, dy = mp.y - g.drag_start.y;
        if (dx * dx + dy * dy > FS(12) * FS(12))
            g.dragging = true;
    }
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) {
        if (g.dragging && g.drag_src >= 0 && playing()) {
            if (r >= 0 && map_adjacent(&g.s.map, g.drag_src, r)) {
                int n = default_send_count(g.drag_src);
                if (n > 0 && ui_queue_move(g.drag_src, n, r))
                    sfx_play(SFX_SEND);
                g.src = -1;
                g.count = 0;
            }
        } else if (g.drag_src >= 0 && !g.dragging) {
            select_or_send(g.drag_src);
        }
        g.drag_src = -1;
        g.dragging = false;
    }
    if (r >= 0 && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && !g.s.replay) {
        g.cur = r;
        g.menu_region = r;
        g.menu_pos = GetMousePosition();
        g.modal = MODAL_MENU;
        g.modal_frame = g.frame;
    }
    float wheel = GetMouseWheelMove();
    if (wheel != 0 && g.src >= 0) {
        int have = g.s.world.region[g.src].units[g.s.me];
        int n = default_send_count(g.src);
        n += wheel > 0 ? 1 : -1;
        if (n < 1)
            n = 1;
        if (n >= have)
            n = 0;
        g.count = n;
    }
}

/* ---------- overlays on the board ---------- */

static void count_chooser(void)
{
    if (g.src < 0 || !playing())
        return;
    int have = g.s.world.region[g.src].units[g.s.me];
    if (have <= 0) {
        g.src = -1; /* the stack left or was lost */
        return;
    }
    int n = g.count > 0 && g.count < have ? g.count : have;
    if (!cell_in_front(g.src))
        return;
    Rectangle c = cell_rect(g.src);
    float w = FS(254), h = FS(44);
    Rectangle r = {c.x + c.width / 2 - w / 2, c.y + c.height + FS(4), w, h};
    if (r.y + h > g.map.y + g.map.height)
        r.y = c.y - h - FS(4);
    if (r.y < g.map.y)
        r.y = g.map.y;
    if (r.x < g.map.x)
        r.x = g.map.x;
    if (r.x + w > g.map.x + g.map.width)
        r.x = g.map.x + g.map.width - w;
    DrawRectangleRounded(r, 0.4f, 8, C_INK);
    DrawRectangleRoundedLinesEx(r, 0.4f, 8, 1, player_color(g.s.me));
    if (mouse_in(r) && ui_live())
        g.mouse_taken = true;
    Rectangle minus = {r.x + FS(4), r.y + FS(4), FS(40), h - FS(8)};
    Rectangle plus = {r.x + FS(140), r.y + FS(4), FS(40), h - FS(8)};
    Rectangle all = {r.x + FS(184), r.y + FS(4), FS(66), h - FS(8)};
    if (button(minus, "−", n > 1, false))
        g.count = n - 1 > 0 ? n - 1 : 1;
    if (button(plus, "+", n < have, false))
        g.count = n + 1 >= have ? 0 : n + 1;
    if (button(all, "全部", true, g.count == 0))
        g.count = 0;
    char lab[32];
    snprintf(lab, sizeof lab, "%d / %d", n, have);
    text_center(lab, (Rectangle){minus.x + minus.width, r.y, plus.x - minus.x - minus.width, h}, FS(18), C_TEXT);
}

static void compose_box(void)
{
    if (g.mode != MODE_COMPOSE || !playing())
        return;
    int peer = g.s.world.line[g.s.me];
    Rectangle r = {g.map.x, g.map.y + g.map.height - FS(112), g.map.width, FS(108)};
    DrawRectangleRounded(r, theme_is_gufeng() ? 0.04f : 0.15f, 8, C_COMPOSE_BG);
    DrawRectangleRoundedLinesEx(r, theme_is_gufeng() ? 0.04f : 0.15f, 8, FS(1.5f), C_MAGENTA);
    if (mouse_in(r) && ui_live())
        g.mouse_taken = true;
    char head[64];
    snprintf(head, sizeof head, "密線 → %c %s", peer >= 0 ? pletter(peer) : '?', peer >= 0 ? g.s.name[peer] : "");
    text(head, r.x + FS(12), r.y + FS(8), FS(16), C_MAGENTA);
    Rectangle field = {r.x + FS(12), r.y + FS(32), r.width - FS(170), FS(36)};
    DrawRectangleRounded(field, theme_is_gufeng() ? 0.10f : 0.3f, 6, C_FIELD_BG);
    if (theme_is_gufeng())
        DrawRectangleRoundedLinesEx(field, 0.10f, 6, 1.0f, Fade(C_EDGE, 0.65f));
    text_edit_draw(field, g.draft, &g.draft_cur, FS(18), true, &g.draft_blink, C_TEXT, C_MAGENTA);
    Rectangle send = {field.x + field.width + FS(8), field.y, FS(70), field.height};
    Rectangle cancel = {send.x + FS(76), field.y, FS(66), field.height};
    if (button_colored(send, "送出", C_MAGENTA, g.draft_len > 0)) {
        if (!ui_send_line(g.draft)) {
            flash("密線已斷，訊息沒送出");
            sfx_play(SFX_ERROR);
        }
        g.draft_len = 0;
        g.draft_cur = 0;
        g.draft[0] = '\0';
        g.mode = MODE_MAP;
        return;
    }
    if (button(cancel, "取消", true, false)) {
        g.mode = MODE_MAP;
        return;
    }
    /* quick phrases (Tab cycles them, like the terminal) */
    float x = r.x + FS(12), y = r.y + FS(76);
    char where[8];
    gui_region_name(g.cur, where);
    for (int i = 0; i < NQUICK; i++) {
        char q[64];
        snprintf(q, sizeof q, quick[i], where);
        float w = text_size(q, FS(15)).x + FS(20);
        Rectangle chip = {x, y, w, FS(26)};
        if (button_colored(chip, q, C_MAGENTA, true)) {
            snprintf(g.draft, sizeof g.draft, "%s", q);
            g.draft_len = (int)strlen(g.draft);
            g.draft_cur = g.draft_len;
            g.draft_blink = g.now;
        }
        x += w + FS(6);
    }
    text_right("Tab 快捷短句  Enter 送出  Esc 取消  Cmd/Ctrl+V 貼上", r.x + r.width - FS(12), y + FS(4), FS(14), C_FAINT);
}

static void prompt_line(void)
{
    const char *msg = NULL;
    Color c = C_GOLD;
    if (g.now < flash_until)
        msg = flash_msg;
    if (!msg || g.mode == MODE_COMPOSE)
        return;
    float a = (float)fmin(1.0, (flash_until - g.now) * 2);
    Vector2 m = text_size(msg, FS(16));
    Rectangle r = {g.map.x + g.map.width / 2 - m.x / 2 - FS(16), g.map.y + g.map.height - FS(44), m.x + FS(32), FS(34)};
    DrawRectangleRounded(r, 0.5f, 8, Fade(C_INK, 0.90f * a));
    DrawRectangleRoundedLinesEx(r, 0.5f, 8, 1, Fade(c, a));
    text_center(msg, r, FS(16), Fade(c, a));
}

void overlays_draw(void)
{
    count_chooser();
    compose_box();
    prompt_line();
}

/* ---------- modals ---------- */

static bool click_outside(Rectangle r)
{
    return g.frame != g.modal_frame && (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) &&
           !mouse_in(r);
}

static void context_menu(void)
{
    int r = g.menu_region;
    if (r < 0 || r >= g.s.map.n || !playing()) {
        g.modal = MODAL_NONE;
        return;
    }
    const Region *gr = &g.s.world.region[r];
    int me = g.s.me;
    bool own = gr->units[me] > 0;
    bool can_send = g.src >= 0 && g.src != r && map_adjacent(&g.s.map, g.src, r);
    bool have_watch = false;
    for (int i = 0; i < g.s.nhand; i++)
        have_watch = have_watch || g.s.hand[i] == CARD_WATCH;
    struct {
        const char *label;
        bool on;
    } items[] = {
        {can_send ? "派兵到這座城" : own ? "選取這座城的人馬" : "（這座城沒有你的人馬）", can_send || own},
        {"聯手：選這座城裡的一方…", true},
        {"用監視卡看這一帶", have_watch},
        {"取消", true},
    };
    int n = (int)(sizeof items / sizeof items[0]);
    char rn[8], title[32];
    gui_region_name(r, rn);
    snprintf(title, sizeof title, "城池 %s", rn);
    float w = FS(290), ih = FS(42), h = FS(40) + ih * (float)n;
    Rectangle box = {g.menu_pos.x, g.menu_pos.y, w, h};
    if (box.x + w > GetScreenWidth())
        box.x = (float)GetScreenWidth() - w - FS(4);
    if (box.y + h > GetScreenHeight())
        box.y = (float)GetScreenHeight() - h - FS(4);
    DrawRectangleRounded(box, 0.08f, 8, C_INK);
    DrawRectangleRoundedLinesEx(box, 0.08f, 8, 1, C_BRONZE);
    text(title, box.x + FS(12), box.y + FS(9), FS(16), C_DIM);
    for (int i = 0; i < n; i++) {
        Rectangle it = {box.x + FS(6), box.y + FS(36) + ih * (float)i, w - FS(12), ih - FS(4)};
        if (button_colored(it, items[i].label, i == 2 ? C_GOLD : C_BLUE, items[i].on)) {
            g.modal = MODAL_NONE;
            switch (i) {
            case 0: select_or_send(r); break;
            case 1: act_join(r); break;
            case 2: act_watch(r); break;
            default: break;
            }
            return;
        }
    }
    if (click_outside(box))
        g.modal = MODAL_NONE;
}

static void picker(void)
{
    if (!playing()) {
        g.modal = MODAL_NONE;
        g.mode = MODE_MAP;
        return;
    }
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)W, (int)H, C_SCRIM);
    const World *w = &g.s.world;
    int me = g.s.me;
    char title[96];
    const char *hint = "";
    int jcount[MAX_P] = {0};
    if (g.mode == MODE_JOIN) {
        char rn[8];
        gui_region_name(g.join_region, rn);
        join_sides(g.join_region, jcount);
        snprintf(title, sizeof title, "在 %s 跟誰聯手？", rn);
        hint = "選帶頭的人；他要先允許你（他按 P）才加得進去（R4.2）";
    } else if (g.mode == MODE_ALLOW) {
        snprintf(title, sizeof title, "允許誰加入你？");
        hint = "再選一次可以取消允許（R4.1）";
    } else if (g.mode == MODE_CALL) {
        snprintf(title, sizeof title, "打密線給誰？");
        hint = "正在通話的那位：選他就掛斷（R6.4）";
    } else if (g.mode == MODE_TAP1) {
        snprintf(title, sizeof title, "監聽誰的密線？選第一個人");
        hint = "他們之間的訊息會複製給你";
    } else {
        snprintf(title, sizeof title, "監聽 %c 和誰？", pletter(g.tap_first));
        hint = "選第二個人";
    }
    float bw = FS(170), bh = FS(48), gap = FS(10);
    int cols = g.s.n > 4 ? 4 : g.s.n;
    int rows = (g.s.n + cols - 1) / cols;
    float pw = (float)cols * (bw + gap) + gap + FS(20), ph = FS(116) + (float)rows * (bh + gap);
    Rectangle box = {W / 2 - pw / 2, H / 2 - ph / 2, pw, ph};
    DrawRectangleRounded(box, 0.08f, 8, C_PANEL);
    DrawRectangleRoundedLinesEx(box, 0.08f, 8, 1, C_BRONZE);
    text(title, box.x + FS(20), box.y + FS(16), FS(20), C_TEXT);
    text(hint, box.x + FS(20), box.y + FS(44), FS(15), C_DIM);
    for (int k = 0; k < g.s.n; k++) {
        Rectangle b = {box.x + FS(20) + (float)(k % cols) * (bw + gap), box.y + FS(76) + (float)(k / cols) * (bh + gap), bw, bh};
        bool en = (g.mode == MODE_TAP1 || g.mode == MODE_TAP2) ? !(g.mode == MODE_TAP2 && k == g.tap_first)
                  : g.mode == MODE_JOIN                         ? jcount[k] > 0
                                                                : k != me;
        char lab[64];
        const char *state = "";
        char jst[32];
        if (g.mode == MODE_JOIN && k != me) {
            if (jcount[k] > 0)
                snprintf(jst, sizeof jst, "  %d 人", jcount[k]);
            else
                snprintf(jst, sizeof jst, "  不在這");
            state = jst;
        }
        if (g.mode == MODE_ALLOW && k != me && (w->allow[me] >> k & 1))
            state = "  允許中";
        if (g.mode == MODE_CALL && w->line[me] == k)
            state = "  掛斷";
        else if (g.mode == MODE_CALL && w->line[k] >= 0 && k != me)
            state = "  忙線";
        snprintf(lab, sizeof lab, "%c %s%s", pletter(k), g.s.name[k], k == me ? "（你）" : state);
        if (button_colored(b, lab, player_color(k), en)) {
            pick_player(k);
            return;
        }
    }
    Rectangle cancel = {box.x + box.width - FS(120), box.y + FS(12), FS(100), FS(38)};
    if (button(cancel, "取消 Esc", true, false) || click_outside(box)) {
        g.modal = MODAL_NONE;
        g.mode = MODE_MAP;
    }
}

static void quit_confirm(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)W, (int)H, C_SCRIM);
    Rectangle box = {W / 2 - FS(220), H / 2 - FS(90), FS(440), FS(180)};
    if (theme_is_gufeng()) {
        panel(box, C_PANEL);
        DrawRectangleLinesEx(box, FS(1.6f), C_RED);
    } else {
        DrawRectangleRounded(box, 0.1f, 8, C_PANEL);
        DrawRectangleRoundedLinesEx(box, 0.1f, 8, 1, C_RED);
    }
    text("離開這一局？", box.x + FS(24), box.y + FS(20), FS(22), C_TEXT);
    text_wrap("離開後你算離線：人馬原地不動、行軍退回出發地（R7.4），其他人照常繼續。", box.x + FS(24),
              box.y + FS(58), FS(16), box.width - FS(48), C_DIM, true);
    Rectangle stay = {box.x + box.width - FS(236), box.y + box.height - FS(58), FS(104), FS(40)};
    Rectangle leave = {box.x + box.width - FS(124), box.y + box.height - FS(58), FS(104), FS(40)};
    if (button(stay, "繼續 N", true, false))
        g.modal = MODAL_NONE;
    if (button_colored(leave, "離開 Y", C_RED, true))
        leave_match();
}

/* ---------- pause menu (Esc): the match goes on, this only covers the screen ---------- */

static bool pause_settings;

void open_pause(void)
{
    if (g.s.replay || g.s.phase != 4) {
        ask_quit();
        return;
    }
    g.modal = MODAL_PAUSE;
    g.modal_frame = g.frame;
    pause_settings = false;
}

void pause_back(void)
{
    if (pause_settings) {
        pause_settings = false;
        config_save();
    } else {
        g.modal = MODAL_NONE;
    }
}

static void pause_menu(void)
{
    float W = (float)GetScreenWidth(), H = (float)GetScreenHeight();
    DrawRectangle(0, 0, (int)W, (int)H, C_SCRIM);
    menu_begin();
    if (pause_settings) {
        if (settings_card(false))
            pause_back();
    } else {
        switch (pause_card()) {
        case 1: g.modal = MODAL_NONE; break;
        case 2: pause_settings = true; break;
        case 3:
            g.modal = MODAL_QUIT;
            g.modal_frame = g.frame;
            break;
        default: break;
        }
    }
    menu_end();
}

void modals_draw(void)
{
    g.in_modal = true;
    switch (g.modal) {
    case MODAL_MENU: context_menu(); break;
    case MODAL_PICK: picker(); break;
    case MODAL_QUIT: quit_confirm(); break;
    case MODAL_PAUSE: pause_menu(); break;
    default: break;
    }
    g.in_modal = false;
}

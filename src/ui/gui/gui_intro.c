/* gui_intro.c - 開局介紹: a ~50 s guided tour of this match's map before tick 0
 *
 * A room hosted with 開局介紹 on runs zh-server --intro, which only lengthens the start countdown (MSG_START
 * carries it). Every zh-gui that sees a countdown longer than INTRO_MIN_MS plays this tour over the real board:
 * the camera glides from castle to castle while cards explain the goal, the score, each kind of castle the map
 * actually has, the controls, and tips for this map and this seat. The timeline runs on the countdown itself
 * (total - countdown_ms), so every screen shows the same scene and the tour ends exactly at tick 0; the last
 * 3 s are the 3-2-1. Skipping only hides the tour: the countdown, and so the match, is the same for everyone.
 *
 * Nothing secret is shown: before tick 0 the whole world comes from the map file, so the fog is lifted for the
 * first scenes and rolls back in when the controls are explained.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gui.h"

#define INTRO_MIN_MS 8000 /* a shorter countdown is the plain 3-2-1 */
#define TAIL_MS 3000      /* the 3-2-1 at the end */
#define MAX_LINES 5
#define LINE_LEN 256

enum { SC_GOAL, SC_HQ, SC_SCORE, SC_KINDS, SC_PLAY, SC_TIP, SC_TAIL, SC_N };
static const float scene_len[SC_TAIL] = {4, 5, 6, 4, 6, 5}; /* nominal seconds (SC_KINDS uses kind_weight), scaled to the countdown */
static const char *const scene_title[SC_TAIL] = {"目標", "你的主城", "計分", "城池", "基本玩法", "本圖提示"};

/* the castle kinds a map may have, in the order they are shown */
enum { K_PASS, K_CITY, K_BARRACKS, K_FORT, K_RICH, K_N };

static struct {
    bool on;           /* the tour is playing */
    bool done;         /* played or skipped in this match: never again */
    int64_t total;     /* the countdown when we first saw it, ms */
    int scene, sub;    /* where the camera was last sent (sub: which kind in SC_KINDS) */
    double scene_at;   /* g.now when the current scene (or kind) began: card fade-in */
    int last_sec;      /* 3-2-1 sound */
    bool counting;     /* the countdown was running last frame (SFX_GO when it ends) */
    double go_at;      /* g.now of tick 0, for the 開戰 flash */
    /* worked out once from the map */
    int hq;            /* our capital */
    int nk, kind[K_N], rep[K_N]; /* kinds this map has, and the one nearest our capital for each */
    int demo_to;       /* where the drag demo sends men from our capital */
    int dist[MAX_R];   /* roads from our capital */
} I;

static float kind_weight(int k)
{
    /* 關隘、重鎮各有三行說明，給 6 秒；其餘兩行給 4 秒 */
    return (k == K_PASS || k == K_CITY) ? 6.0f : 4.0f;
}

static float scene_weight(int s)
{
    if (s < 0 || s >= SC_TAIL)
        return 0;
    if (s == SC_KINDS && I.nk > 0) {
        float w = 0;
        for (int i = 0; i < I.nk; i++)
            w += kind_weight(I.kind[i]);
        return w;
    }
    return scene_len[s];
}

static void scene_bounds(int s, float body, float *t0, float *t1)
{
    float sum = 0, before = 0;
    for (int i = 0; i < SC_TAIL; i++) {
        float w = scene_weight(i);
        if (i < s)
            before += w;
        sum += w;
    }
    *t0 = before / sum * body;
    *t1 = s < SC_TAIL ? (before + scene_weight(s)) / sum * body : body + TAIL_MS / 1000.0f;
}

static void kind_bounds(int sub, float body, float *t0, float *t1)
{
    float s0, s1;
    scene_bounds(SC_KINDS, body, &s0, &s1);
    if (I.nk <= 0) {
        *t0 = s0;
        *t1 = s1;
        return;
    }
    float sum = 0, before = 0;
    for (int i = 0; i < I.nk; i++) {
        float w = kind_weight(I.kind[i]);
        if (i < sub)
            before += w;
        sum += w;
    }
    *t0 = s0 + before / sum * (s1 - s0);
    *t1 = s0 + (before + kind_weight(I.kind[sub])) / sum * (s1 - s0);
}

static float elapsed(void) { return (float)(I.total - g.s.countdown_ms) / 1000.0f; }
static float body_sec(void) { return (float)(I.total - TAIL_MS) / 1000.0f; }

static int scene_at(float t)
{
    for (int s = 0; s < SC_TAIL; s++) {
        float t0, t1;
        scene_bounds(s, body_sec(), &t0, &t1);
        if (t < t1)
            return s;
    }
    return SC_TAIL;
}

/* which of our kinds is on in SC_KINDS at time t */
static int kind_at(float t)
{
    if (I.nk <= 0)
        return 0;
    float body = body_sec();
    for (int i = 0; i < I.nk; i++) {
        float t0, t1;
        kind_bounds(i, body, &t0, &t1);
        if (t < t1)
            return i;
    }
    return I.nk - 1;
}

static int kind_of(int r)
{
    const Map *m = &g.s.map;
    if (m->type[r] == REGION_HQ)
        return -1;
    if (m->kind[r] == KIND_PASS)
        return K_PASS;
    if (m->kind[r] == KIND_CITY)
        return K_CITY;
    switch (m->trait[r]) {
    case TRAIT_BARRACKS: return K_BARRACKS;
    case TRAIT_FORT: return K_FORT;
    case TRAIT_RICH: return K_RICH;
    default: return -1;
    }
}

static void roads_from(int src, int dist[MAX_R])
{
    const Map *m = &g.s.map;
    int q[MAX_R], qh = 0, qt = 0;
    for (int r = 0; r < MAX_R; r++)
        dist[r] = -1;
    if (src < 0 || src >= m->n)
        return;
    dist[src] = 0;
    q[qt++] = src;
    while (qh < qt) {
        int r = q[qh++];
        for (int i = 0; i < m->nadj[r]; i++) {
            int o = m->adj[r][i];
            if (o < m->n && dist[o] < 0) {
                dist[o] = dist[r] + 1;
                q[qt++] = o;
            }
        }
    }
}

/* nearer by road first, then by id: every screen picks the same castle */
static bool nearer(int a, int b)
{
    int da = I.dist[a] < 0 ? 999 : I.dist[a], db = I.dist[b] < 0 ? 999 : I.dist[b];
    return da != db ? da < db : a < b;
}

static void study_map(void)
{
    const Map *m = &g.s.map;
    I.hq = g.s.map.hq[g.s.me];
    roads_from(I.hq, I.dist);
    int rep[K_N];
    for (int k = 0; k < K_N; k++)
        rep[k] = -1;
    for (int r = 0; r < m->n; r++) {
        int k = kind_of(r);
        if (k >= 0 && (rep[k] < 0 || nearer(r, rep[k])))
            rep[k] = r;
    }
    I.nk = 0;
    for (int k = 0; k < K_N; k++)
        if (rep[k] >= 0) {
            I.kind[I.nk] = k;
            I.rep[I.nk] = rep[k];
            I.nk++;
        }
    /* the drag demo: toward our own pass if we have one next door, else any neighbour */
    I.demo_to = -1;
    for (int i = 0; i < m->nadj[I.hq]; i++) {
        int o = m->adj[I.hq][i];
        if (I.demo_to < 0 || (m->kind[o] == KIND_PASS && m->kind[I.demo_to] != KIND_PASS))
            I.demo_to = o;
    }
}

/* the whole board, a little further and higher than usual: the card covers the bottom of the screen */
static void overview_above_card(void) { map_cam_frame(0.0f, 1.7f, 16.0f); }

static void camera_for(int scene, int sub)
{
    const float lift = 0.17f;
    switch (scene) {
    case SC_GOAL: overview_above_card(); break;
    case SC_HQ: map_cam_focus(I.hq, 6.5f, lift); break;
    case SC_SCORE: overview_above_card(); break;
    case SC_KINDS:
        if (I.nk > 0)
            map_cam_focus(I.rep[sub], 7.0f, lift);
        else
            overview_above_card();
        break;
    case SC_PLAY: map_cam_focus(I.demo_to >= 0 ? I.demo_to : I.hq, 8.0f, lift); break;
    case SC_TIP: map_cam_focus(I.hq, 11.0f, lift); break;
    default: map_cam_overview(); break;
    }
}

static void stop(bool to_overview)
{
    I.on = false;
    I.done = true;
    map_cam_ease(0);
    if (to_overview)
        map_cam_overview();
}

void intro_reset(void)
{
    if (I.on)
        map_cam_ease(0);
    memset(&I, 0, sizeof I);
    I.scene = -1;
    I.last_sec = -1;
}

bool intro_active(void) { return I.on; }

bool intro_reveal(void)
{
    if (!I.on)
        return false;
    return scene_at(elapsed()) < SC_PLAY;
}

static void skip(void)
{
    stop(true);
    sfx_play(SFX_CLICK);
}

void intro_update(void)
{
    bool live = g.s.phase == 4 && !g.s.replay && !g.s.spectator && g.s.map.n > 0 && g.s.me >= 0 && g.s.me < g.s.n;
    bool counting = live && g.s.world.tick == 0 && g.s.countdown_ms > 0;

    /* the last seconds count down out loud, tour or not; tick 0 sounds the start */
    if (counting && g.s.countdown_ms <= TAIL_MS) {
        int sec = (int)((g.s.countdown_ms + 999) / 1000);
        if (sec != I.last_sec)
            sfx_play(SFX_COUNT);
        I.last_sec = sec;
    }
    if (I.counting && !counting && live) {
        sfx_play(SFX_GO);
        I.go_at = g.now;
    }
    I.counting = counting;

    if (!I.on && !I.done && counting && g.s.countdown_ms > INTRO_MIN_MS) {
        I.on = true;
        I.total = g.s.countdown_ms;
        I.scene = -1;
        study_map();
        map_cam_ease(2.2f); /* a slow glide, not the snappy scroll-wheel camera */
    }
    if (!I.on)
        return;
    if (!counting) { /* tick 0 (or the match went away) */
        stop(false);
        return;
    }
    if (IsKeyPressed(KEY_ESCAPE) || IsKeyPressed(KEY_SPACE) || IsKeyPressed(KEY_ENTER) ||
        IsKeyPressed(KEY_KP_ENTER)) {
        skip();
        return;
    }
    float t = elapsed();
    int s = scene_at(t);
    int sub = s == SC_KINDS ? kind_at(t) : 0;
    if (s != I.scene || sub != I.sub) {
        if (s < SC_TAIL)
            sfx_play(SFX_CARD);
        I.scene = s;
        I.sub = sub;
        I.scene_at = g.now;
        camera_for(s, sub);
    }
}

/* ---------- words ---------- */

static const char *map_display_name(void)
{
    const Map *m = &g.s.map;
    if (m->title[0])
        return m->title;
    for (int r = 0; r < m->n; r++)
        if (m->kind[r] != KIND_PLAIN)
            return "問鼎";
    return "棋枰";
}

static void secs_text(char *out, size_t cap, int ticks)
{
    int s = ticks / TICKS_PER_SEC;
    if (s <= 60)
        snprintf(out, cap, "%d 秒", s);
    else if (s % 60 == 0)
        snprintf(out, cap, "%d 分鐘", s / 60);
    else if (s > 60)
        snprintf(out, cap, "%d 分 %d 秒", s / 60, s % 60);
    else
        snprintf(out, cap, "%d 秒", s);
}

static void pct_text(char *out, size_t cap, int pct)
{
    if (pct % 100 == 0)
        snprintf(out, cap, "×%d", pct / 100);
    else if (pct % 10 == 0)
        snprintf(out, cap, "×%d.%d", pct / 100, pct / 10 % 10);
    else
        snprintf(out, cap, "×%d.%02d", pct / 100, pct % 100);
}

typedef struct {
    const char *title;      /* map title ("" = any) */
    const char *seat;       /* capital's label, NULL = the whole map */
    const char *tip;
} Tip;

/* Hand-written tips for the historical maps: one for the map, one per capital. Generated maps get theirs
 * worked out from the map instead (map_tip / seat_tip). */
static const Tip tips[] = {
    {"戰國七雄", NULL, "洛陽、定陶兩座重鎮在中原，誰先拿下誰就領先；夾在中間的魏、韓最先遇敵。"},
    {"戰國七雄", "秦", "函谷關、武關兩道關把門，易守難攻；但東出路遠，先拿穩關隘再出關。"},
    {"戰國七雄", "齊", "背山面海只有兩條路：平陰關與河間。守住平陰關，往河間、燕趙發展。"},
    {"戰國七雄", "楚", "方城關是北上之門，宛城在側；楚地大而路遠，先穩住再北上爭洛陽。"},
    {"戰國七雄", "趙", "上黨、中山、濮陽、井陘關都在門口：四通八達，機會多也四面受敵。"},
    {"戰國七雄", "燕", "偏處北方，只鄰中山與河間，開局最安全；別錯過擴張的時機。"},
    {"戰國七雄", "魏", "四戰之地：洛陽、定陶兩座重鎮都在隔壁，也最容易被圍攻，結盟是關鍵。"},
    {"戰國七雄", "韓", "最小的一國，但洛陽就在門口；跟魏聯手搶下洛陽是好開局。"},
    {"三國鼎立", NULL, "許昌、襄陽、長安三座重鎮鼎足而立；三家之外的群雄，是盟友也是獵物。"},
    {"三國鼎立", "魏", "許昌就在身邊，虎牢關擋住西面；北方的薊城可以先收。"},
    {"三國鼎立", "吳", "濡須關守住北面，柴桑通往荊州；江東好守，等待時機。"},
    {"三國鼎立", "蜀", "襄陽重鎮在旁，江陵、柴桑兩翼；先取襄陽，站穩荊州。"},
    {"三國鼎立", "益州", "劍門關在北、白帝城在東；益州天險，不出擊就會被困住。"},
    {"三國鼎立", "西涼", "長安重鎮在東、天水在南；先拿長安。"},
    {"三國鼎立", "漢中", "長安與陽平關都相鄰；漢中夾在西涼與益州之間，結盟求生。"},
    {"三國鼎立", "遼東", "只有遼西一條路，最偏遠也最安全；早點出遼西，別被遺忘。"},
    {"春秋爭霸", NULL, "洛邑（周天子）是唯一的重鎮；鄭、宋夾在晉楚之間，最先成為戰場。"},
    {"春秋爭霸", "晉", "崤關、太行關兩道關口；往東是衛、往南是洛邑，爭霸中原。"},
    {"春秋爭霸", "楚", "方城關是北上之門，隨在南方；先收隨，再出方城問鼎中原。"},
    {"春秋爭霸", "齊", "只靠平陰關一條路，最好守；出關之後魯、衛可取。"},
    {"春秋爭霸", "秦", "崤關、武關把守，偏居西陲；一出崤關就和晉正面相遇。"},
    {"春秋爭霸", "吳", "與越相鄰，昭關、徐可出；吳越相爭，別讓中原坐收漁利。"},
    {"春秋爭霸", "越", "只鄰吳與昭關：臥薪嘗膽，等吳出兵時從背後一擊。"},
    {"春秋爭霸", "宋", "夾在鄭、魯之間，沒有關隘可守，要靠結盟。"},
    {"春秋爭霸", "鄭", "緊鄰洛邑重鎮，又是晉楚必經之路：先取洛邑，否則被兩強夾擊。"},
    {"楚漢相爭", NULL, "滎陽是楚漢之間唯一的重鎮；漢困在漢中，三秦守著關中。"},
    {"楚漢相爭", "楚", "定陶、九江在側，兵強地廣；西進滎陽，別讓漢走出關中。"},
    {"楚漢相爭", "漢", "困在漢中，只能出陳倉關、武關：暗度陳倉，先取三秦。"},
    {"楚漢相爭", "趙", "井陘關擋住西面，鉅鹿在東；坐看楚漢，伺機而動。"},
    {"楚漢相爭", "齊", "鉅鹿、定陶兩路；夾在楚與燕趙之間，結盟決定生死。"},
    {"楚漢相爭", "燕", "井陘關與鉅鹿兩條路，偏處北方；先穩，再圖中原。"},
    {"楚漢相爭", "雍", "守著陳倉關，正對著漢；三秦聯手才擋得住漢軍。"},
    {"楚漢相爭", "塞", "函谷關、武關都在手邊，是關中門戶；東出可爭滎陽。"},
    {"楚漢相爭", "翟", "三秦之北，平陽可取；跟雍、塞同進退。"},
};

static const char *find_tip(const char *seat)
{
    const Map *m = &g.s.map;
    for (size_t i = 0; i < sizeof tips / sizeof tips[0]; i++)
        if (strcmp(tips[i].title, m->title) == 0 &&
            ((seat == NULL && tips[i].seat == NULL) || (seat && tips[i].seat && strcmp(tips[i].seat, seat) == 0)))
            return tips[i].tip;
    return NULL;
}

/* the whole map in a sentence */
static void map_tip(char *out, size_t cap)
{
    const Map *m = &g.s.map;
    const Params *p = &g.s.params;
    const char *t = m->title[0] ? find_tip(NULL) : NULL;
    if (t) {
        snprintf(out, cap, "%s", t);
        return;
    }
    bool pass = false, city = false;
    int traits = 0, trait = -1;
    for (int r = 0; r < m->n; r++) {
        pass |= m->kind[r] == KIND_PASS;
        city |= m->kind[r] == KIND_CITY;
        if (m->trait[r] != TRAIT_NONE) {
            traits |= 1 << m->trait[r];
            trait = m->trait[r];
        }
    }
    if (!pass && !city && !traits) {
        snprintf(out, cap, "每座城都一樣：中立城守軍 %d 人，你開局 %d 人。比的是誰先出手、跟誰結盟。",
                 p->neutral_units, p->start_units);
        return;
    }
    char tr[96] = "";
    if (traits == (1 << TRAIT_FORT))
        snprintf(tr, sizeof tr, "邊境城全是要塞，打下來就很難被搶回。");
    else if (traits && trait >= 0)
        snprintf(tr, sizeof tr, "邊境城各有特產，挑對你最有用的先拿。");
    snprintf(out, cap, "%s%s",
             pass && city ? "每座主城外都有自己的關隘；中央的重鎮一個人吃不下，找鄰居聯手。"
             : pass       ? "每座主城外都有自己的關隘，守住它，主城就安全。"
                          : "重鎮守軍多，一個人吃不下，找鄰居聯手。",
             tr);
}

/* our seat in a sentence: the hand-written one, else worked out from the roads */
static void seat_tip(char *out, size_t cap)
{
    const Map *m = &g.s.map;
    const Params *p = &g.s.params;
    char hq[REGION_NAME_LEN];
    gui_region_name(I.hq, hq);
    const char *seat = m->nation[I.hq][0] ? m->nation[I.hq] : m->label[I.hq];
    const char *t = m->title[0] ? find_tip(seat) : NULL;
    if (t) {
        snprintf(out, cap, "%s", t);
        return;
    }
    out[0] = '\0';
    /* our own pass(es) next door */
    int own_pass = -1, npass = 0;
    for (int i = 0; i < m->nadj[I.hq]; i++) {
        int o = m->adj[I.hq][i];
        if (m->kind[o] == KIND_PASS) {
            own_pass = o;
            npass++;
        }
    }
    int city = -1;
    for (int r = 0; r < m->n; r++)
        if (m->kind[r] == KIND_CITY && I.dist[r] > 0 && (city < 0 || nearer(r, city)))
            city = r;
    char a[160] = "", b[160] = "";
    if (npass == 1 && m->nadj[I.hq] == 1) {
        char pn[REGION_NAME_LEN];
        gui_region_name(own_pass, pn);
        snprintf(a, sizeof a, "你的主城只有一條路，經過自己的關隘%s。", pn);
    }
    if (city >= 0) {
        char cn[REGION_NAME_LEN];
        gui_region_name(city, cn);
        snprintf(b, sizeof b, "最近的重鎮是%s：守軍 %d 人，離你 %d 段路。", cn, engine_garrison(m, p, city),
                 I.dist[city]);
    }
    snprintf(out, cap, "%s%s", a, b);
}

/* the nearest rival capital still in play */
static void rival_tip(char *out, size_t cap)
{
    const Map *m = &g.s.map;
    int best = -1;
    for (int k = 0; k < g.s.n; k++) {
        if (k == g.s.me || g.s.world.eliminated[k])
            continue;
        int r = m->hq[k];
        if (I.dist[r] > 0 && (best < 0 || nearer(r, m->hq[best])))
            best = k;
    }
    out[0] = '\0';
    if (best < 0)
        return;
    char hn[REGION_NAME_LEN];
    gui_region_name(m->hq[best], hn);
    snprintf(out, cap, "離你最近的對手是%s：主城%s，離你 %d 段路。行軍一段 %d 秒，目的地要到了才揭曉。", pname(best),
             hn, I.dist[m->hq[best]], g.s.params.march_ticks / TICKS_PER_SEC);
}

static const char *kind_name(int k)
{
    static const char *const n[K_N] = {"關隘", "重鎮", "兵營", "要塞", "富庶"};
    return k >= 0 && k < K_N ? n[k] : "";
}

static int scene_lines(int s, int sub, char lines[MAX_LINES][LINE_LEN], const char **title, int *kind_r)
{
    const Map *m = &g.s.map;
    const Params *p = &g.s.params;
    char a[48], b[48];
    int n = 0;
    *kind_r = -1;
    *title = s < SC_TAIL ? scene_title[s] : "";
    switch (s) {
    case SC_GOAL:
        secs_text(a, sizeof a, p->match_ticks);
        snprintf(lines[n++], LINE_LEN, "地圖「%s」，%d 人，一局 %s。", map_display_name(), g.s.n, a);
        snprintf(lines[n++], LINE_LEN, "時間到時積分最高的人獲勝；或者成為最後還活著的一方。");
        snprintf(lines[n++], LINE_LEN, "失去所有城池、場上也沒有兵，就會覆滅出局。");
        break;
    case SC_HQ: {
        char hn[REGION_NAME_LEN];
        gui_region_name(I.hq, hn);
        int units = g.s.world.region[I.hq].units[g.s.me];
        snprintf(lines[n++], LINE_LEN, "這是你的主城「%s」，開局 %d 人；每座城每 %d 秒自動徵兵 1 人（上限 %d）。", hn,
                 units, p->spawn_interval / TICKS_PER_SEC, p->city_cap);
        secs_text(a, sizeof a, p->hq_protect_ticks);
        if (p->hq_defense_pct > 100) {
            pct_text(b, sizeof b, p->hq_defense_pct);
            snprintf(lines[n++], LINE_LEN, "開局 %s內別人進不來；之後在自己主城守城，戰力 %s。", a, b);
        } else {
            snprintf(lines[n++], LINE_LEN, "開局 %s內別人進不來，先放心出兵。", a);
        }
        seat_tip(lines[n], LINE_LEN);
        if (lines[n][0])
            n++;
        break;
    }
    case SC_SCORE: {
        bool city = false, rich = false;
        int rc = -1, rr = -1;
        for (int r = 0; r < m->n; r++) {
            if (m->kind[r] == KIND_CITY && !city) {
                city = true;
                rc = r;
            }
            if (m->trait[r] == TRAIT_RICH && !rich) {
                rich = true;
                rr = r;
            }
        }
        char extra[96] = "";
        if (city && rich)
            snprintf(extra, sizeof extra, "（重鎮 ×%d、富庶 ×%d）", engine_score_mult(m, p, rc), engine_score_mult(m, p, rr));
        else if (city)
            snprintf(extra, sizeof extra, "（重鎮 ×%d）", engine_score_mult(m, p, rc));
        else if (rich)
            snprintf(extra, sizeof extra, "（富庶 ×%d）", engine_score_mult(m, p, rr));
        int per = p->territory_centi / CENTI;
        snprintf(lines[n++], LINE_LEN, "每座城每秒 +%d 分%s：城越多、分越多。", per > 0 ? per : 1, extra);
        secs_text(a, sizeof a, p->endgame_ticks);
        snprintf(lines[n++], LINE_LEN, "最後 %s 是「收網」：所有得分 ×%d，局勢最容易翻盤。", a, p->endgame_mult);
        snprintf(lines[n++], LINE_LEN, "交火打贏拿戰功，以少勝多拿得越多；倒戈開火不給戰功，還會全場曝光。");
        snprintf(lines[n++], LINE_LEN, "每奪一座城就得到一張情報卡（斥候、細作），最多 %d 張。", p->hand_max);
        break;
    }
    case SC_KINDS: {
        if (I.nk <= 0) {
            *title = "城池";
            snprintf(lines[n++], LINE_LEN, "這張圖的城池沒有分類：每座城的分數、徵兵都一樣。");
            snprintf(lines[n++], LINE_LEN, "中立城有 %d 名守軍，清光就歸你；奪城即時生效。", p->neutral_units);
            break;
        }
        int k = I.kind[sub], r = I.rep[sub];
        *kind_r = r;
        *title = kind_name(k);
        char note[96] = "";
        gui_castle_type_note(r, note, sizeof note);
        char rn[REGION_NAME_LEN];
        gui_region_name(r, rn);
        int cnt = 0;
        for (int o = 0; o < m->n; o++)
            cnt += kind_of(o) == k;
        snprintf(lines[n++], LINE_LEN, "%s：%s。本圖 %d 座，離你最近的是%s。", kind_name(k), note, cnt, rn);
        switch (k) {
        case K_PASS:
            snprintf(lines[n++], LINE_LEN, "守城的一方（包括還沒被打下時的中立守軍）交火時戰力加成：易守難攻。");
            snprintf(lines[n++], LINE_LEN, "關隘是進出的要道：要打別人的主城，多半得先破關。");
            break;
        case K_CITY:
            snprintf(lines[n++], LINE_LEN, "中立守軍 %d 人，一個人通常吃不下：找人結盟，一起攻城。", engine_garrison(m, p, r));
            snprintf(lines[n++], LINE_LEN, "拿下後分數多、徵兵快，是全場的焦點，也是眾矢之的。");
            break;
        case K_BARRACKS:
            snprintf(lines[n++], LINE_LEN, "一般城徵兵到 %d 人就停，兵營能一直囤到 %d 人：前線的兵源。", p->city_cap,
                     engine_unit_cap(m, p, r));
            break;
        case K_FORT:
            snprintf(lines[n++], LINE_LEN, "守城的一方交火時戰力加成；打下來之後，別人也很難搶回去。");
            break;
        case K_RICH:
            snprintf(lines[n++], LINE_LEN, "守軍比一般城多（%d 人），但每秒的分數加倍：越早拿下越賺。", engine_garrison(m, p, r));
            break;
        }
        break;
    }
    case SC_PLAY:
        snprintf(lines[n++], LINE_LEN, "從自己的城拖曳到別的城＝出兵（半數或全軍，按 / 切換）；遠處的城會沿自己的城一段段接力。");
        snprintf(lines[n++], LINE_LEN, "右鍵城池：出兵、結盟、斥候。按 A 結盟、C 遣密使寫密函談判；盟友隨時可能倒戈。");
        snprintf(lines[n++], LINE_LEN, "迷霧：開戰後只看得到自己的城、兵和相鄰的城，其他靠情報卡與密函判斷。");
        break;
    case SC_TIP:
        map_tip(lines[n], LINE_LEN);
        if (lines[n][0])
            n++;
        rival_tip(lines[n], LINE_LEN);
        if (lines[n][0])
            n++;
        break;
    default: break;
    }
    return n;
}

/* ---------- drawing ---------- */

static Color with_alpha(Color c, float a)
{
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    c.a = (unsigned char)((float)c.a * a);
    return c;
}

static void ring(int r, Color c, float scale, float alpha)
{
    if (!cell_in_front(r))
        return;
    Vector2 p = cell_center(r);
    float rad = cell_proj_rad(r) * scale;
    float pulse = 0.5f + 0.5f * sinf((float)g.now * 4.0f);
    DrawCircleGradient(p, rad * 1.9f, with_alpha(c, 0.22f * alpha), with_alpha(c, 0));
    DrawRing(p, rad + FS(2) + pulse * FS(3), rad + FS(5) + pulse * FS(3), 0, 360, 48, with_alpha(c, 0.95f * alpha));
    /* a wave going out every 1.2 s */
    float w = fmodf((float)g.now, 1.2f) / 1.2f;
    DrawRing(p, rad * (1.0f + w * 0.9f), rad * (1.0f + w * 0.9f) + FS(2), 0, 360, 48, with_alpha(c, (1 - w) * 0.7f * alpha));
}

static void pill(Vector2 at, const char *s, Color bg, float alpha)
{
    float sz = FS(15);
    Vector2 m = text_size(s, sz);
    Rectangle r = {at.x - m.x / 2 - FS(9), at.y - m.y - FS(10), m.x + FS(18), m.y + FS(8)};
    DrawRectangleRounded(r, 0.5f, 6, with_alpha(bg, 0.92f * alpha));
    DrawRectangleRoundedLinesEx(r, 0.5f, 6, 1.0f, with_alpha((Color){244, 224, 184, 255}, 0.8f * alpha));
    text_center(s, r, sz, with_alpha((Color){252, 246, 232, 255}, alpha));
}

static Vector2 label_at(int r)
{
    Vector2 p = cell_center(r);
    p.y -= cell_proj_rad(r) * 1.35f + FS(6);
    return p;
}

static void dashed(Vector2 a, Vector2 b, float upto, float thick, Color c)
{
    Vector2 d = {b.x - a.x, b.y - a.y};
    float len = sqrtf(d.x * d.x + d.y * d.y);
    if (len < 1)
        return;
    d.x /= len;
    d.y /= len;
    float end = len * upto, dash = FS(10);
    for (float s = 0; s < end; s += dash * 2) {
        float s1 = fminf(end, s + dash);
        DrawLineEx((Vector2){a.x + d.x * s, a.y + d.y * s}, (Vector2){a.x + d.x * s1, a.y + d.y * s1}, thick, c);
    }
    if (upto >= 0.999f) {
        Vector2 n = {-d.y, d.x};
        float h = FS(13);
        Vector2 l = {b.x - d.x * h + n.x * h * 0.6f, b.y - d.y * h + n.y * h * 0.6f};
        Vector2 rr = {b.x - d.x * h - n.x * h * 0.6f, b.y - d.y * h - n.y * h * 0.6f};
        DrawTriangle(b, rr, l, c);
        DrawTriangle(b, l, rr, c);
    }
}

static void cursor_at(Vector2 p, bool down)
{
    Vector2 a = p, b = {p.x + FS(4), p.y + FS(17)}, c = {p.x + FS(12), p.y + FS(12)};
    DrawTriangle(a, b, c, (Color){252, 248, 240, 255});
    DrawTriangle(a, c, b, (Color){252, 248, 240, 255});
    DrawTriangleLines(a, b, c, (Color){30, 24, 20, 255});
    if (down)
        DrawRing(p, FS(9), FS(11), 0, 360, 24, Fade((Color){252, 248, 240, 255}, 0.8f));
}

/* the scene's marks on the board */
static void draw_marks(int s, int kind_r, float alpha)
{
    const Map *m = &g.s.map;
    Color me = player_color(g.s.me);
    switch (s) {
    case SC_GOAL:
        for (int k = 0; k < g.s.n; k++) {
            int r = m->hq[k];
            if (g.s.world.region[r].owner != k || !cell_in_front(r))
                continue;
            ring(r, player_color(k), 1.15f, alpha);
            pill(label_at(r), k == g.s.me ? "你" : pname(k), player_color(k), alpha);
        }
        break;
    case SC_HQ:
        ring(I.hq, me, 1.25f, alpha);
        if (cell_in_front(I.hq))
            pill(label_at(I.hq), "你的主城", me, alpha);
        break;
    case SC_SCORE: {
        /* +1 rising over every castle that has an owner; what the others would give, faintly */
        float ph = fmodf((float)g.now, 1.0f);
        for (int r = 0; r < m->n; r++) {
            if (!cell_in_front(r))
                continue;
            int owner = g.s.world.region[r].owner;
            int mult = engine_score_mult(m, &g.s.params, r);
            if (owner < 0 && mult <= 1)
                continue;
            char t[16];
            snprintf(t, sizeof t, "+%d", mult * (g.s.params.territory_centi / CENTI > 0 ? g.s.params.territory_centi / CENTI : 1));
            Vector2 p = label_at(r);
            p.y -= ph * FS(22);
            Color c = owner >= 0 ? (Color){246, 214, 120, 255} : (Color){214, 190, 150, 255};
            float a = (ph < 0.7f ? 1.0f : (1.0f - ph) / 0.3f) * (owner >= 0 ? 1.0f : 0.6f) * alpha;
            Vector2 sz = text_size(t, FS(22));
            text(t, p.x - sz.x / 2 + FS(1.5f), p.y - sz.y + FS(1.5f), FS(22), with_alpha((Color){20, 14, 10, 255}, a * 0.7f));
            text(t, p.x - sz.x / 2, p.y - sz.y, FS(22), with_alpha(c, a));
        }
        break;
    }
    case SC_KINDS:
        if (kind_r < 0)
            break;
        for (int r = 0; r < m->n; r++) {
            if (kind_of(r) != kind_of(kind_r))
                continue;
            ring(r, gui_castle_kind_color(r), r == kind_r ? 1.3f : 1.05f, r == kind_r ? alpha : alpha * 0.55f);
        }
        if (cell_in_front(kind_r))
            pill(label_at(kind_r), gui_castle_type(kind_r), gui_castle_kind_color(kind_r), alpha);
        break;
    case SC_PLAY: {
        if (I.demo_to < 0 || !cell_in_front(I.hq) || !cell_in_front(I.demo_to))
            break;
        Vector2 a = cell_center(I.hq), b = cell_center(I.demo_to);
        float cyc = fmodf((float)(g.now - I.scene_at), 2.2f);
        float u = cyc < 0.25f ? 0 : cyc < 1.55f ? (cyc - 0.25f) / 1.3f : 1;
        u = u * u * (3 - 2 * u);
        ring(I.hq, me, 1.1f, alpha * 0.8f);
        dashed(a, b, u, FS(4.5f), with_alpha(me, alpha));
        Vector2 cp = {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u};
        if (u >= 0.999f) {
            char lab[24];
            int n = g.s.world.region[I.hq].units[g.s.me];
            snprintf(lab, sizeof lab, "派 %d", g.send_pct >= 100 ? n : (n + 1) / 2);
            Vector2 mid = {(a.x + b.x) / 2, (a.y + b.y) / 2 + FS(14)};
            pill(mid, lab, (Color){30, 24, 20, 255}, alpha);
        }
        cursor_at(cp, cyc > 0.25f && cyc < 1.7f);
        break;
    }
    case SC_TIP:
        ring(I.hq, me, 1.15f, alpha * 0.8f);
        break;
    default: break;
    }
}

static void draw_card(int s, const char *title, char lines[MAX_LINES][LINE_LEN], int n, int kind_r, float alpha)
{
    Rectangle bm = g.map;
    float w = fminf(bm.width - FS(60), FS(660));
    float body = FS(17), pad = FS(20), title_sz = FS(26);
    float tw = w - pad * 2 - FS(16);
    float h = pad + title_sz + FS(14);
    for (int i = 0; i < n; i++)
        h += text_wrap(lines[i], 0, 0, body, tw, C_TEXT, false) + FS(7);
    h += pad + FS(6);
    float rise = (1.0f - fminf(1.0f, alpha * 1.4f)) * FS(16);
    Rectangle c = {bm.x + (bm.width - w) / 2, bm.y + bm.height - h - FS(26) + rise, w, h};
    Color fill = theme_is_gufeng() ? (Color){246, 238, 222, 244} : (Color){24, 19, 15, 236};
    DrawRectangleRounded((Rectangle){c.x + FS(4), c.y + FS(6), c.width, c.height}, 0.06f, 8, with_alpha(BLACK, 0.25f * alpha));
    DrawRectangleRounded(c, 0.06f, 8, with_alpha(fill, alpha));
    DrawRectangleRoundedLinesEx(c, 0.06f, 8, FS(1.4f), with_alpha(C_BRONZE, 0.9f * alpha));
    DrawRectangleRoundedLinesEx(rect_inset(c, FS(4)), 0.06f, 8, 1.0f, with_alpha(C_GOLD, 0.35f * alpha));

    float x = c.x + pad, y = c.y + pad;
    /* step dots: where we are in the tour */
    for (int i = 0; i < SC_TAIL; i++) {
        Vector2 d = {c.x + c.width - pad - (float)(SC_TAIL - 1 - i) * FS(14), y + FS(10)};
        DrawCircleV(d, i == s ? FS(4.5f) : FS(3), with_alpha(i <= s ? C_GOLD : C_FAINT, alpha));
    }
    if (kind_r >= 0) { /* the chip, as on the castle's name plaque */
        const char *ch = gui_castle_type_short(kind_r);
        Rectangle chip = {x, y + FS(1), FS(30), FS(30)};
        DrawRectangleRounded(chip, 0.25f, 6, with_alpha(gui_castle_kind_color(kind_r), alpha));
        text_center(ch ? ch : "", chip, FS(18), with_alpha((Color){252, 246, 232, 255}, alpha));
        x += FS(40);
    } else {
        draw_seal_stamp((Rectangle){x, y + FS(1), FS(30), FS(30)}, "縱", with_alpha(C_SEAL, alpha));
        x += FS(40);
    }
    font_face(FACE_SERIF);
    text(title, x, y, title_sz, with_alpha(theme_is_gufeng() ? C_TEXT : C_GOLD, alpha));
    font_face(FACE_THEME);
    y += title_sz + FS(14);
    for (int i = 0; i < n; i++) {
        DrawCircleV((Vector2){c.x + pad + FS(4), y + body * 0.62f}, FS(2.6f), with_alpha(C_BRONZE, alpha));
        y += text_wrap(lines[i], c.x + pad + FS(16), y, body, tw, with_alpha(C_TEXT, alpha), true) + FS(7);
    }
    /* how far into the tour */
    float prog = fminf(1.0f, elapsed() / body_sec());
    Rectangle bar = {c.x + FS(8), c.y + c.height - FS(8), (c.width - FS(16)) * prog, FS(3)};
    DrawRectangleRec(bar, with_alpha(C_GOLD, 0.7f * alpha));
}

static void draw_countdown(void)
{
    if (g.s.countdown_ms <= 0 || g.s.countdown_ms > TAIL_MS || g.s.world.tick != 0)
        return;
    int sec = (int)((g.s.countdown_ms + 999) / 1000);
    float frac = (float)(g.s.countdown_ms % 1000) / 1000.0f; /* 1 just after the change, 0 at the next */
    char cd[8];
    snprintf(cd, sizeof cd, "%d", sec);
    Rectangle bm = g.map;
    float size = FS(150); /* fixed size: no new font atlas per frame */
    Vector2 m = text_size(cd, size);
    Vector2 at = {bm.x + bm.width / 2 - m.x / 2, bm.y + bm.height * 0.42f - m.y / 2};
    DrawCircleGradient((Vector2){bm.x + bm.width / 2, bm.y + bm.height * 0.42f}, FS(170), Fade(BLACK, 0.55f),
                       Fade(BLACK, 0));
    DrawCircleGradient((Vector2){bm.x + bm.width / 2, bm.y + bm.height * 0.42f}, FS(150),
                       Fade(C_GOLD, 0.16f * frac), Fade(C_GOLD, 0));
    text(cd, at.x + FS(3), at.y + FS(4), size, Fade(BLACK, 0.45f * (0.3f + 0.7f * frac)));
    text(cd, at.x, at.y, size, Fade(theme_is_gufeng() ? C_SEAL : C_GOLD, 0.3f + 0.7f * frac));
    text_center("準備開戰", (Rectangle){bm.x, at.y + m.y + FS(4), bm.width, FS(30)}, FS(22),
                Fade(C_TEXT, 0.5f + 0.5f * frac));
}

static void draw_go(void)
{
    float t = (float)(g.now - I.go_at);
    if (I.go_at <= 0 || t > 1.2f)
        return;
    float a = t < 0.2f ? t / 0.2f : 1.0f - (t - 0.2f) / 1.0f;
    Rectangle bm = g.map;
    float size = FS(96);
    Vector2 m = text_size("開戰", size);
    Vector2 at = {bm.x + bm.width / 2 - m.x / 2, bm.y + bm.height * 0.42f - m.y / 2};
    font_face(FACE_SERIF);
    text("開戰", at.x + FS(3), at.y + FS(4), size, Fade(BLACK, 0.45f * a));
    text("開戰", at.x, at.y, size, Fade(theme_is_gufeng() ? C_SEAL : C_GOLD, a));
    font_face(FACE_THEME);
}

void intro_draw(void)
{
    Rectangle bm = g.map;
    BeginScissorMode((int)bm.x, (int)bm.y, (int)bm.width, (int)bm.height);
    if (I.on) {
        float t = elapsed();
        int s = scene_at(t);
        float since = (float)(g.now - I.scene_at);
        float alpha = fminf(1.0f, since / 0.45f);
        if (s < SC_TAIL) {
            float t0, t1;
            scene_bounds(s, body_sec(), &t0, &t1);
            if (s == SC_KINDS && I.nk > 0)
                kind_bounds(I.sub, body_sec(), &t0, &t1);
            alpha = fminf(alpha, (t1 - t) / 0.3f); /* fade out just before the next */
        }
        /* letterbox: this is a show, not the game yet */
        float lb = FS(34) * fminf(1.0f, (float)(t / 0.6f));
        DrawRectangleGradientV((int)bm.x, (int)bm.y, (int)bm.width, (int)lb, Fade(BLACK, 0.55f), Fade(BLACK, 0));
        DrawRectangleGradientV((int)bm.x, (int)(bm.y + bm.height - lb), (int)bm.width, (int)lb, Fade(BLACK, 0),
                               Fade(BLACK, 0.55f));
        char lines[MAX_LINES][LINE_LEN];
        const char *title = "";
        int kind_r = -1;
        int n = scene_lines(s, I.sub, lines, &title, &kind_r);
        if (s < SC_TAIL) {
            draw_marks(s, kind_r, alpha);
            draw_card(s, title, lines, n, kind_r, alpha);
        } else {
            ring(I.hq, player_color(g.s.me), 1.15f, 0.8f);
        }
        /* skip, and what is left */
        g.in_modal = true;
        Rectangle sk = {bm.x + bm.width - FS(176), bm.y + FS(14), FS(160), FS(34)};
        if (button_colored(sk, "略過介紹（Esc）", C_BRONZE, true))
            skip();
        g.in_modal = false;
        char left[48];
        snprintf(left, sizeof left, "開局介紹 · %lld 秒後開戰", (long long)((g.s.countdown_ms + 999) / 1000));
        text(left, bm.x + FS(18), bm.y + FS(20), FS(16), Fade(C_TEXT, 0.85f));
    } else if (g.s.countdown_ms > TAIL_MS && g.s.world.tick == 0 && g.s.phase == 4 && !g.s.replay) {
        /* skipped: the board is ours to look at, but the match has not started */
        char left[48];
        snprintf(left, sizeof left, "%lld 秒後開戰", (long long)((g.s.countdown_ms + 999) / 1000));
        Rectangle r = {bm.x + bm.width / 2 - FS(90), bm.y + FS(14), FS(180), FS(34)};
        DrawRectangleRounded(r, 0.5f, 6, Fade(C_INK, 0.85f));
        DrawRectangleRoundedLinesEx(r, 0.5f, 6, 1.0f, Fade(C_GOLD, 0.7f));
        text_center(left, r, FS(17), C_TEXT);
    }
    if (g.s.phase == 4 && !g.s.replay)
        draw_countdown();
    draw_go();
    EndScissorMode();
}

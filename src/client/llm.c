/* llm.c - the LLM player (P2): Claude decides, the same command queue carries it out.
 *
 * `zh-client --bot --llm` (or a server started with --llm-bots N) runs a thread that, every
 * LLM_PERIOD_MS, describes the match as this player sees it (fog included: make_view) and asks
 * Claude what to do. The answer comes back as plain lines (one action each) from a helper
 * command, by default tools/llm_call.sh, which talks to the Claude API with curl and jq:
 *
 *   move c3 d3 2      send 2 units from c3 to the neighbour d3 (0 = all)
 *   allow B / revoke B, call B / hangup, say TEXT (on our secret line), join d4, defect, fire d4
 *   note TEXT         its reasoning in a sentence, for the log
 *   error TEXT        the call failed: we fall back to the built-in bot until a call works
 *
 * ZH_LLM_CMD replaces the helper (the integration test uses a stand-in, so CI needs no key).
 * Nothing here touches the World or the lockstep: every action goes through the same ui_* calls
 * a human's keys do, so an LLM player can never desync the match. It only sees its own view.
 */
#include <sys/stat.h>

#include "client.h"
#include "mission.h"

#define LLM_PERIOD_MS 8000
#define LLM_HEARD 8

static const char *system_prompt =
    "你在玩「縱橫」：4–8 人即時外交策略遊戲（類似 Diplomacy），一局幾分鐘，時間到積分最高者贏。\n"
    "規則重點：\n"
    "- 地圖是方格，座標像 c3（字母是欄，數字是列）。人馬只能走到上下左右相鄰的格子，行軍要幾秒，目的地對別人保密。\n"
    "- 地：地盤（佔著就每秒得分；別人的人馬待滿幾秒就被佔走）。總：總部。物件「人」加人馬、「檔」給情報卡。\n"
    "- 同一格不同方的人馬會對峙；有人開火（fire）就交火，人多的一方勝並得戰功。\n"
    "- 聯手：對方用 allow 允許你，你 join 那一格就和他同一方（人數合計）。defect 倒戈：離開所有聯手。\n"
    "- 密線：一次只能和一人通話（call 打給他、hangup 掛斷），say 送一句話。別人看得到誰在跟誰講，看不到內容，除非被監聽。\n"
    "- 你有一個秘密任務，結束時完成會加分。最後階段（收網）得分加倍。\n"
    "- 迷霧：你只看得到自己人馬附近；地盤歸屬和積分全場公開。\n"
    "策略提示：搶地盤、別讓人馬閒著、跟落後的人聯手對付領先者、用密線談判（可以騙人）。\n"
    "回覆：依照 JSON 格式給出這一輪要做的動作；moves 的 from 必須是你有人馬的格子、to 必須和 from 相鄰；"
    "count 0 代表全部。沒事做就給空陣列。say 不超過 40 字，用中文。note 用一句話說你的盤算。\n";

static struct {
    char heard[LLM_HEARD][LINE_TEXT_MAX + 16]; /* recent line messages, both ways */
    int nheard;
    pthread_t th;
    bool started;
    char sys_path[64];
} L;

/* Caller holds G.mx. */
void llm_heard(int from, const char *text)
{
    if (!G.llm)
        return;
    if (L.nheard == LLM_HEARD) {
        memmove(L.heard[0], L.heard[1], sizeof L.heard[0] * (LLM_HEARD - 1));
        L.nheard--;
    }
    snprintf(L.heard[L.nheard++], sizeof L.heard[0], "%c%s：%s", 'A' + from, from == G.me ? "（你）" : "", text);
}

/* Is the LLM steering right now? Otherwise the built-in bot plays. Caller holds G.mx. */
bool llm_in_charge(void)
{
    return G.llm && G.llm_ok;
}

static int region_of(const char *s)
{
    if (s[0] < 'a' || s[0] >= 'a' + G.map.w)
        return -1;
    int row = atoi(s + 1);
    if (row < 1 || row > G.map.h)
        return -1;
    return (row - 1) * G.map.w + (s[0] - 'a');
}

static int player_of(const char *s)
{
    int k = s[0] >= 'a' && s[0] <= 'h' ? s[0] - 'a' : s[0] - 'A';
    return k >= 0 && k < G.n && k != G.me ? k : -1;
}

/* What this player sees, as text. Caller holds G.mx. */
static size_t describe(char *out, size_t cap)
{
    View v;
    make_view(&G.world, &G.map, G.me, &v);
    apply_watch(&v, G.cur_tick);
    const World *w = &G.world;
    size_t n = 0;
#define P(...) n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, __VA_ARGS__)
    int left = (G.params.match_ticks - w->tick) / TICKS_PER_SEC;
    P("你是 %c（%s），共 %d 位玩家。剩 %d 秒%s。\n", 'A' + G.me, G.setup.name[G.me], G.n, left < 0 ? 0 : left,
      w->tick >= G.params.match_ticks - G.params.endgame_ticks ? "（收網中，得分加倍）" : "");
    if (G.mission.kind != MISSION_NONE) {
        char mt[64];
        mission_text(&G.map, &G.mission, mt, sizeof mt);
        P("秘密任務：%s（完成加 %d 分）\n", mt, G.params.mission_centi / CENTI);
    }
    P("積分：");
    for (int k = 0; k < G.n; k++)
        P("%c %lld%s  ", 'A' + k, (long long)(w->score[k] / CENTI), w->offline[k] ? "（離線）" : "");
    P("\n地圖（每格：座標 種類/擁有者 人馬；? 是看不到）：\n");
    for (int row = 0; row < G.map.h; row++) {
        for (int col = 0; col < G.map.w; col++) {
            int r = row * G.map.w + col;
            const Region *g = &w->region[r];
            char kind[8] = ".";
            if (G.map.type[r] == REGION_HQ || G.map.type[r] == REGION_NEUTRAL)
                snprintf(kind, sizeof kind, "%s%c", G.map.type[r] == REGION_HQ ? "總" : "地",
                         g->owner >= 0 ? 'A' + g->owner : '-');
            P("%c%d %s", 'a' + col, row + 1, kind);
            if (g->object)
                P("%s", g->object == OBJ_RECRUIT ? "人" : "檔");
            if (!v.visible[r]) {
                P(" ?");
            } else {
                for (int k = 0; k < G.n; k++)
                    if (g->units[k])
                        P(" %c%d", 'A' + k, g->units[k]);
                if (g->standoff_since >= 0)
                    P(" 對峙");
            }
            P(col + 1 < G.map.w ? " | " : "\n");
        }
    }
    P("你在行軍中的人馬：");
    int nm = 0;
    for (int i = 0; i < MAX_MARCH; i++)
        if (w->march[i].used && w->march[i].player == G.me) {
            P("%c%d 出發 %d 人  ", 'a' + w->march[i].from % G.map.w, w->march[i].from / G.map.w + 1, w->march[i].count);
            nm++;
        }
    P(nm ? "\n" : "無\n");
    P("聯手：");
    int na = 0;
    for (int i = 0; i < MAX_P; i++) {
        const Alliance *a = &w->alliance[i];
        if (!a->used || (a->region != MARCHING && !v.visible[a->region]))
            continue;
        P("%c 帶頭", 'A' + a->leader);
        for (int j = 0; j < a->nmembers; j++)
            P("+%c", 'A' + a->members[j]);
        P("  ");
        na++;
    }
    P(na ? "\n" : "無\n");
    P("你允許加入的人：");
    int nal = 0;
    for (int k = 0; k < G.n; k++)
        if (w->allow[G.me] >> k & 1) {
            P("%c ", 'A' + k);
            nal++;
        }
    P(nal ? "\n" : "無\n");
    P("允許你加入的人：");
    nal = 0;
    for (int k = 0; k < G.n; k++)
        if (k != G.me && (w->allow[k] >> G.me & 1)) {
            P("%c ", 'A' + k);
            nal++;
        }
    P(nal ? "\n" : "無\n");
    P("密線：%s", w->line[G.me] >= 0 ? "通話中，對象 " : "無");
    if (w->line[G.me] >= 0)
        P("%c", 'A' + w->line[G.me]);
    P("\n正在通密線的人：");
    for (int k = 0; k < G.n; k++)
        if (w->line[k] > k)
            P("%c-%c ", 'A' + k, 'A' + w->line[k]);
    P("\n最近的密線對話：\n");
    for (int i = 0; i < L.nheard; i++)
        P("  %s\n", L.heard[i]);
    if (!L.nheard)
        P("  （無）\n");
#undef P
    return n < cap ? n : cap - 1;
}

/* One line of the answer. No lock held: the ui_* calls take G.mx themselves. */
static int act(char *line)
{
    char *arg = strchr(line, ' ');
    if (arg)
        *arg++ = '\0';
    else
        arg = line + strlen(line);
    if (strcmp(line, "move") == 0) {
        char a[8], b[8];
        int count = 0;
        if (sscanf(arg, "%7s %7s %d", a, b, &count) < 2)
            return 0;
        int from = region_of(a), to = region_of(b);
        if (from < 0 || to < 0 || !map_adjacent(&G.map, from, to))
            return 0;
        pthread_mutex_lock(&G.mx);
        int have = G.world.region[from].units[G.me];
        pthread_mutex_unlock(&G.mx);
        if (have <= 0)
            return 0;
        return ui_queue_move(from, count > 0 && count < have ? count : have, to);
    }
    if (strcmp(line, "allow") == 0 || strcmp(line, "revoke") == 0) {
        int k = player_of(arg);
        if (k < 0)
            return 0;
        pthread_mutex_lock(&G.mx);
        bool on = G.world.allow[G.me] >> k & 1;
        pthread_mutex_unlock(&G.mx);
        if (on == (line[0] == 'a'))
            return 0; /* already so */
        ui_toggle_allow(k);
        return 1;
    }
    if (strcmp(line, "call") == 0 || strcmp(line, "hangup") == 0) {
        pthread_mutex_lock(&G.mx);
        int peer = G.world.line[G.me];
        pthread_mutex_unlock(&G.mx);
        int k = line[0] == 'c' ? player_of(arg) : peer;
        if (k < 0 || (line[0] == 'c' && peer == k))
            return 0;
        ui_call(k); /* toggles: opens a line to k, or hangs up the one we are on */
        return 1;
    }
    if (strcmp(line, "say") == 0) {
        if (!*arg || !ui_send_line(arg))
            return 0;
        pthread_mutex_lock(&G.mx);
        llm_heard(G.me, arg);
        pthread_mutex_unlock(&G.mx);
        return 1;
    }
    if (strcmp(line, "join") == 0 || strcmp(line, "fire") == 0) {
        int r = region_of(arg);
        if (r < 0)
            return 0;
        if (line[0] == 'j')
            return ui_queue_join(r);
        ui_queue_fire(r);
        return 1;
    }
    if (strcmp(line, "defect") == 0) {
        ui_queue_defect();
        return 1;
    }
    return 0;
}

static void *llm_main(void *arg)
{
    (void)arg;
    const char *cmd = getenv("ZH_LLM_CMD");
    if (!cmd || !*cmd)
        cmd = "sh tools/llm_call.sh";
    static char prompt[16384], line[1024], run[512];
    char in_path[64];
    int calls = 0, fails = 0;
    for (;;) {
        pthread_mutex_lock(&G.mx);
        while (!G.quit && G.state != C_RUNNING && G.state != C_ENDED)
            pthread_cond_wait(&G.cv, &G.mx);
        if (G.quit || G.state == C_ENDED || G.tick_done) {
            pthread_mutex_unlock(&G.mx);
            break;
        }
        size_t n = describe(prompt, sizeof prompt);
        pthread_mutex_unlock(&G.mx);

        snprintf(in_path, sizeof in_path, "/tmp/zh-llm-%d-in.XXXXXX", (int)getpid());
        int fd = mkstemp(in_path);
        if (fd < 0 || write(fd, prompt, n) != (ssize_t)n) {
            if (fd >= 0)
                close(fd);
            break;
        }
        close(fd);
        snprintf(run, sizeof run, "%s %s < %s 2>&1", cmd, L.sys_path, in_path);
        int64_t t0 = now_ms();
        FILE *f = popen(run, "r");
        int acted = 0;
        bool failed = !f;
        char why[200] = "";
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (strncmp(line, "error", 5) == 0) {
                failed = true;
                snprintf(why, sizeof why, "%.180s", line);
            } else if (strncmp(line, "note ", 5) == 0) {
                char shown[UI_LOG_LEN];
                snprintf(shown, sizeof shown, "[LLM] %.240s", line + 5);
                log_line(TONE_NET, shown);
            } else {
                acted += act(line);
            }
        }
        int rc = f ? pclose(f) : -1;
        unlink(in_path);
        failed |= rc != 0;
        calls++;
        fails += failed;
        pthread_mutex_lock(&G.mx);
        G.llm_ok = !failed; /* a failed call hands the game back to the built-in bot until one works */
        G.llm_calls = calls;
        G.llm_fails = fails;
        G.llm_actions += acted;
        pthread_mutex_unlock(&G.mx);
        if (!G.ui)
            say("llm decision %d: %d action(s) in %lld ms%s%s", calls, acted, (long long)(now_ms() - t0),
                failed ? ", FAILED " : "", why);
        int64_t wait = LLM_PERIOD_MS - (now_ms() - t0);
        pthread_mutex_lock(&G.mx);
        if (wait > 0 && !G.quit) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)(wait / 1000);
            ts.tv_nsec += (long)(wait % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            while (!G.quit && G.state != C_ENDED && pthread_cond_timedwait(&G.cv, &G.mx, &ts) == 0)
                ; /* woken by every net-loop pass: keep waiting until the period is over */
        }
        pthread_mutex_unlock(&G.mx);
    }
    unlink(L.sys_path);
    return NULL;
}

/* Start the LLM thread (after the setup: it waits for the match itself). */
void llm_start(void)
{
    if (!G.llm || L.started)
        return;
    snprintf(L.sys_path, sizeof L.sys_path, "/tmp/zh-llm-%d-sys.XXXXXX", (int)getpid());
    int fd = mkstemp(L.sys_path);
    if (fd < 0)
        return;
    size_t len = strlen(system_prompt);
    bool ok = write(fd, system_prompt, len) == (ssize_t)len;
    close(fd);
    if (!ok)
        return;
    G.llm_ok = true; /* until a call fails */
    L.started = pthread_create(&L.th, NULL, llm_main, NULL) == 0;
    if (L.started)
        pthread_detach(L.th); /* it may sit in a slow API call when we quit; never wait for it */
}


#include "params.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void common_net(Params *p)
{
    p->cmd_delay = 2;
    p->stall_report_ms = 1500;
    p->disconnect_ms = 3000;
    p->reconcile_ticks = 20;
    p->countdown_ms = 3000;
}

void params_standard(Params *p, int players)
{
    memset(p, 0, sizeof *p);
    p->players = players;
    p->start_units = 6;
    p->neutral_units = 4;
    p->match_ticks = SEC(15 * 60);
    p->endgame_ticks = SEC(3 * 60);
    p->endgame_mult = 2;
    p->territory_centi = 1 * CENTI;
    p->spawn_interval = SEC(6);
    p->city_cap = 20;
    p->march_ticks = SEC(9);
    p->merit_coeff = 30;
    p->defect_expose_ticks = SEC(20);
    p->hq_protect_ticks = SEC(60);
    p->hq_defense_pct = 150;
    p->last_castle_mult = 2;
    p->pass_defense_pct = 150;
    p->city_garrison = 8;
    p->city_score_mult = 3;
    p->city_spawn_mult = 2;
    p->barracks_cap = 40;
    p->fort_defense_pct = 125;
    p->rich_score_mult = 2;
    p->rich_garrison = 6;
    p->ask_ticks = SEC(30);
    p->idle_ticks = SEC(30);
    p->hand_max = 2;
    p->watch_ticks = SEC(20);
    p->tap_ticks = SEC(60);
    p->noise_pct = 50;
    common_net(p);
}

void params_short(Params *p, int players)
{
    memset(p, 0, sizeof *p);
    p->players = players;
    p->start_units = 6;
    p->neutral_units = 4;
    p->match_ticks = SEC(5 * 60);
    p->endgame_ticks = SEC(90);
    p->endgame_mult = 2;
    p->territory_centi = 1 * CENTI;
    p->spawn_interval = SEC(6);
    p->city_cap = 20;
    p->march_ticks = SEC(9);
    p->merit_coeff = 30;
    p->defect_expose_ticks = SEC(15);
    p->hq_protect_ticks = SEC(60);
    p->hq_defense_pct = 150;
    p->last_castle_mult = 2;
    p->pass_defense_pct = 150;
    p->city_garrison = 8;
    p->city_score_mult = 3;
    p->city_spawn_mult = 2;
    p->barracks_cap = 40;
    p->fort_defense_pct = 125;
    p->rich_score_mult = 2;
    p->rich_garrison = 6;
    p->ask_ticks = SEC(30);
    p->idle_ticks = SEC(30);
    p->hand_max = 2;
    p->watch_ticks = SEC(15);
    p->tap_ticks = SEC(30);
    p->noise_pct = 50;
    common_net(p);
}

/* ---------- parameter files ---------- */

#define F(member, label, kind, min, max, step, restart) \
    {#member, label, offsetof(Params, member), kind, min, max, step, restart}

const ParamField params_fields[] = {
    F(march_ticks, "行軍時間", PF_TICKS, 1, SEC(120), 1, false),
    F(spawn_interval, "城池產兵間隔", PF_TICKS, 1, SEC(300), 2, false),
    F(city_cap, "單城駐軍上限", PF_COUNT, 1, 100, 1, false),
    F(start_units, "開局兵數", PF_COUNT, 1, 50, 1, true),
    F(neutral_units, "中立守軍數", PF_COUNT, 0, 50, 1, true),
    F(merit_coeff, "戰功係數", PF_COUNT, 0, 500, 5, false),
    F(defect_expose_ticks, "倒戈曝光時長", PF_TICKS, 0, SEC(120), SEC(1), false),
    F(hq_protect_ticks, "主城開局保護", PF_TICKS, 0, SEC(600), SEC(5), false),
    F(hq_defense_pct, "主城防禦加成", PF_PCT, 100, 300, 10, false),
    F(last_castle_mult, "單城產兵倍率", PF_COUNT, 1, 4, 1, false),
    F(pass_defense_pct, "關隘防禦加成", PF_PCT, 100, 300, 10, false),
    F(city_garrison, "重鎮守軍數", PF_COUNT, 0, 50, 1, true),
    F(city_score_mult, "重鎮得分倍率", PF_COUNT, 1, 10, 1, false),
    F(city_spawn_mult, "重鎮產兵倍率", PF_COUNT, 1, 4, 1, false),
    F(barracks_cap, "兵營駐軍上限", PF_COUNT, 1, 100, 1, false),
    F(fort_defense_pct, "要塞防禦加成", PF_PCT, 100, 300, 5, false),
    F(rich_score_mult, "富庶得分倍率", PF_COUNT, 1, 10, 1, false),
    F(rich_garrison, "富庶守軍數", PF_COUNT, 0, 50, 1, true),
    F(territory_centi, "城池每秒得分", PF_CENTI, 0, 100 * CENTI, 25, false),
    F(match_ticks, "對局長度", PF_TICKS, SEC(10), SEC(3600), SEC(30), false),
    F(endgame_ticks, "收網時長", PF_TICKS, 0, SEC(3600), SEC(10), false),
    F(endgame_mult, "收網得分倍率", PF_COUNT, 1, 10, 1, false),
    F(ask_ticks, "求盟時限", PF_TICKS, 1, SEC(600), SEC(5), false),
    F(idle_ticks, "密線閒置掛斷", PF_TICKS, 1, SEC(600), SEC(5), false),
    F(hand_max, "情報卡手牌上限", PF_COUNT, 0, 8, 1, false),
    F(watch_ticks, "監視時長", PF_TICKS, 1, SEC(600), SEC(5), false),
    F(tap_ticks, "監聽時長", PF_TICKS, 1, SEC(600), SEC(5), false),
    F(noise_pct, "監聽雜音機率", PF_PCT, 0, 100, 5, false),
};
const int params_nfields = (int)(sizeof params_fields / sizeof params_fields[0]);

int params_get(const Params *p, const ParamField *f) { return *(const int *)((const char *)p + f->off); }

void params_set(Params *p, const ParamField *f, int v)
{
    if (v < f->min)
        v = f->min;
    if (v > f->max)
        v = f->max;
    *(int *)((char *)p + f->off) = v;
}

void params_value_text(const Params *p, const ParamField *f, char *out, size_t len)
{
    int v = params_get(p, f);
    switch (f->kind) {
    case PF_TICKS: /* seconds: TICK_MS = 250, so at most two decimals */
        if (v % TICKS_PER_SEC == 0)
            snprintf(out, len, "%d", v / TICKS_PER_SEC);
        else
            snprintf(out, len, "%d.%02d", v / TICKS_PER_SEC, v % TICKS_PER_SEC * TICK_MS / 10);
        break;
    case PF_CENTI: snprintf(out, len, "%d.%02d", v / CENTI, v % CENTI); break;
    default: snprintf(out, len, "%d", v); break;
    }
}

int params_format(const Params *p, char *buf, size_t len)
{
    size_t n = 0;
    int w = snprintf(buf, len, "# 縱橫 parameters: times in seconds, scores in points\n");
    n = w > 0 ? (size_t)w : 0;
    for (int i = 0; i < params_nfields && n < len; i++) {
        char v[32];
        params_value_text(p, &params_fields[i], v, sizeof v);
        w = snprintf(buf + n, len - n, "%-16s = %-8s # %s\n", params_fields[i].key, v, params_fields[i].label);
        if (w < 0)
            break;
        n += (size_t)w;
    }
    return (int)(n < len ? n : len - 1);
}

/* "12", "1.5", "0.25": value x 10^decimals as an integer; -1 on malformed text or too many digits. */
static int parse_fixed(const char *s, int decimals, long *out)
{
    long whole = 0, frac = 0;
    int nd = 0;
    const char *q = s;
    if (!isdigit((unsigned char)*q))
        return -1;
    while (isdigit((unsigned char)*q)) {
        whole = whole * 10 + (*q++ - '0');
        if (whole > 100000000L)
            return -1;
    }
    if (*q == '.') {
        q++;
        while (isdigit((unsigned char)*q)) {
            if (nd >= decimals)
                return -1;
            frac = frac * 10 + (*q++ - '0');
            nd++;
        }
    }
    if (*q)
        return -1;
    for (; nd < decimals; nd++)
        frac *= 10;
    long scale = 1;
    for (int i = 0; i < decimals; i++)
        scale *= 10;
    *out = whole * scale + frac;
    return 0;
}

int params_parse(Params *p, const char *text, char *err, size_t errlen)
{
    Params tmp = *p;
    int lineno = 0;
    const char *s = text;
    while (*s) {
        char line[256];
        size_t n = strcspn(s, "\n");
        lineno++;
        if (n >= sizeof line) {
            snprintf(err, errlen, "第 %d 行太長", lineno);
            return -1;
        }
        memcpy(line, s, n);
        line[n] = '\0';
        s += n + (s[n] == '\n');
        char *hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        char key[64], val[64], extra[8];
        int got = sscanf(line, " %63[A-Za-z_0-9] = %63s %7s", key, val, extra);
        if (got <= 0) {
            char *t = line;
            while (isspace((unsigned char)*t))
                t++;
            if (!*t)
                continue; /* blank or comment */
        }
        if (got != 2) {
            snprintf(err, errlen, "第 %d 行格式應為 key = value", lineno);
            return -1;
        }
        const ParamField *f = NULL;
        for (int i = 0; i < params_nfields && !f; i++)
            if (!strcmp(params_fields[i].key, key))
                f = &params_fields[i];
        if (!f) {
            snprintf(err, errlen, "第 %d 行：不認得的參數 %s", lineno, key);
            return -1;
        }
        long v;
        if (f->kind == PF_TICKS) { /* seconds with up to 2 decimals, a whole number of ticks */
            long centis;
            if (parse_fixed(val, 2, &centis) < 0 || centis * 10 % TICK_MS) {
                snprintf(err, errlen, "第 %d 行：%s 要是 %.2f 秒的倍數", lineno, key, TICK_MS / 1000.0);
                return -1;
            }
            v = centis * 10 / TICK_MS;
        } else if (parse_fixed(val, f->kind == PF_CENTI ? 2 : 0, &v) < 0) {
            snprintf(err, errlen, "第 %d 行：%s 的值 %s 不是數字", lineno, key, val);
            return -1;
        }
        if (v < f->min || v > f->max) {
            snprintf(err, errlen, "第 %d 行：%s 超出範圍", lineno, key);
            return -1;
        }
        params_set(&tmp, f, (int)v);
    }
    *p = tmp;
    return 0;
}

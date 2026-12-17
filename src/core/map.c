#include "map.h"

const RoomMap room_maps[ROOM_MAPS] = {
    {"問鼎", NULL, MAX_P},
    {"合縱", "maps/qixiong7.txt", 7},
    {"棋枰", NULL, MAX_P},
    {"赤壁", "maps/sanguo7.txt", 7},
    {"會盟", "maps/chunqiu8.txt", 8},
    {"鴻門", "maps/chuhan8.txt", 8},
};

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char *err, size_t errlen, const char *msg, int line)
{
    if (err && errlen)
        snprintf(err, errlen, "map line %d: %s", line, msg);
    return -1;
}

static const char *const trait_names[TRAITS] = {"", "兵營", "要塞", "富庶"};
static const char *const trait_words[TRAITS] = {"", "barracks", "fort", "rich"};

const char *map_trait_name(int trait) { return trait > 0 && trait < TRAITS ? trait_names[trait] : ""; }

int map_parse_grid(Map *m, const char *text, int players, char *err, size_t errlen)
{
    memset(m, 0, sizeof *m);
    memset(m->hq_of, -1, sizeof m->hq_of);
    m->players = players;
    if (players < 1 || players > MAX_P)
        return fail(err, errlen, "player count out of range", 0);

    int line = 0, row = 0, seen_hq[MAX_P] = {0};
    int edges[MAX_R * MAX_ADJ][3], nedges = 0; /* a, b, source line: applied after the grid/nodes */
    bool seen_node[MAX_R] = {false};
    int max_node_id = -1, neutral_seq = 0;
    int8_t count_bonus[MAX_R] = {0}; /* "bonus <id> <n> <players>" lines for this many players */
    bool have_count_bonus = false;
    int traits[MAX_R][3], ntraits = 0; /* id, enum CastleTrait, source line: checked once the nodes are known */
    bool capital[MAX_R] = {false};     /* a digit node, even one left neutral for a smaller match */
    const char *p = text;
    while (*p) {
        line++;
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t'))
            len--;
        int col = 0;
        bool is_sea = len >= 4 && strncmp(p, "sea ", 4) == 0;
        if ((len >= 6 && strncmp(p, "river ", 6) == 0) || (len >= 6 && strncmp(p, "range ", 6) == 0) || is_sea) {
            if (m->ntlines >= MAX_TLINES)
                return fail(err, errlen, "too many river/range/sea lines", line);
            int k = m->ntlines;
            m->tline_kind[k] = is_sea ? TLINE_SEA : p[1] == 'i' ? TLINE_RIVER : TLINE_RANGE;
            const char *q = p + (is_sea ? 4 : 6), *end = p + len;
            int n = 0, vals[2 * MAX_TLINE_PTS], nv = 0;
            while (q < end && nv < 2 * MAX_TLINE_PTS) {
                while (q < end && (*q == ' ' || *q == '\t'))
                    q++;
                if (q >= end)
                    break;
                char *after;
                long v = strtol(q, &after, 10);
                /* a sea may run past the map's square (to the table's edge) */
                if (after == q || v < (is_sea ? -500 : 0) || v > (is_sea ? 1500 : 1000))
                    return fail(err, errlen, "river/range points must be numbers 0..1000 (sea -500..1500)", line);
                vals[nv++] = (int)v;
                q = after;
            }
            n = nv / 2;
            if (n < 2 || nv % 2)
                return fail(err, errlen, "river/range needs at least two x y points", line);
            for (int i = 0; i < n; i++) {
                m->tline_x[k][i] = (float)vals[2 * i] / 1000.0f;
                m->tline_y[k][i] = (float)vals[2 * i + 1] / 1000.0f;
            }
            m->tline_n[k] = (uint8_t)n;
            m->ntlines++;
        } else if (len >= 6 && strncmp(p, "bonus ", 6) == 0) {
            char tmp[64], tail;
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            int id, v, for_n = 0;
            int got = sscanf(tmp, "bonus %d %d %d %c", &id, &v, &for_n, &tail);
            if ((got != 2 && got != 3) || id < 0 || id >= MAX_R || v < -5 || v > 20 || (got == 3 && (for_n < 2 || for_n > MAX_P)))
                return fail(err, errlen, "bonus needs a node id, -5..20 and maybe a player count 2..8", line);
            if (got == 2)
                m->bonus[id] = (int8_t)v;
            else if (for_n == players) {
                count_bonus[id] = (int8_t)v;
                have_count_bonus = true;
            }
        } else if (len >= 6 && strncmp(p, "trait ", 6) == 0) {
            char tmp[64], word[24], tail;
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            int id, t = TRAIT_NONE;
            if (sscanf(tmp, "trait %d %23s %c", &id, word, &tail) == 2 && id >= 0 && id < MAX_R && ntraits < MAX_R)
                for (int k = 1; k < TRAITS; k++)
                    if (strcmp(word, map_trait_name(k)) == 0 || strcmp(word, trait_words[k]) == 0)
                        t = k;
            if (t == TRAIT_NONE)
                return fail(err, errlen, "trait needs a node id and 兵營, 要塞 or 富庶 (barracks, fort, rich)", line);
            traits[ntraits][0] = id;
            traits[ntraits][1] = t;
            traits[ntraits][2] = line;
            ntraits++;
        } else if (len >= 6 && strncmp(p, "label ", 6) == 0) {
            if (m->nlabels >= MAX_TLABELS)
                return fail(err, errlen, "too many label lines", line);
            char tmp[96];
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            int x, y, sz, used = 0;
            if (sscanf(tmp, "label %d %d %d %n", &x, &y, &sz, &used) != 3 || used == 0 || x < 0 || x > 1000 ||
                y < 0 || y > 1000 || sz < 1 || sz > 1000 || tmp[used] == '\0')
                return fail(err, errlen, "label needs x y size (0..1000) and text", line);
            int k = m->nlabels++;
            m->label_x[k] = (float)x / 1000.0f;
            m->label_y[k] = (float)y / 1000.0f;
            m->label_size[k] = (float)sz / 1000.0f;
            snprintf(m->label_text[k], TLABEL_LEN, "%s", tmp + used);
        } else if (len >= 7 && strncmp(p, "nation ", 7) == 0) {
            char tmp[64], name[64];
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            int id;
            if (sscanf(tmp, "nation %d %63s", &id, name) != 2 || id < 0 || id >= MAX_R || strlen(name) >= REGION_NAME_LEN)
                return fail(err, errlen, "nation needs a node id and a short name", line);
            memcpy(m->nation[id], name, strlen(name) + 1);
        } else if (len >= 6 && strncmp(p, "title ", 6) == 0) {
            size_t n = len - 6 < sizeof m->title - 1 ? len - 6 : sizeof m->title - 1;
            memcpy(m->title, p + 6, n);
            m->title[n] = '\0';
        } else if (len >= 5 && strncmp(p, "edge ", 5) == 0) {
            int a, b;
            char tail;
            char tmp[64];
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            if (sscanf(tmp, "edge %d %d %c", &a, &b, &tail) != 2)
                return fail(err, errlen, "edge needs two region ids", line);
            if (nedges >= MAX_R * MAX_ADJ)
                return fail(err, errlen, "too many edges", line);
            edges[nedges][0] = a;
            edges[nedges][1] = b;
            edges[nedges][2] = line;
            nedges++;
        } else if (len >= 5 && strncmp(p, "node ", 5) == 0) {
            if (row > 0)
                return fail(err, errlen, "cannot mix grid rows and node lines", line);
            m->graph = true;
            char tmp[128];
            size_t n = len < sizeof tmp - 1 ? len : sizeof tmp - 1;
            memcpy(tmp, p, n);
            tmp[n] = '\0';
            int id = -1, x = -1, y = -1;
            char sym = 0, lab[16] = {0};
            int got = sscanf(tmp, "node %d %c %d %d %15s", &id, &sym, &x, &y, lab);
            if (got < 4)
                return fail(err, errlen, "node needs id, symbol, x, y", line);
            if (id < 0 || id >= MAX_R)
                return fail(err, errlen, "node id out of range", line);
            if (seen_node[id])
                return fail(err, errlen, "duplicate node id", line);
            if (x < 0 || x > 1000 || y < 0 || y > 1000)
                return fail(err, errlen, "node coordinates must be 0..1000", line);
            seen_node[id] = true;
            if (id > max_node_id)
                max_node_id = id;
            uint8_t t;
            if (sym == 'T' || sym == 'C' || sym == 'P' || sym == 'G') {
                t = REGION_NEUTRAL;
                neutral_seq++;
                m->kind[id] = sym == 'P' ? KIND_PASS : sym == 'G' ? KIND_CITY : KIND_PLAIN;
            } else if (sym >= '1' && sym <= '8') {
                int k = sym - '1';
                capital[id] = true;
                if (k < players) {
                    if (seen_hq[k])
                        return fail(err, errlen, "duplicate HQ digit", line);
                    seen_hq[k] = 1;
                    t = REGION_HQ;
                    m->hq_of[id] = (int8_t)k;
                    m->hq[k] = (uint8_t)id;
                } else {
                    t = REGION_NEUTRAL;
                    neutral_seq++;
                }
            } else {
                return fail(err, errlen, "unknown node symbol", line);
            }
            m->type[id] = t;
            m->x[id] = (float)x / 1000.0f;
            m->y[id] = (float)y / 1000.0f;
            if (got == 5) {
                snprintf(m->label[id], sizeof m->label[id], "%s", lab);
            } else if (t == REGION_HQ) {
                snprintf(m->label[id], sizeof m->label[id], "%c", 'A' + m->hq_of[id]);
            } else {
                snprintf(m->label[id], sizeof m->label[id], "N%d", neutral_seq);
            }
        } else if (len > 0 && p[0] != '#') {
            if (m->graph)
                return fail(err, errlen, "cannot mix node lines and grid rows", line);
            for (size_t i = 0; i < len; i++) {
                char c = p[i];
                if (c == ' ' || c == '\t' || c == '\r')
                    continue;
                if (row == 0 && col >= MAX_R)
                    return fail(err, errlen, "row too wide", line);
                if (row > 0 && col >= m->w)
                    return fail(err, errlen, "row longer than the first row", line);
                int rid = row * m->w + col; /* m->w is still 0 while reading row 0 */
                if (rid >= MAX_R)
                    return fail(err, errlen, "too many regions", line);
                uint8_t t;
                if (c == '.')
                    t = REGION_GENERAL;
                else if (c == 'T' || c == 'C')
                    t = REGION_NEUTRAL;
                else if (c >= '1' && c <= '8') {
                    int k = c - '1';
                    if (k < players) {
                        if (seen_hq[k])
                            return fail(err, errlen, "duplicate HQ digit", line);
                        seen_hq[k] = 1;
                        t = REGION_HQ;
                        m->hq_of[rid] = (int8_t)k;
                        m->hq[k] = (uint8_t)rid;
                    } else {
                        t = REGION_GENERAL;
                    }
                } else
                    return fail(err, errlen, "unknown symbol", line);
                m->type[rid] = t;
                col++;
            }
            if (col > 0) {
                if (row == 0)
                    m->w = col;
                else if (col != m->w)
                    return fail(err, errlen, "row length differs from the first row", line);
                row++;
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }

    if (m->graph) {
        m->n = max_node_id + 1;
        if (m->n <= 0)
            return fail(err, errlen, "empty map", line);
        for (int r = 0; r < m->n; r++)
            if (!seen_node[r])
                return fail(err, errlen, "non-contiguous node ids", line);
    } else {
        m->h = row;
        m->n = m->w * m->h;
        if (m->n == 0)
            return fail(err, errlen, "empty map", line);
        for (int r = 0; r < m->n; r++) {
            int y = r / m->w, x = r % m->w;
            m->x[r] = ((float)x + 0.5f) / (float)m->w;
            m->y[r] = ((float)y + 0.5f) / (float)m->h;
            snprintf(m->label[r], sizeof m->label[r], "%c%u", 'a' + x, (unsigned)(y + 1) % 100u);
            int cand[4][2] = {{y - 1, x}, {y + 1, x}, {y, x - 1}, {y, x + 1}};
            for (int i = 0; i < 4; i++) {
                int cy = cand[i][0], cx = cand[i][1];
                if (cy >= 0 && cy < m->h && cx >= 0 && cx < m->w)
                    m->adj[r][m->nadj[r]++] = (uint8_t)(cy * m->w + cx);
            }
        }
    }
    for (int k = 0; k < players; k++)
        if (!seen_hq[k])
            return fail(err, errlen, "map has fewer HQs than players", line);
    for (int i = 0; i < nedges; i++)
        if (map_add_edge(m, edges[i][0], edges[i][1]) < 0)
            return fail(err, errlen, "bad edge (unknown id, self-loop or region full)", edges[i][2]);
    if (have_count_bonus) /* tuned for exactly this many players: replaces the plain bonus lines */
        memcpy(m->bonus, count_bonus, sizeof m->bonus);
    for (int i = 0; i < ntraits; i++) { /* R2.13: only an ordinary neutral castle has a specialty */
        int id = traits[i][0];
        if (id >= m->n || capital[id] || m->type[id] != REGION_NEUTRAL || m->kind[id] != KIND_PLAIN)
            return fail(err, errlen, "trait only goes on an ordinary castle (T), not an HQ, pass or great city",
                        traits[i][2]);
        m->trait[id] = (uint8_t)traits[i][1];
    }
    return 0;
}

int map_add_edge(Map *m, int a, int b)
{
    if (a < 0 || a >= m->n || b < 0 || b >= m->n || a == b)
        return -1;
    if (map_adjacent(m, a, b))
        return 0; /* already linked */
    if (m->nadj[a] >= MAX_ADJ || m->nadj[b] >= MAX_ADJ)
        return -1;
    m->adj[a][m->nadj[a]++] = (uint8_t)b;
    m->adj[b][m->nadj[b]++] = (uint8_t)a;
    return 0;
}

int map_load_grid(Map *m, const char *path, int players, char *err, size_t errlen)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        if (err && errlen)
            snprintf(err, errlen, "cannot open %s", path);
        return -1;
    }
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    int too_big = !feof(f);
    fclose(f);
    if (too_big) {
        if (err && errlen)
            snprintf(err, errlen, "%s is too large", path);
        return -1;
    }
    buf[n] = '\0';
    return map_parse_grid(m, buf, players, err, errlen);
}

int map_adjacent(const Map *m, int a, int b)
{
    if (a < 0 || a >= m->n)
        return 0;
    for (int i = 0; i < m->nadj[a]; i++)
        if (m->adj[a][i] == b)
            return 1;
    return 0;
}

void map_region_name(const Map *m, int r, char out[REGION_NAME_LEN])
{
    if (r >= 0 && r < m->n && m->label[r][0]) {
        snprintf(out, REGION_NAME_LEN, "%s", m->label[r]);
        return;
    }
    if (m->w > 0 && r >= 0 && r < m->n) {
        snprintf(out, REGION_NAME_LEN, "%c%u", 'a' + r % m->w, (unsigned)(r / m->w + 1) % 100u);
        return;
    }
    snprintf(out, REGION_NAME_LEN, "C%d", r);
}

const char *map_faction(const Map *m, int k)
{
    if (!m || k < 0 || k >= MAX_P || m->hq[k] >= m->n)
        return "";
    int r = m->hq[k];
    if (m->nation[r][0])
        return m->nation[r];
    return m->graph ? m->label[r] : "";
}

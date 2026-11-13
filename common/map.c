#include "map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char *err, size_t errlen, const char *msg, int line)
{
    if (err && errlen)
        snprintf(err, errlen, "map line %d: %s", line, msg);
    return -1;
}

int map_parse_grid(Map *m, const char *text, int players, char *err, size_t errlen)
{
    memset(m, 0, sizeof *m);
    memset(m->hq_of, -1, sizeof m->hq_of);
    m->players = players;
    if (players < 1 || players > MAX_P)
        return fail(err, errlen, "player count out of range", 0);

    int line = 0, row = 0, seen_hq[MAX_P] = {0};
    int edges[MAX_R * MAX_ADJ][3], nedges = 0; /* a, b, source line: applied after the grid */
    const char *p = text;
    while (*p) {
        line++;
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        int col = 0;
        if (len >= 5 && strncmp(p, "edge ", 5) == 0) {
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
        } else if (len > 0 && p[0] != '#') {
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
    m->h = row;
    m->n = m->w * m->h;
    if (m->n == 0)
        return fail(err, errlen, "empty map", line);
    for (int k = 0; k < players; k++)
        if (!seen_hq[k])
            return fail(err, errlen, "map has fewer HQs than players", line);

    for (int r = 0; r < m->n; r++) {
        int y = r / m->w, x = r % m->w;
        int cand[4][2] = {{y - 1, x}, {y + 1, x}, {y, x - 1}, {y, x + 1}};
        for (int i = 0; i < 4; i++) {
            int cy = cand[i][0], cx = cand[i][1];
            if (cy >= 0 && cy < m->h && cx >= 0 && cx < m->w)
                m->adj[r][m->nadj[r]++] = (uint8_t)(cy * m->w + cx);
        }
    }
    for (int i = 0; i < nedges; i++)
        if (map_add_edge(m, edges[i][0], edges[i][1]) < 0)
            return fail(err, errlen, "bad edge (unknown id, self-loop or region full)", edges[i][2]);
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

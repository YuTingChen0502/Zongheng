/* map.h - regions and adjacency (glossary: 區域; rules R2, R3.2)
 *
 * Maps are text grids; adjacency is up/down/left/right. Region ids are
 * row-major: id = row * w + col. Extra links (bridges, non-grid maps from a
 * future editor) are lines of the form "edge <id> <id>", up to MAX_ADJ per region. */
#ifndef ZH_MAP_H
#define ZH_MAP_H

#include <stddef.h>
#include <stdint.h>

#define MAX_P 8
#define MAX_R 64
#define MAX_ADJ 8 /* neighbours per region: 4 from the grid + room for extra edges */

enum RegionType {
    REGION_GENERAL = 0, /* 一般區域: objects spawn here */
    REGION_NEUTRAL = 1, /* 中立地盤 */
    REGION_HQ = 2,      /* 總部 */
};

typedef struct {
    int w, h, n;
    int players;
    uint8_t type[MAX_R];
    int8_t hq_of[MAX_R];  /* original owner of an HQ, else -1 */
    uint8_t hq[MAX_P];    /* region id of each player's HQ */
    uint8_t adj[MAX_R][MAX_ADJ];
    uint8_t nadj[MAX_R];
} Map;

/* Parse a grid from text. Returns 0, or -1 with a message in err. */
int map_parse_grid(Map *m, const char *text, int players, char *err, size_t errlen);
int map_load_grid(Map *m, const char *path, int players, char *err, size_t errlen);
int map_adjacent(const Map *m, int a, int b);
/* Link a and b both ways. Returns 0, or -1 if an id is out of range, a == b, or a region is full. */
int map_add_edge(Map *m, int a, int b);

#endif

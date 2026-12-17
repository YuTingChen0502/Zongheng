/* map.h - regions and adjacency (glossary: 區域; rules R2, R3.2)
 *
 * Maps are text grids; adjacency is up/down/left/right. Region ids are
 * row-major: id = row * w + col. Extra links (bridges, non-grid maps from a
 * future editor) are lines of the form "edge <id> <id>", up to MAX_ADJ per region.
 * Graph maps use "node <id> <sym> <x> <y> [label]": sym 1-8 = HQ, T/C = neutral castle,
 * P = neutral pass (關隘), G = neutral great city (重鎮).
 * Scenery for the graphical interface: "river x y x y ..." and "range x y x y ..." (0..1000, up to
 * MAX_TLINE_PTS points) draw a river or a mountain range, "sea x y x y ..." fills a polygon with sea;
 * "label x y size text" writes a large place name on the ground (size in the same 0..1000 units);
 * "title <name>" names the map. "bonus <id> <n>" (-5..20) balances an asymmetric map: n more starting units
 * if that node is a player's HQ, else n more neutral garrison (never below 1 / 0). "bonus <id> <n> <players>"
 * applies only to a match of that many players; if any such line matches, the plain bonus lines are ignored.
 * "trait <id> 兵營|要塞|富庶" (or barracks|fort|rich) gives an ordinary neutral castle a specialty (R2.13).
 * "nation <id> <name>" names the 勢力 (faction) whose capital node <id> is; without it the capital's label is used. */
#ifndef ZH_MAP_H
#define ZH_MAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_P 8
#define MAX_R 64
#define MAX_ADJ 8 /* neighbours per region: 4 from the grid + room for extra edges */
#define MAX_TLINES 12   /* scenery polylines per map (rivers, mountain ranges) */
#define MAX_TLINE_PTS 24
#define MAX_TLABELS 16  /* ground place names per map */
#define REGION_NAME_LEN 16 /* bytes for a castle name and its terminator: 4 CJK characters plus slack */
#define TLABEL_LEN 16

/* The maps a room can be set to (建立房間 / 大廳). ids are saved in gui.ini and sent in MSG_LOBBY, so keep them.
 * file NULL: maps/short<n> or std<n> for the room's size; ROOM_MAP_CLASSIC: maps/classic/ when it has that size. */
#define ROOM_MAPS 6
#define ROOM_MAP_CLASSIC 2
typedef struct {
    const char *name; /* the menu name */
    const char *file; /* relative to the repository */
    int max;          /* most players: one per capital */
} RoomMap;
extern const RoomMap room_maps[ROOM_MAPS];

/* Scenery drawn by the graphical interface only; the rules never look at it. */
enum TerrainLine { TLINE_RIVER = 0, TLINE_RANGE = 1, TLINE_SEA = 2 };

enum RegionType {
    REGION_GENERAL = 0, /* legacy grid general region */
    REGION_NEUTRAL = 1, /* 中立城池 */
    REGION_HQ = 2,      /* 玩家主城 */
};

/* Castle terrain (R2.11, R2.12): what a castle is worth and how hard it is to take. */
enum CastleKind {
    KIND_PLAIN = 0, /* ordinary castle */
    KIND_PASS = 1,  /* 關隘: the holder (owner side or neutral garrison) fights at pass_defense_pct% */
    KIND_CITY = 2,  /* 重鎮: bigger garrison, more points and faster spawn */
};

/* Castle specialty (R2.13), only on an ordinary neutral castle (KIND_PLAIN, not an HQ). */
enum CastleTrait {
    TRAIT_NONE = 0,
    TRAIT_BARRACKS = 1, /* 兵營: auto-spawn goes on up to barracks_cap units instead of city_cap */
    TRAIT_FORT = 2,     /* 要塞: the holder (owner side or neutral garrison) fights at fort_defense_pct% */
    TRAIT_RICH = 3,     /* 富庶: rich_score_mult points per second, rich_garrison neutral garrison */
};
#define TRAITS 4
/* "兵營", "要塞", "富庶", or "" for TRAIT_NONE / out of range */
const char *map_trait_name(int trait);

typedef struct {
    int w, h, n;
    int players;
    bool graph;             /* true for node+edge castle graph maps */
    uint8_t type[MAX_R];
    uint8_t kind[MAX_R];    /* enum CastleKind */
    uint8_t trait[MAX_R];   /* enum CastleTrait */
    int8_t hq_of[MAX_R];    /* original owner of an HQ, else -1 */
    uint8_t hq[MAX_P];      /* region id of each player's HQ */
    float x[MAX_R], y[MAX_R]; /* normalized 0..1 coordinates */
    char label[MAX_R][REGION_NAME_LEN]; /* display name: up to 4 CJK characters (虎牢關) */
    uint8_t adj[MAX_R][MAX_ADJ];
    uint8_t nadj[MAX_R];
    char title[24];               /* "title <name>": the map's display name, e.g. 戰國七雄 */
    char nation[MAX_R][REGION_NAME_LEN]; /* "nation <id> <name>": the 勢力 whose capital that node is (秦, 益州...) */
    uint8_t ntlines;
    uint8_t tline_kind[MAX_TLINES];  /* enum TerrainLine */
    uint8_t tline_n[MAX_TLINES];
    float tline_x[MAX_TLINES][MAX_TLINE_PTS], tline_y[MAX_TLINES][MAX_TLINE_PTS]; /* 0..1 like x, y */
    int8_t bonus[MAX_R];          /* "bonus" lines: start units (HQ) or garrison (neutral) added */
    uint8_t nlabels;
    float label_x[MAX_TLABELS], label_y[MAX_TLABELS], label_size[MAX_TLABELS]; /* 0..1 */
    char label_text[MAX_TLABELS][TLABEL_LEN];
} Map;

/* Parse a grid or node+edge graph from text. Returns 0, or -1 with a message in err. */
int map_parse_grid(Map *m, const char *text, int players, char *err, size_t errlen);
int map_load_grid(Map *m, const char *path, int players, char *err, size_t errlen);
int map_adjacent(const Map *m, int a, int b);
/* Link a and b both ways. Returns 0, or -1 if an id is out of range, a == b, or a region is full. */
int map_add_edge(Map *m, int a, int b);
/* The 勢力 player k plays: the nation of their capital, else its label ("" on grid maps). */
const char *map_faction(const Map *m, int k);
void map_region_name(const Map *m, int r, char out[REGION_NAME_LEN]);

#endif

/* gui.h - internals of the raylib interface (the files in client/gui/)
 *
 * Like ui_curses.c, the window reads only UiSnapshot (through the fog view) and changes
 * the game only through ui_* calls (ui.h). Everything here is drawn immediate-mode:
 * each frame takes a new snapshot, lays out the screen for the current window size,
 * draws it and handles the input that hits it.
 *
 *   gui_main.c     window, screens (login / waiting / match / results), frame loop
 *   gui_draw.c     theme colours, widgets (buttons, panels), layout helpers
 *   gui_font.c     CJK font from the system (or --font), atlases baked per pixel size
 *   gui_map.c      the board: regions, fog, units, timers, marches, hover card
 *   gui_panel.c    header, side panel, log, status bars, replay transport
 *   gui_input.c    mouse and keyboard: selection, sending, menus, pickers, compose box
 *   gui_fx.c       effects from the event ring: particles, rings, floating text, toasts
 *   gui_sfx.c      sound effects synthesized at start-up (no audio files)
 *   gui_results.c  end of match: podium, table, score chart, replay buttons
 *   gui_menu.c     main menu, 開始遊戲 (host / join), settings screen
 *   gui_settings.c settings file and page (display, sound, player, keys)
 *   gui_host.c     建立房間: runs zh-server for the host
 */
#ifndef ZH_GUI_H
#define ZH_GUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "raylib.h"
#include "ui.h"

/* ---------- shared state ---------- */

enum { MODE_MAP = 0, MODE_ALLOW, MODE_CALL, MODE_COMPOSE, MODE_TAP1, MODE_TAP2, MODE_JOIN };
enum { MODAL_NONE = 0, MODAL_MENU, MODAL_PICK, MODAL_QUIT, MODAL_PAUSE };
enum { THEME_CLASSIC = 0, THEME_GUFENG = 1 };

typedef struct {
    UiSnapshot s;            /* this frame's snapshot (~100 KB: global, never on the stack) */
    View v;                  /* what we may see of s.world (make_view + watches, or no fog) */
    float sc;                /* UI scale: 1.0 at 1280x800 */
    double now;              /* GetTime() */
    float dt;
    int64_t frame;

    /* layout, recomputed every frame */
    Rectangle header, map, side, log, bar, transport;
    float cell;              /* size of one region on screen */
    Vector2 shake;           /* screen shake offset for the board */

    /* smooth time between ticks */
    int32_t last_tick;
    double tick_at;          /* when last_tick arrived */
    float frac;              /* 0..1 of the way to the next tick */

    /* input */
    int cur, src, count;     /* cursor region, selected source (-1), units to send (0 = all) */
    int drag_src;            /* source castle for drag-to-send, -1 if none */
    Vector2 drag_start;
    bool dragging;
    int send_pct;            /* 50 or 100 (% of stack sent by default) */
    int mode, tap_first;
    int join_region;         /* MODE_JOIN: where the news of our request shows up */
    char draft[LINE_TEXT_MAX + 1];
    int draft_len, draft_cur, quick_next;
    double draft_blink;
    int modal, menu_region;
    bool in_modal;           /* drawing the modal: its widgets take the mouse */
    bool blocked;            /* the results cover the screen: widgets under them stay inert */
    int64_t modal_frame;     /* frame the modal opened in: its opening click must not close it */
    Vector2 menu_pos;
    int hover;               /* region under the mouse, -1 */
    bool mouse_taken;        /* a widget is under the mouse: the board must not take the click */
    int log_scroll;          /* lines scrolled back from the newest */
    bool hide_results;       /* look at the final board instead of the results */
    bool results_seen;

    /* sound & theme */
    bool muted;
    int theme;               /* THEME_CLASSIC or THEME_GUFENG */
    bool sw_renderer;        /* 畫質：低 this frame (gfx_low): the board takes its cheaper paths */

    /* a tool's own panel over the match screen (zh-lab); widgets under it ignore the mouse */
    Rectangle extra;         /* where it was drawn last frame, width 0 if none */
} Gui;

extern Gui g;
/* Optional: drawn over the match screen every frame, with its widgets live (zh-lab's parameter panel).
 * It sets g.extra to the area it covers. NULL in zh-gui and zh-replay-gui. */
extern void (*gui_extra_draw)(void);

#define FS(x) ((float)(x) * g.sc)

/* ---------- gui_draw.c ---------- */

extern Color C_BG, C_BG2, C_PANEL, C_PANEL2, C_EDGE, C_BRONZE, C_NEUTRAL, C_INK, C_DARK_TEXT, C_TEXT, C_DIM, C_FAINT,
    C_GOLD, C_RED, C_GREEN, C_CYAN, C_MAGENTA, C_BLUE;
extern Color C_SEAL, C_HEADER_BG, C_BAR_BG, C_TRANSPORT_BG, C_FIELD_BG, C_TRACK_BG, C_COMPOSE_BG, C_CHART_BG,
    C_GRID_LINE, C_SCRIM;
bool theme_is_gufeng(void);
void theme_set(int theme);
void theme_toggle(void);
void draw_theme_button(Rectangle r);
void draw_seal_stamp(Rectangle r, const char *ch, Color seal_col);
Color player_color(int k);
Color on_player(void);
Color tone_color(int tone);
char pletter(int k);
const char *pfaction(int k);
const char *pname(int k);
const char *pinitial(int k);
const char *name_initial(const char *name);
void gui_region_name(int r, char out[REGION_NAME_LEN]);
/* What kind of castle r is, for the chip left of its name: 關隘, 重鎮 (R2.11, R2.12) or its specialty 兵營, 要塞,
 * 富庶 (R2.13); NULL for an HQ or an ordinary castle. gui_castle_type_note: what that does, in one short line. */
const char *gui_castle_type(int r);
/* The same cut to one character for the chip on the board: 主 關 鎮 兵 塞 富; NULL for an ordinary castle. */
const char *gui_castle_type_short(int r);
void gui_castle_type_note(int r, char *out, size_t len);
void draw_init(void);
void draw_free(void);
void draw_sand_texture(Rectangle r, float alpha);
void draw_ornate_frame(Rectangle r, Color outer, Color inner);
void layout_compute(void);
void splitter_input(void); /* the board | panel divider: drag to resize the panel (before input_board) */
void splitter_draw(void);
void cursor_resize(void);  /* this frame the mouse shows the left-right resize arrow */
void draw_background(void);
void panel(Rectangle r, Color fill);
bool mouse_in(Rectangle r);
/* A button. Returns true when clicked. `on` draws it pressed in (a toggle). */
bool button(Rectangle r, const char *label, bool enabled, bool on);
bool button_colored(Rectangle r, const char *label, Color tint, bool enabled);
bool ui_live(void);      /* mouse input reaches the normal screen (no modal open) */
void tooltip(const char *text);
void tooltip_in(const char *text, Rectangle bounds);
Rectangle rect_inset(Rectangle r, float d);
void widgets_frame_end(void); /* tooltip and mouse cursor */

/* ---------- gui_font.c ---------- */

bool font_init(const char *path);
void font_set_serif(bool serif);
enum { FACE_THEME = 0, FACE_SANS, FACE_SERIF };
void font_face(int face);    /* FACE_*: the face text() draws with (menus mix them) */
void font_free(void);
void font_frame_end(void);    /* next frame: re-read the display scale (the window may have moved) */
void text(const char *s, float x, float y, float size, Color c);
Vector2 text_size(const char *s, float size);
void text_center(const char *s, Rectangle r, float size, Color c);
void text_right(const char *s, float right, float y, float size, Color c);
/* Draw at most maxw wide, cutting at a character boundary with "…". Returns the width drawn. */
float text_fit(const char *s, float x, float y, float size, float maxw, Color c);
/* Wrap into lines no wider than maxw; returns the height used. Draws only if draw is true. */
float text_wrap(const char *s, float x, float y, float size, float maxw, Color c, bool draw);
void font_note(const char *s); /* include these glyphs in atlases made from now on */
Image font_text_image(const char *s, int px); /* text baked into a CPU image (white + alpha), serif face */

/* ---------- gui_map.c ---------- */

Rectangle cell_rect(int r);
Vector2 cell_center(int r);
Vector2 cell_hud_top(int r);
float cell_proj_rad(int r);
bool cell_in_front(int r);
int cell_at(Vector2 p);
/* Can our stack at src be sent to r: a neighbour, or a 遠征 through our own castles (engine_route)? */
bool can_send_to(int src, int r);
void map_prepare_3d(void);
/* The intro's camera: glide to castle r seen from `dist` (13.6 is the usual whole-board view), the castle
 * raised on screen by `lift` (a fraction of dist: room for a card below it); map_cam_frame looks at a point of
 * the board (0, 0 = its centre), map_cam_overview is the usual view (R); map_cam_ease sets how fast it glides
 * (per second; 12 is the usual, 0 restores it). */
void map_cam_focus(int r, float dist, float lift);
void map_cam_frame(float pan_x, float pan_z, float dist);
void map_cam_overview(void);
void map_cam_ease(float per_sec);
void map_free(void);
void map_draw(void);
void map_draw_hover_card(void);
bool region_visible(int r);
Color gui_castle_kind_color(int r); /* the chip left of a castle's name: 主, 關, 鎮, 兵, 塞, 富 */

/* ---------- gui_panel.c ---------- */

void header_draw(void);
void side_draw(void);
void log_draw(void);
void bar_draw(void);
void transport_draw(void);

/* ---------- gui_input.c ---------- */

void input_reset(void);
void input_keys(void);        /* keyboard for the match / replay screen */
void input_board(void);       /* mouse on the board (after the overlays had their chance) */
void overlays_draw(void);     /* count chooser, compose box, prompt line */
void modals_draw(void);       /* context menu, player picker, quit confirmation */
void flash(const char *msg);  /* short message on the prompt line, like ui_curses.c */
void act_join(int r);
void act_watch(int r);
void act_defect(void);
void act_mode(int mode);
void act_compose(void);
void act_line(void);
int gui_requests(int who[MAX_P]); /* R4.8: players asking to join us */
void ask_quit(void);
void open_pause(void);         /* Esc / 選單: continue, settings, leave */
void pause_back(void);
int text_edit_keys(char *buf, size_t cap, int *cursor, bool ascii_only, double *blink_reset);
void text_edit_draw(Rectangle r, const char *buf, int *cursor, float font_size, bool active, double *blink_reset,
                    Color text_col, Color caret_col);

/* ---------- gui_fx.c ---------- */

void fx_reset(void);
void fx_events(void);         /* turn new ring events into effects and sounds */
void fx_update(float dt);
void fx_draw_board_under(void); /* rings and particles under 2D castle HUD */
void fx_draw_board(void);       /* floating text over the board */
void fx_draw_overlay(void);   /* toasts and banners over everything */
void fx_toast(const char *msg, Color c);
void fx_pulse(int region, Color c);
float fx_cell_pulse(int region, Color *c);
float fx_spawn_fx(int region, Color *c, bool *mine);

/* ---------- gui_intro.c ---------- */

/* 開局介紹: a long start countdown (zh-server --intro) plays a guided tour of the map until tick 0. */
void intro_reset(void);
void intro_update(void);   /* each frame, after the snapshot and before compute_view */
bool intro_active(void);   /* the tour is on: the board and keys are its own */
bool intro_reveal(void);   /* lift the fog (the opening scenes) */
void intro_draw(void);     /* over the match screen, before the modals */

/* ---------- gui_sfx.c ---------- */

enum Sfx {
    SFX_CLICK, SFX_SELECT, SFX_SEND, SFX_DEPART, SFX_ARRIVE, SFX_FIGHT, SFX_CAPTURE, SFX_SPAWN, SFX_PICKUP,
    SFX_ALERT, SFX_LINE, SFX_MSG, SFX_CARD, SFX_ENDGAME, SFX_COUNT, SFX_GO, SFX_WIN, SFX_ERROR,
    SFX_N
};
void sfx_init(void);
void sfx_free(void);
void sfx_play(int id); /* asks for a sound; sfx_flush() plays the most important one */
void sfx_flush(void);  /* once a frame */

/* ---------- gui_settings.c ---------- */

typedef struct {
    char name[NAME_LEN + 1];
    char server[80];          /* last server joined, host:port */
    int volume;               /* 0..100 */
    bool fullscreen;
    int win;                  /* window size preset */
    int theme;                /* THEME_*, -1 until read from the file */
    int quality;              /* QUALITY_* (畫質) */
    bool shake;               /* 畫面晃動: the board jolts on battles and defections; off by default */
    int host_seats;           /* 建立房間 */
    bool host_standard;
    bool host_intro;          /* 開局介紹: the room starts with a ~50 s intro over the map (zh-server --intro) */
    int host_map; /* 0 逐鹿 (maps/short<n>, std<n>), 1 戰國七雄, 2 舊版 (maps/classic/), 3 三國鼎立, 4 春秋爭霸,
                   * 5 楚漢相爭 (maps/qixiong7, sanguo7, chunqiu8, chuhan8) */
    int host_port;
    float side_w;             /* width of the right-hand panel in 1280-wide units, dragged by the player; 0 = default */
} GuiConfig;
extern GuiConfig cfg;
/* 畫質. Low keeps what does not move on the board in a cached picture, draws the fog of war as flat ink wash
 * instead of the volumetric clouds and uses fewer polygons: for machines that draw with the CPU (WSL's
 * llvmpipe), where the full board runs at a few frames a second. Auto picks low on such a renderer. */
enum { QUALITY_AUTO, QUALITY_HIGH, QUALITY_LOW };
bool gfx_low(void);
bool gfx_software(void);      /* the GL renderer draws with the CPU */
const char *gfx_renderer(void);
void gfx_detect_begin(void);  /* around InitWindow: catches raylib's "Renderer:" line */
void gfx_detect_end(void);
void config_load(void);
void config_save(void);
void config_apply(void);      /* once the window is open */
void settings_toggle_fullscreen(void);
void settings_draw(Rectangle area);

/* ---------- gui_host.c ---------- */

bool host_launch(int seats, bool standard, int map, bool intro, int port, char *err, size_t errlen); /* map: room_maps[] id */
#define HOST_INTRO_SEC 50 /* 開局介紹: seconds added to the start countdown (zh-server --intro) */
void host_set_room(int seats, int map); /* lobby: the room's size and map (the server keeps them within bounds) */
bool host_alive(void);
bool host_running(void);
bool host_started(void);      /* 開始 was pressed */
bool host_was_used(void);     /* true if this window launched zh-server for the current/last match */
void host_clear_used(void);
int host_port(void);
void host_start_match(void);
void host_stop(void);
int host_addresses(char out[][16], int max);
bool spectate_launch(const char *addr, char *err, size_t errlen); /* 觀戰: hands over to zh-replay-gui */

/* ---------- gui_main.c ---------- */

void gui_rematch(void);       /* 再來一局: reset client; host relaunches room, guest reconnects */
void gui_to_menu(void);       /* cancel connecting or leave results back to the menu */

/* ---------- screens ---------- */

/* gui_menu.c: the menus' kit. Text sizes in points at 1280x800 (FS scales them). */
#define M_H1 32    /* card titles */
#define M_BTN 21   /* button labels (23 on tall buttons) */
#define M_FIELD 22 /* text typed into a field */
#define M_BODY 19  /* row labels, body text */
#define M_LABEL 18 /* field labels */
#define M_HINT 17  /* hints: the smallest text on these screens */
enum { MB_PRIMARY, MB_SECONDARY, MB_DANGER, MB_SELECTED };
bool mbutton(Rectangle r, const char *label, int kind, bool enabled);
int msegment(Rectangle r, const char *const *items, int n, int sel, bool enabled);
bool mswitch(Rectangle r, bool *on);
void mcard(Rectangle r);
float mtitle(Rectangle card, const char *t);
Color mhint(void);
bool text_field(Rectangle r, const char *label, char *buf, size_t cap, int *focus, int id, bool ascii_only);
void menu_begin(void);        /* the menus' face (sans) for what follows */
void menu_end(void);
void menu_draw(void);
void lobby_card(void);
void menu_theme_button(void);
bool settings_card(bool esc); /* true when its 返回 (or Esc, if esc) was pressed */
bool settings_typing(void);   /* a settings text field has the keyboard */
int pause_card(void);         /* 1 close, 2 設定, 3 離開這一局 */
void waiting_draw(void);
void results_draw(void);

#endif

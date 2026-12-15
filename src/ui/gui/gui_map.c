/* gui_map.c - 2.5D tactical sand-table board
 *
 * True 3D oblique camera rendered into an offscreen HighDPI RenderTexture2D,
 * paired with crisp 2D HUD badges, name plaques, march counters, and drag arrows.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"
#include "rlgl.h"

/* ---------- 3D camera & render-target state ---------- */

static const float DEF_YAW = 0.0f;
static const float DEF_PITCH = 0.92f;
static const float DEF_DIST = 13.6f;

static float cam_yaw = 0.0f, cam_pitch = 0.92f, cam_dist = 13.6f;
static float tgt_yaw = 0.0f, tgt_pitch = 0.92f, tgt_dist = 13.6f;
static bool cam_drag = false;
static Vector2 cam_drag_prev = {0};

static RenderTexture2D map_rt;
static int rt_w = 0, rt_h = 0;

static Camera3D make_camera(void)
{
    float cp = cosf(cam_pitch), sp = sinf(cam_pitch);
    float sy = sinf(cam_yaw), cy = cosf(cam_yaw);
    float sx = g.shake.x * 0.015f;
    float sz = g.shake.y * 0.015f;
    Vector3 target = {sx, 0.05f, sz};
    Vector3 pos = {
        target.x + cam_dist * cp * sy,
        target.y + cam_dist * sp,
        target.z + cam_dist * cp * cy,
    };
    return (Camera3D){
        .position = pos,
        .target = target,
        .up = {0.0f, 1.0f, 0.0f},
        .fovy = 38.0f,
        .projection = CAMERA_PERSPECTIVE,
    };
}

static void update_camera(void)
{
    bool can_cam = ui_live() && !g.blocked;
    if (can_cam && mouse_in(g.map)) {
        float wheel = GetMouseWheelMove();
        if (wheel != 0.0f) {
            tgt_dist -= wheel * 0.85f;
            if (tgt_dist < 9.5f)
                tgt_dist = 9.5f;
            if (tgt_dist > 18.5f)
                tgt_dist = 18.5f;
        }
        if (IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) {
            cam_drag = true;
            cam_drag_prev = GetMousePosition();
        }
    }
    if (cam_drag) {
        if (IsMouseButtonDown(MOUSE_BUTTON_MIDDLE)) {
            Vector2 mp = GetMousePosition();
            Vector2 delta = {mp.x - cam_drag_prev.x, mp.y - cam_drag_prev.y};
            cam_drag_prev = mp;
            tgt_yaw -= delta.x * 0.0055f;
            tgt_pitch += delta.y * 0.0055f;
            if (tgt_yaw < -0.55f)
                tgt_yaw = -0.55f;
            if (tgt_yaw > 0.55f)
                tgt_yaw = 0.55f;
            if (tgt_pitch < 0.68f)
                tgt_pitch = 0.68f;
            if (tgt_pitch > 1.28f)
                tgt_pitch = 1.28f;
        } else {
            cam_drag = false;
        }
    }
    if (can_cam && g.mode == MODE_MAP && IsKeyPressed(KEY_R)) {
        tgt_yaw = DEF_YAW;
        tgt_pitch = DEF_PITCH;
        tgt_dist = DEF_DIST;
    }

    float dt = g.dt > 0.0f && g.dt < 0.1f ? g.dt : 0.016f;
    float k = 1.0f - expf(-12.0f * dt);
    cam_yaw += (tgt_yaw - cam_yaw) * k;
    cam_pitch += (tgt_pitch - cam_pitch) * k;
    cam_dist += (tgt_dist - cam_dist) * k;
}

static void ensure_rt(void)
{
    Vector2 dpi = GetWindowScaleDPI();
    float sx = dpi.x > 0.5f ? dpi.x : 1.0f;
    float sy = dpi.y > 0.5f ? dpi.y : 1.0f;
    int nw = (int)fminf(4096.0f, fmaxf(64.0f, g.map.width * sx));
    int nh = (int)fminf(4096.0f, fmaxf(64.0f, g.map.height * sy));
    if (map_rt.id == 0 || nw != rt_w || nh != rt_h) {
        if (map_rt.id != 0)
            UnloadRenderTexture(map_rt);
        map_rt = LoadRenderTexture(nw, nh);
        rt_w = nw;
        rt_h = nh;
        if (map_rt.id != 0)
            SetTextureFilter(map_rt.texture, TEXTURE_FILTER_BILINEAR);
    }
}

void map_free(void)
{
    if (map_rt.id != 0) {
        UnloadRenderTexture(map_rt);
        map_rt.id = 0;
        rt_w = 0;
        rt_h = 0;
    }
}

/* ---------- 3D coordinates & 2D projection ---------- */

static float base_rad_3d(void)
{
    const Map *m = &g.s.map;
    if (m->n <= 1)
        return 0.50f;
    float min_d2 = 1e9f;
    for (int a = 0; a < m->n; a++) {
        float ax = (m->x[a] - 0.5f) * 8.0f;
        float az = (m->y[a] - 0.5f) * 8.0f;
        for (int b = a + 1; b < m->n; b++) {
            float bx = (m->x[b] - 0.5f) * 8.0f;
            float bz = (m->y[b] - 0.5f) * 8.0f;
            float dx = ax - bx, dz = az - bz;
            float d2 = dx * dx + dz * dz;
            if (d2 > 0.001f && d2 < min_d2)
                min_d2 = d2;
        }
    }
    float min_d = sqrtf(min_d2);
    float rad = min_d * 0.32f;
    if (rad < 0.22f)
        rad = 0.22f;
    if (rad > 0.56f)
        rad = 0.56f;
    return rad;
}

static float castle_rad_3d(int r)
{
    float base = base_rad_3d();
    if (r >= 0 && r < g.s.map.n && g.s.map.type[r] == REGION_HQ)
        return base * 1.16f;
    return base;
}

static Vector3 castle_pos_3d(int r, float y)
{
    if (r < 0 || r >= g.s.map.n)
        return (Vector3){0.0f, y, 0.0f};
    return (Vector3){
        (g.s.map.x[r] - 0.5f) * 8.0f,
        y,
        (g.s.map.y[r] - 0.5f) * 8.0f,
    };
}

static Vector2 project_3d(Vector3 p)
{
    Camera3D cam = make_camera();
    int mw = g.map.width > 1.0f ? (int)g.map.width : 1;
    int mh = g.map.height > 1.0f ? (int)g.map.height : 1;
    Vector2 s = GetWorldToScreenEx(p, cam, mw, mh);
    return (Vector2){g.map.x + s.x, g.map.y + s.y};
}

static float projected_rad(int r)
{
    Vector2 c = project_3d(castle_pos_3d(r, 0.28f));
    Vector2 edge = project_3d((Vector3){
        (g.s.map.x[r] - 0.5f) * 8.0f + castle_rad_3d(r),
        0.28f,
        (g.s.map.y[r] - 0.5f) * 8.0f,
    });
    float pr = fabsf(edge.x - c.x);
    if (pr < FS(16))
        pr = FS(16);
    return pr;
}

float cell_proj_rad(int r)
{
    if (r < 0 || r >= g.s.map.n)
        return FS(24);
    return projected_rad(r);
}

Vector2 cell_center(int r)
{
    if (r < 0 || r >= g.s.map.n)
        return (Vector2){g.map.x + g.map.width / 2, g.map.y + g.map.height / 2};
    return project_3d(castle_pos_3d(r, 0.35f));
}

Vector2 cell_hud_top(int r)
{
    if (r < 0 || r >= g.s.map.n)
        return cell_center(r);
    float top_y = g.s.map.type[r] == REGION_HQ ? 1.42f : 0.64f;
    return project_3d(castle_pos_3d(r, top_y));
}

Rectangle cell_rect(int r)
{
    Vector2 c = cell_center(r);
    float rad = projected_rad(r);
    return (Rectangle){c.x - rad, c.y - rad, rad * 2, rad * 2};
}

int cell_at(Vector2 p)
{
    if (!CheckCollisionPointRec(p, g.map) || g.s.map.n <= 0)
        return -1;
    int best = -1;
    float best_d2 = 1e9f;
    for (int r = 0; r < g.s.map.n; r++) {
        Vector2 c = cell_center(r);
        float hit = projected_rad(r) * 1.25f;
        float dx = p.x - c.x, dy = p.y - c.y;
        float d2 = dx * dx + dy * dy;
        if (d2 <= hit * hit && d2 < best_d2) {
            best_d2 = d2;
            best = r;
        }
    }
    return best;
}

bool region_visible(int r) { return r >= 0 && r < g.s.map.n && g.v.visible[r]; }

static bool castle_spawning(int r)
{
    const World *w = &g.s.world;
    const Params *p = &g.s.params;
    if (g.s.phase != 4 || p->spawn_interval <= 0 || r < 0 || r >= g.s.map.n)
        return false;
    const Region *gr = &w->region[r];
    int o = gr->owner;
    if (o < 0 || o >= g.s.n || gr->neutral_units > 0)
        return false;
    if (gr->units[o] >= p->city_cap)
        return false;
    for (int k = 0; k < g.s.n; k++)
        if (k != o && gr->units[k] > 0)
            return false;
    return true;
}

/* 0..1 progress within the current spawn_interval; optional rem_sec outputs seconds left */
static float spawn_cycle_progress(float *rem_sec)
{
    int iv = g.s.params.spawn_interval;
    if (iv <= 0) {
        if (rem_sec)
            *rem_sec = 0.0f;
        return 0.0f;
    }
    float elapsed = (float)(g.s.world.tick % iv) + g.frac;
    if (elapsed < 0.0f)
        elapsed = 0.0f;
    if (elapsed > (float)iv)
        elapsed = (float)iv;
    if (rem_sec)
        *rem_sec = fmaxf(0.0f, ((float)iv - elapsed) / (float)TICKS_PER_SEC);
    return elapsed / (float)iv;
}

static int send_amount(int src)
{
    if (src < 0 || src >= g.s.map.n)
        return 0;
    int have = g.s.world.region[src].units[g.s.me];
    if (have <= 0)
        return 0;
    if (g.count > 0 && g.count <= have)
        return g.count;
    if (g.send_pct == 50 && have > 1)
        return (have + 1) / 2;
    return have;
}

static bool march_shown(const March *mv)
{
    if (g.s.no_fog || mv->player == g.s.me)
        return true;
    return region_visible(mv->from);
}

static void draw_soldier_3d(Vector3 pos, float yaw_deg, float sc, Color faction, float phase, bool bearer)
{
    float bob = fabsf(sinf(phase)) * 0.032f * sc;
    /* ground contact shadow (stays on surface) */
    DrawCylinderEx((Vector3){pos.x, pos.y + 0.012f, pos.z}, (Vector3){pos.x, pos.y + 0.014f, pos.z}, 0.14f * sc,
                   0.14f * sc, 10, Fade(BLACK, 0.42f));

    rlPushMatrix();
    rlTranslatef(pos.x, pos.y + bob, pos.z);
    rlRotatef(yaw_deg, 0.0f, 1.0f, 0.0f);

    /* legs / lower skirt armor */
    DrawCylinderEx((Vector3){0.0f, 0.0f, 0.0f}, (Vector3){0.0f, 0.12f * sc, 0.0f}, 0.095f * sc, 0.075f * sc, 8,
                   (Color){38, 34, 30, 255});
    /* armored torso */
    DrawCylinderEx((Vector3){0.0f, 0.12f * sc, 0.0f}, (Vector3){0.0f, 0.28f * sc, 0.0f}, 0.088f * sc, 0.078f * sc, 8,
                   faction);
    /* bronze belt & pauldrons */
    DrawCylinderEx((Vector3){0.0f, 0.125f * sc, 0.0f}, (Vector3){0.0f, 0.15f * sc, 0.0f}, 0.092f * sc, 0.092f * sc, 8,
                   C_BRONZE);
    DrawCubeV((Vector3){0.0f, 0.26f * sc, 0.0f}, (Vector3){0.20f * sc, 0.045f * sc, 0.09f * sc},
              ColorLerp(faction, C_BRONZE, 0.45f));

    /* head & Warring States helmet */
    DrawSphere((Vector3){0.0f, 0.33f * sc, 0.0f}, 0.062f * sc, (Color){224, 194, 162, 255});
    DrawCylinderEx((Vector3){0.0f, 0.35f * sc, 0.0f}, (Vector3){0.0f, 0.43f * sc, 0.0f}, 0.072f * sc, 0.018f * sc, 8,
                   ColorLerp(faction, C_BRONZE, 0.35f));

    if (bearer) {
        /* tall standard pole + double-sided fluttering triangular war banner */
        DrawCylinderEx((Vector3){0.11f * sc, 0.06f * sc, 0.02f * sc}, (Vector3){0.11f * sc, 0.64f * sc, 0.02f * sc},
                       0.013f * sc, 0.011f * sc, 6, C_BRONZE);
        DrawSphere((Vector3){0.11f * sc, 0.65f * sc, 0.02f * sc}, 0.024f * sc, C_GOLD);
        float flutter = sinf((float)g.now * 7.0f + phase) * 0.05f * sc;
        Vector3 f_top = {0.11f * sc, 0.61f * sc, 0.02f * sc};
        Vector3 f_bot = {0.11f * sc, 0.38f * sc, 0.02f * sc};
        Vector3 f_tip = {0.11f * sc + flutter, 0.48f * sc, -0.26f * sc};
        DrawTriangle3D(f_top, f_bot, f_tip, faction);
        DrawTriangle3D(f_top, f_tip, f_bot, faction);
    } else {
        /* bronze halberd angled forward (+Z) */
        DrawCylinderEx((Vector3){0.095f * sc, 0.14f * sc, -0.02f * sc},
                       (Vector3){0.095f * sc, 0.38f * sc, 0.24f * sc}, 0.011f * sc, 0.009f * sc, 6, C_BRONZE);
        DrawCylinderEx((Vector3){0.095f * sc, 0.38f * sc, 0.24f * sc},
                       (Vector3){0.095f * sc, 0.43f * sc, 0.30f * sc}, 0.018f * sc, 0.003f * sc, 6, C_GOLD);
    }

    rlPopMatrix();
}

static void draw_ring_3d(Vector3 center, float r_in, float r_out, float deg0, float deg1, int segs, Color col)
{
    float span = deg1 - deg0;
    if (segs < 1 || span <= 0.0f)
        return;
    for (int s = 0; s < segs; s++) {
        float a0 = (deg0 + span * (float)s / (float)segs) * DEG2RAD;
        float a1 = (deg0 + span * (float)(s + 1) / (float)segs) * DEG2RAD;
        Vector3 i0 = {center.x + cosf(a0) * r_in, center.y, center.z + sinf(a0) * r_in};
        Vector3 i1 = {center.x + cosf(a1) * r_in, center.y, center.z + sinf(a1) * r_in};
        Vector3 o0 = {center.x + cosf(a0) * r_out, center.y, center.z + sinf(a0) * r_out};
        Vector3 o1 = {center.x + cosf(a1) * r_out, center.y, center.z + sinf(a1) * r_out};
        DrawTriangle3D(i0, o0, o1, col);
        DrawTriangle3D(i0, o1, i1, col);
        DrawTriangle3D(o1, o0, i0, col);
        DrawTriangle3D(i1, o1, i0, col);
    }
}

static void draw_flat_bar_3d(Vector3 a, Vector3 b, float width, float height, Color col)
{
    Vector3 d = {b.x - a.x, 0.0f, b.z - a.z};
    float len = sqrtf(d.x * d.x + d.z * d.z);
    if (len < 0.001f)
        return;
    float ang = atan2f(d.x, d.z) * RAD2DEG;
    Vector3 mid = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f};
    rlPushMatrix();
    rlTranslatef(mid.x, mid.y, mid.z);
    rlRotatef(ang, 0.0f, 1.0f, 0.0f);
    DrawCubeV((Vector3){0.0f, 0.0f, 0.0f}, (Vector3){width, height, len}, col);
    rlPopMatrix();
}

static void draw_table_3d(void)
{
    /* thick dark sandalwood base */
    DrawCubeV((Vector3){0.0f, -0.32f, 0.0f}, (Vector3){10.8f, 0.52f, 10.8f}, (Color){24, 18, 13, 255});
    DrawCubeWiresV((Vector3){0.0f, -0.32f, 0.0f}, (Vector3){10.8f, 0.52f, 10.8f}, Fade(C_EDGE, 0.7f));

    /* bronze rim bars around the sand table */
    Color rim = (Color){132, 104, 62, 255};
    DrawCubeV((Vector3){0.0f, -0.02f, -5.20f}, (Vector3){10.76f, 0.12f, 0.36f}, rim);
    DrawCubeV((Vector3){0.0f, -0.02f, 5.20f}, (Vector3){10.76f, 0.12f, 0.36f}, rim);
    DrawCubeV((Vector3){-5.20f, -0.02f, 0.0f}, (Vector3){0.36f, 0.12f, 10.04f}, rim);
    DrawCubeV((Vector3){5.20f, -0.02f, 0.0f}, (Vector3){0.36f, 0.12f, 10.04f}, rim);

    /* gilded corner brackets */
    for (int sx = -1; sx <= 1; sx += 2) {
        for (int sz = -1; sz <= 1; sz += 2) {
            DrawCubeV((Vector3){(float)sx * 5.22f, 0.01f, (float)sz * 5.22f}, (Vector3){0.46f, 0.16f, 0.46f},
                      C_GOLD);
        }
    }

    /* obsidian-warm sand surface */
    DrawCubeV((Vector3){0.0f, -0.03f, 0.0f}, (Vector3){10.0f, 0.06f, 10.0f}, (Color){20, 16, 13, 255});

    /* subtle engraved tactical grid lines */
    Color gl = Fade(C_BRONZE, 0.14f);
    for (int gline = -4; gline <= 4; gline++) {
        float v = (float)gline;
        DrawLine3D((Vector3){v, 0.005f, -4.8f}, (Vector3){v, 0.005f, 4.8f}, gl);
        DrawLine3D((Vector3){-4.8f, 0.005f, v}, (Vector3){4.8f, 0.005f, v}, gl);
    }
}

static void draw_road_3d(Vector3 a, Vector3 b, bool linked, Color link_c, int same_owner, bool any_vis)
{
    Vector3 ra = {a.x, 0.016f, a.z};
    Vector3 rb = {b.x, 0.016f, b.z};
    draw_flat_bar_3d(ra, rb, linked ? 0.16f : 0.12f, 0.018f, (Color){12, 10, 8, 230});
    draw_flat_bar_3d((Vector3){a.x, 0.026f, a.z}, (Vector3){b.x, 0.026f, b.z}, linked ? 0.10f : 0.075f, 0.012f,
                     linked ? Fade(link_c, 0.55f) : Fade(C_EDGE, 0.45f));

    /* segmented bronze stone dashes */
    Vector3 d = {b.x - a.x, 0.0f, b.z - a.z};
    float len = sqrtf(d.x * d.x + d.z * d.z);
    if (len > 0.2f) {
        d.x /= len;
        d.z /= len;
        float dash = 0.22f, step = 0.38f;
        Color dc = linked ? link_c : Fade(C_BRONZE, 0.72f);
        for (float s = 0.20f; s < len - 0.20f; s += step) {
            float s1 = fminf(len - 0.20f, s + dash);
            if (s1 > s) {
                Vector3 p0 = {a.x + d.x * s, 0.035f, a.z + d.z * s};
                Vector3 p1 = {a.x + d.x * s1, 0.035f, a.z + d.z * s1};
                draw_flat_bar_3d(p0, p1, linked ? 0.055f : 0.04f, 0.010f, dc);
            }
        }
    }
    if (!linked && same_owner >= 0 && any_vis) {
        draw_flat_bar_3d((Vector3){a.x, 0.038f, a.z}, (Vector3){b.x, 0.038f, b.z}, 0.03f, 0.008f,
                         Fade(player_color(same_owner), 0.35f));
    }
}

static void draw_castle_3d(int r)
{
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    Vector3 c = castle_pos_3d(r, 0.0f);
    float rad = castle_rad_3d(r);
    bool vis = region_visible(r);
    bool is_hq = m->type[r] == REGION_HQ;

    Color owner_c = gr->owner >= 0 ? player_color(gr->owner) : C_NEUTRAL;
    Color dark_wall = ColorLerp((Color){38, 32, 26, 255}, owner_c, vis ? (gr->owner >= 0 ? 0.38f : 0.28f) : 0.15f);
    Color top_face = ColorLerp(dark_wall, WHITE, vis ? 0.14f : 0.04f);
    if (!vis)
        dark_wall = ColorLerp(dark_wall, (Color){14, 12, 10, 255}, 0.50f);

    /* ground contact shadow */
    DrawCylinderEx((Vector3){c.x + 0.09f, 0.014f, c.z + 0.11f}, (Vector3){c.x + 0.09f, 0.016f, c.z + 0.11f},
                   rad * 1.15f, rad * 1.15f, 16, Fade(BLACK, 0.45f));

    if (!is_hq) {
        /* octagonal stone base + bastion wall + top deck */
        Color stone = vis ? (Color){68, 58, 46, 255} : (Color){36, 31, 26, 255};
        DrawCylinderEx((Vector3){c.x, 0.0f, c.z}, (Vector3){c.x, 0.13f, c.z}, rad * 1.08f, rad * 1.00f, 8, stone);
        DrawCylinderEx((Vector3){c.x, 0.13f, c.z}, (Vector3){c.x, 0.42f, c.z}, rad * 0.94f, rad * 0.90f, 8, dark_wall);
        DrawCylinderEx((Vector3){c.x, 0.42f, c.z}, (Vector3){c.x, 0.46f, c.z}, rad * 0.92f, rad * 0.88f, 8, top_face);

        /* 8 battlements around the parapet */
        Color batt = vis ? owner_c : Fade(C_EDGE, 0.7f);
        float bsize = rad * 0.22f;
        for (int b = 0; b < 8; b++) {
            float ang = (float)b * 45.0f * DEG2RAD;
            Vector3 bp = {c.x + cosf(ang) * rad * 0.80f, 0.49f, c.z + sinf(ang) * rad * 0.80f};
            DrawCubeV(bp, (Vector3){bsize, 0.09f, bsize}, batt);
        }
    } else {
        /* HQ citadel: stepped stone plinth + tall keep + double-tiered pavilion roof */
        Color plinth = vis ? (Color){82, 68, 50, 255} : (Color){40, 34, 27, 255};
        DrawCylinderEx((Vector3){c.x, 0.0f, c.z}, (Vector3){c.x, 0.12f, c.z}, rad * 1.14f, rad * 1.06f, 8, plinth);
        DrawCylinderEx((Vector3){c.x, 0.12f, c.z}, (Vector3){c.x, 0.22f, c.z}, rad * 1.02f, rad * 0.96f, 8,
                       ColorLerp(plinth, C_GOLD, 0.20f));
        DrawCylinderEx((Vector3){c.x, 0.22f, c.z}, (Vector3){c.x, 0.56f, c.z}, rad * 0.88f, rad * 0.84f, 8, dark_wall);

        /* 4 gilded corner pillars */
        for (int p = 0; p < 4; p++) {
            float ang = (float)p * 90.0f * DEG2RAD + 0.39f;
            Vector3 p0 = {c.x + cosf(ang) * rad * 0.82f, 0.22f, c.z + sinf(ang) * rad * 0.82f};
            Vector3 p1 = {p0.x, 0.58f, p0.z};
            DrawCylinderEx(p0, p1, rad * 0.07f, rad * 0.07f, 6, vis ? C_GOLD : Fade(C_GOLD, 0.5f));
        }

        /* lower eaves */
        Color roof_c = vis ? ColorLerp(owner_c, (Color){40, 28, 18, 255}, 0.35f) : (Color){32, 26, 20, 255};
        DrawCylinderEx((Vector3){c.x, 0.56f, c.z}, (Vector3){c.x, 0.82f, c.z}, rad * 1.04f, rad * 0.52f, 8, roof_c);
        /* upper tier */
        DrawCylinderEx((Vector3){c.x, 0.82f, c.z}, (Vector3){c.x, 0.98f, c.z}, rad * 0.50f, rad * 0.48f, 8, top_face);
        /* gilded spire roof + finial sphere */
        Color gold_roof = vis ? C_GOLD : Fade(C_GOLD, 0.5f);
        DrawCylinderEx((Vector3){c.x, 0.98f, c.z}, (Vector3){c.x, 1.24f, c.z}, rad * 0.64f, 0.03f, 8, gold_roof);
        DrawSphere((Vector3){c.x, 1.28f, c.z}, rad * 0.11f, gold_roof);
    }

    /* allied co-garrison segmented ground ring */
    if (vis) {
        int allied_count = 0, sum_units = 0;
        for (int k = 0; k < g.s.n; k++) {
            if (gr->units[k] > 0) {
                sum_units += gr->units[k];
                allied_count++;
            }
        }
        if (allied_count >= 2 && sum_units > 0) {
            float ang = -90.0f;
            for (int k = 0; k < g.s.n; k++) {
                if (gr->units[k] <= 0)
                    continue;
                float span = 360.0f * (float)gr->units[k] / (float)sum_units;
                if (span > 6.0f) {
                    draw_ring_3d((Vector3){c.x, 0.032f, c.z}, rad * 1.12f, rad * 1.26f, ang + 2.0f, ang + span - 2.0f,
                                 10, player_color(k));
                }
                ang += span;
            }
        }
    } else {
        /* fog veil discs */
        float drift = sinf((float)g.now * 1.1f + (float)r) * 0.04f;
        DrawCylinderEx((Vector3){c.x + drift, 0.34f, c.z}, (Vector3){c.x + drift, 0.36f, c.z}, rad * 1.16f,
                       rad * 1.16f, 16, Fade((Color){12, 10, 9, 255}, 0.56f));
        DrawCylinderEx((Vector3){c.x - drift, 0.52f, c.z}, (Vector3){c.x - drift, 0.54f, c.z}, rad * 0.96f,
                       rad * 0.96f, 16, Fade((Color){12, 10, 9, 255}, 0.42f));
    }

    /* 3D spawn countdown ring hugging the castle base */
    if (vis && castle_spawning(r)) {
        float rem_s = 0.0f;
        float prog = spawn_cycle_progress(&rem_s);
        bool mine_c = gr->owner == g.s.me;
        bool soon = rem_s <= 1.0f;
        float r_in = rad * 1.04f;
        float r_out = rad * (mine_c ? 1.14f : 1.11f);
        /* dark subtle track */
        draw_ring_3d((Vector3){c.x, 0.041f, c.z}, r_in, r_out, 0.0f, 360.0f, 28,
                     Fade(C_INK, mine_c ? 0.65f : 0.42f));
        /* clockwise fill arc from 12 o'clock (-90 deg) */
        float sweep = 360.0f * prog;
        if (sweep > 2.0f) {
            float pulse = soon ? (0.65f + 0.35f * sinf((float)g.now * 16.0f)) : 1.0f;
            Color arc_c = mine_c ? ColorLerp(owner_c, C_GOLD, soon ? 0.65f : 0.28f) : owner_c;
            if (soon && mine_c)
                arc_c = ColorLerp(arc_c, WHITE, 0.30f * pulse);
            int segs = (int)fmaxf(4.0f, ceilf(sweep / 12.0f));
            draw_ring_3d((Vector3){c.x, 0.043f, c.z}, r_in, r_out, -90.0f, -90.0f + sweep, segs,
                         Fade(arc_c, (mine_c ? 0.92f : 0.58f) * (soon ? (0.75f + 0.25f * pulse) : 1.0f)));
            /* bright leading spark at the tip of the countdown sweep */
            float tip_w = mine_c ? 14.0f : 9.0f;
            float tip0 = fmaxf(-90.0f, -90.0f + sweep - tip_w);
            draw_ring_3d((Vector3){c.x, 0.044f, c.z}, r_in * 0.99f, r_out * 1.03f, tip0, -90.0f + sweep, 3,
                         Fade(WHITE, mine_c ? 0.92f : 0.55f));
        }
    }

    /* FX pulse ring on the ground */
    Color pc_fx;
    float p_fx = fx_cell_pulse(r, &pc_fx);
    if (p_fx > 0) {
        draw_ring_3d((Vector3){c.x, 0.04f, c.z}, rad * 1.10f, rad * (1.30f + (1.0f - p_fx) * 0.65f), 0.0f, 360.0f, 24,
                     Fade(pc_fx, p_fx * 0.7f));
    }

    /* query active spawn/reinforce pulse for ground wave & sentry hop */
    Color sp_c = C_GOLD;
    bool sp_mine = false;
    float sp_t = fx_spawn_fx(r, &sp_c, &sp_mine);
    if (sp_t > 0.0f) {
        float u = 1.0f - sp_t;
        float ease = 1.0f - (1.0f - u) * (1.0f - u);
        Color hi = sp_mine ? ColorLerp(sp_c, C_GOLD, 0.45f) : ColorLerp(sp_c, WHITE, 0.25f);
        float max_mul = sp_mine ? 2.15f : 1.75f;
        float r_out = rad * (1.05f + ease * (max_mul - 1.05f));
        float ring_w = rad * (sp_mine ? 0.28f : 0.18f) * (1.0f - u * 0.55f);
        draw_ring_3d((Vector3){c.x, 0.046f, c.z}, fmaxf(rad * 0.85f, r_out - ring_w), r_out, 0.0f, 360.0f, 28,
                     Fade(hi, sp_t * (sp_mine ? 0.90f : 0.65f)));
    }

    /* watched rotating gilded compass arcs */
    if (g.s.watched[r]) {
        float rot = (float)g.now * 42.0f;
        float wy = is_hq ? 0.68f : 0.50f;
        draw_ring_3d((Vector3){c.x, wy, c.z}, rad * 1.18f, rad * 1.32f, rot, rot + 75.0f, 12, C_GOLD);
        draw_ring_3d((Vector3){c.x, wy, c.z}, rad * 1.18f, rad * 1.32f, rot + 180.0f, rot + 255.0f, 12, C_GOLD);
    }

    /* defect-exposed crimson warning rings */
    if (gr->owner >= 0 && g.s.world.tick < g.s.world.exposed_until[gr->owner]) {
        float pulse = 0.55f + 0.45f * sinf((float)g.now * 8.0f);
        draw_ring_3d((Vector3){c.x, 0.045f, c.z}, rad * 1.24f, rad * 1.40f, 0.0f, 360.0f, 24, Fade(C_RED, pulse));
    }

    /* 3D garrison sentries on visible occupied castles */
    if (vis) {
        int guard_total = gr->neutral_units;
        Color guard_cols[MAX_P];
        int n_factions = 0;
        for (int k = 0; k < g.s.n; k++) {
            if (gr->units[k] > 0) {
                guard_total += gr->units[k];
                guard_cols[n_factions++] = player_color(k);
            }
        }
        if (guard_total > 0) {
            int n_guards = guard_total >= 6 ? 3 : guard_total >= 2 ? 2 : 1;
            float g_sc = base_rad_3d() * 0.78f;
            float g_y = is_hq ? 0.22f : 0.46f;
            float g_orbit = is_hq ? rad * 0.94f : rad * 0.42f;
            float sp_u = 1.0f - sp_t;
            float hop_p = (sp_t > 0.0f && sp_u < 0.55f) ? sp_u / 0.55f : 0.0f;
            float hop_arc = hop_p > 0.0f ? sinf(hop_p * 3.1415926f) : 0.0f;
            for (int g_idx = 0; g_idx < n_guards; g_idx++) {
                float a_rad = is_hq ? (1.15f + (float)g_idx * 0.65f - 0.5f * (float)(n_guards - 1) * 0.65f)
                                    : (0.85f + (float)g_idx * (2.0f * 3.14159f / (float)n_guards));
                bool newest = (g_idx == n_guards - 1);
                float lift = hop_arc * (newest ? 0.28f : 0.14f) * (sp_mine ? 1.15f : 0.85f);
                float sc_mul = 1.0f + hop_arc * (newest ? 0.42f : 0.20f);
                Vector3 gp = {c.x + cosf(a_rad) * g_orbit, g_y + lift, c.z + sinf(a_rad) * g_orbit};
                Color gc = n_factions > 0 ? guard_cols[g_idx % n_factions] : C_NEUTRAL;
                if (hop_arc > 0.0f)
                    gc = ColorLerp(gc, WHITE, hop_arc * (newest ? 0.45f : 0.20f));
                float gyaw = atan2f(cosf(a_rad), sinf(a_rad)) * RAD2DEG;
                draw_soldier_3d(gp, gyaw, g_sc * sc_mul, gc, hop_p * 6.2832f, g_idx == 0);
            }
        }
    }
}

static float unrevealed_march_angle(int k)
{
    static const float slots[6] = {0.42f, 2.72f, -0.35f, 3.49f, 0.92f, 2.22f};
    return slots[(k < 0 ? 0 : k) % 6];
}

static void draw_marches_3d(void)
{
    const World *w = &g.s.world;
    int mt = g.s.params.march_ticks > 0 ? g.s.params.march_ticks : 1;
    int nth[MAX_R] = {0};
    float b_rad = base_rad_3d();
    float m_rad = b_rad * 0.34f;
    float s_sc = b_rad * 0.96f;
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (!mv->used || mv->from >= g.s.map.n || !march_shown(mv))
            continue;
        int dest = g.s.march_dest[i];
        float left = (float)(mv->arrive_tick - w->tick) - g.frac;
        float p = 1.0f - left / (float)mt;
        p = fminf(1.0f, fmaxf(0.0f, p));
        Vector3 a = castle_pos_3d(mv->from, 0.0f);
        Color pc = player_color(mv->player);
        int k = nth[mv->from]++;
        Vector3 pos;
        bool known = dest >= 0 && dest < g.s.map.n;
        float yaw_deg = 0.0f;

        if (known) {
            Vector3 b = castle_pos_3d(dest, 0.0f);
            float ease = p * p * (3.0f - 2.0f * p);
            float dx = b.x - a.x, dz = b.z - a.z;
            float dlen = sqrtf(dx * dx + dz * dz);
            float px = dlen > 0.01f ? -dz / dlen : 0.0f;
            float pz = dlen > 0.01f ? dx / dlen : 1.0f;
            float off = (float)((k % 3) - (k % 3 == 2 ? 3 : 0)) * m_rad * 1.4f;
            pos = (Vector3){a.x + dx * ease + px * off, 0.04f, a.z + dz * ease + pz * off};
            yaw_deg = atan2f(dx, dz) * RAD2DEG;
            Vector3 tail = {a.x + px * off, 0.045f, a.z + pz * off};
            draw_flat_bar_3d(tail, (Vector3){pos.x, 0.045f, pos.z}, 0.055f, 0.01f, Fade(pc, 0.55f));
        } else {
            float orbit = castle_rad_3d(mv->from) + m_rad * 1.55f;
            float ang = unrevealed_march_angle(k);
            pos = (Vector3){a.x + cosf(ang) * orbit, 0.04f, a.z + sinf(ang) * orbit};
            yaw_deg = atan2f(cosf(ang), sinf(ang)) * RAD2DEG;
        }

        /* 3D soldier squad formation (1, 3, or 5 soldiers) */
        static const Vector2 form_1[1] = {{0.0f, 0.0f}};
        static const Vector2 form_3[3] = {{0.0f, 0.24f}, {-0.22f, -0.18f}, {0.22f, -0.18f}};
        static const Vector2 form_5[5] = {
            {0.0f, 0.30f}, {-0.24f, 0.02f}, {0.24f, 0.02f}, {-0.38f, -0.26f}, {0.38f, -0.26f},
        };
        int n_soldiers = mv->count >= 4 ? 5 : mv->count >= 2 ? 3 : 1;
        const Vector2 *form = n_soldiers == 5 ? form_5 : n_soldiers == 3 ? form_3 : form_1;
        float yr = yaw_deg * DEG2RAD;
        float sy_f = sinf(yr), cy_f = cosf(yr);
        for (int u = 0; u < n_soldiers; u++) {
            float lx = form[u].x * s_sc;
            float lz = form[u].y * s_sc;
            Vector3 sp = {
                pos.x + lx * cy_f + lz * sy_f,
                pos.y,
                pos.z - lx * sy_f + lz * cy_f,
            };
            float phase = (float)g.now * 9.0f + (float)i * 1.7f + (float)u * 1.1f;
            draw_soldier_3d(sp, yaw_deg, s_sc, pc, phase, u == 0);
        }
    }
}

static void draw_spawn_fx_3d(void)
{
    const Map *m = &g.s.map;
    bool any = false;
    for (int r = 0; r < m->n; r++) {
        if (fx_spawn_fx(r, NULL, NULL) > 0.0f) {
            any = true;
            break;
        }
    }
    if (!any)
        return;

    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    BeginBlendMode(BLEND_ADDITIVE);
    for (int r = 0; r < m->n; r++) {
        Color sp_c = C_GOLD;
        bool sp_mine = false;
        float sp_t = fx_spawn_fx(r, &sp_c, &sp_mine);
        if (sp_t <= 0.0f)
            continue;
        Vector3 c = castle_pos_3d(r, 0.0f);
        float rad = castle_rad_3d(r);
        bool is_hq = m->type[r] == REGION_HQ;
        float u = 1.0f - sp_t;
        float ease = 1.0f - (1.0f - u) * (1.0f - u);
        Color hi = sp_mine ? ColorLerp(sp_c, C_GOLD, 0.45f) : ColorLerp(sp_c, WHITE, 0.25f);

        /* rising glowing halo sweeping from plinth to roof */
        float top_h = is_hq ? 1.42f : 0.92f;
        float hy = 0.08f + ease * top_h;
        float hr = rad * (1.20f - 0.32f * ease);
        draw_ring_3d((Vector3){c.x, hy, c.z}, hr * 0.80f, hr * 1.06f, 0.0f, 360.0f, 28,
                     Fade(ColorLerp(hi, WHITE, 0.45f), sp_t * (sp_mine ? 0.88f : 0.58f)));

        /* brief vertical beacon column on initial spawn pop */
        if (u < 0.72f) {
            float bt = 1.0f - u / 0.72f;
            float col_r = rad * (sp_mine ? 0.76f : 0.56f) * (0.45f + 0.55f * bt);
            float col_h = (is_hq ? 1.85f : 1.32f) * (0.65f + 0.35f * ease);
            DrawCylinderEx((Vector3){c.x, 0.06f, c.z}, (Vector3){c.x, col_h, c.z}, col_r, col_r * 0.50f, 16,
                           Fade(hi, bt * (sp_mine ? 0.36f : 0.22f)));
        }
    }
    rlDrawRenderBatchActive();
    EndBlendMode();
    rlEnableDepthMask();
}

void map_prepare_3d(void)
{
    if (g.map.width < 16.0f || g.map.height < 16.0f)
        return;
    update_camera();
    ensure_rt();
    if (map_rt.id == 0)
        return;

    const Map *m = &g.s.map;
    int active_src = g.dragging && g.drag_src >= 0 ? g.drag_src : g.src;
    Color me_c = player_color(g.s.me);
    Camera3D cam = make_camera();

    BeginTextureMode(map_rt);
    ClearBackground((Color){14, 11, 9, 255});
    BeginMode3D(cam);

    draw_table_3d();

    /* 3D territory ground aura */
    float b_rad = base_rad_3d();
    for (int r = 0; r < m->n; r++) {
        int owner = g.s.world.region[r].owner;
        if (owner < 0)
            continue;
        Color oc = player_color(owner);
        bool vis = region_visible(r);
        Vector3 cp = castle_pos_3d(r, 0.012f);
        DrawCylinderEx(cp, (Vector3){cp.x, 0.013f, cp.z}, b_rad * 2.1f, b_rad * 2.1f, 20,
                       Fade(oc, vis ? 0.13f : 0.06f));
        DrawCylinderEx(cp, (Vector3){cp.x, 0.0125f, cp.z}, b_rad * 3.2f, b_rad * 3.2f, 24,
                       Fade(oc, vis ? 0.05f : 0.025f));
    }

    /* 3D double-layered post roads */
    for (int r = 0; r < m->n; r++) {
        Vector3 ca = castle_pos_3d(r, 0.0f);
        int oa = g.s.world.region[r].owner;
        for (int j = 0; j < m->nadj[r]; j++) {
            int o = m->adj[r][j];
            if (o <= r)
                continue;
            Vector3 cb = castle_pos_3d(o, 0.0f);
            int ob = g.s.world.region[o].owner;
            bool linked = active_src >= 0 && (r == active_src || o == active_src);
            int same_owner = (oa >= 0 && oa == ob) ? oa : -1;
            bool any_vis = region_visible(r) || region_visible(o);
            draw_road_3d(ca, cb, linked, me_c, same_owner, any_vis);
        }
    }

    /* 3D selection / cursor / hover ground rings */
    if (active_src >= 0 && !g.s.replay) {
        Vector3 sc = castle_pos_3d(active_src, 0.036f);
        float sr = castle_rad_3d(active_src);
        draw_ring_3d(sc, sr * 1.18f, sr * 1.36f, 0.0f, 360.0f, 24, me_c);
        for (int j = 0; j < m->nadj[active_src]; j++) {
            int o = m->adj[active_src][j];
            Vector3 oc = castle_pos_3d(o, 0.036f);
            float orad = castle_rad_3d(o);
            bool hot = o == g.hover;
            draw_ring_3d(oc, orad * 1.16f, orad * 1.30f, 0.0f, 360.0f, 24,
                         Fade(me_c, hot ? 0.95f : 0.45f + 0.15f * sinf((float)g.now * 4.0f)));
        }
    }
    if (g.cur >= 0 && g.cur < m->n) {
        float cr = castle_rad_3d(g.cur);
        draw_ring_3d(castle_pos_3d(g.cur, 0.038f), cr * 1.15f, cr * 1.26f, 0.0f, 360.0f, 24,
                     Fade(C_TEXT, 0.55f + 0.30f * sinf((float)g.now * 5.0f)));
    }
    if (g.hover >= 0 && g.hover != g.cur && ui_live()) {
        float hr = castle_rad_3d(g.hover);
        draw_ring_3d(castle_pos_3d(g.hover, 0.038f), hr * 1.15f, hr * 1.25f, 0.0f, 360.0f, 24, Fade(C_TEXT, 0.38f));
    }

    /* 3D castles */
    for (int r = 0; r < m->n; r++)
        draw_castle_3d(r);

    /* 3D marches */
    draw_marches_3d();

    /* 3D translucent additive spawn halos & light pillars */
    draw_spawn_fx_3d();

    EndMode3D();
    EndTextureMode();
}

/* ---------- 2D sharp HUD overlay over 3D board ---------- */

static void arrow_2d(Vector2 a, Vector2 b, float thick, Color c)
{
    Vector2 d = {b.x - a.x, b.y - a.y};
    float len = sqrtf(d.x * d.x + d.y * d.y);
    if (len < 1)
        return;
    d.x /= len;
    d.y /= len;
    float dash = FS(10), off = fmodf((float)g.now * FS(34), dash * 2);
    for (float s = -dash * 2 + off; s < len - FS(12); s += dash * 2) {
        float s0 = fmaxf(0, s), s1 = fminf(len - FS(12), s + dash);
        if (s1 > s0)
            DrawLineEx((Vector2){a.x + d.x * s0, a.y + d.y * s0}, (Vector2){a.x + d.x * s1, a.y + d.y * s1}, thick, c);
    }
    Vector2 n = {-d.y, d.x};
    float h = FS(12);
    Vector2 tip = b, l = {b.x - d.x * h + n.x * h * 0.6f, b.y - d.y * h + n.y * h * 0.6f};
    Vector2 rgt = {b.x - d.x * h - n.x * h * 0.6f, b.y - d.y * h - n.y * h * 0.6f};
    DrawTriangle(tip, rgt, l, c);
    DrawTriangle(tip, l, rgt, c);
}

static void draw_castle_hud(int r)
{
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    bool vis = region_visible(r);
    bool is_hq = m->type[r] == REGION_HQ;
    float rad3 = castle_rad_3d(r);
    float pr = projected_rad(r);
    Color owner_c = gr->owner >= 0 ? player_color(gr->owner) : C_NEUTRAL;

    /* 1. unit count capsule floating above castle roof */
    float top_y = is_hq ? 1.42f : 0.64f;
    Vector2 top = project_3d(castle_pos_3d(r, top_y));
    float fsz = fmaxf(FS(15), fminf(FS(24), pr * 0.65f));
    float badge_r = fsz * 0.68f;

    int total_vis = 0, allied_count = 0;
    char ally_tag[32] = "";
    if (vis) {
        if (gr->neutral_units > 0)
            total_vis = gr->neutral_units;
        for (int k = 0; k < g.s.n; k++) {
            if (gr->units[k] > 0) {
                total_vis += gr->units[k];
                allied_count++;
                if (strlen(ally_tag) + 6 < sizeof ally_tag)
                    snprintf(ally_tag + strlen(ally_tag), sizeof ally_tag - strlen(ally_tag), "%s%c%d",
                             allied_count > 1 ? "+" : "", pletter(k), gr->units[k]);
            }
        }
        char num[16];
        snprintf(num, sizeof num, "%d", total_vis);
        Color sp_c = C_GOLD;
        bool sp_mine = false;
        float sp_t = fx_spawn_fx(r, &sp_c, &sp_mine);
        float sp_u = 1.0f - sp_t;
        float pop = (sp_t > 0.0f && sp_u < 0.45f)
                        ? 1.0f + (sp_mine ? 0.34f : 0.20f) * sinf((sp_u / 0.45f) * 3.1415926f)
                        : 1.0f;
        float flash = sp_t > 0.0f ? sp_t * sp_t : 0.0f;
        float bw = fmaxf(badge_r * 2.1f, text_size(num, fsz).x + FS(14)) * pop;
        float bh = badge_r * 1.75f * pop;
        Rectangle cap = {top.x - bw * 0.5f, top.y - bh * 0.5f, bw, bh};
        if (sp_t > 0.0f) {
            Color halo_c = sp_mine ? ColorLerp(sp_c, C_GOLD, 0.50f) : ColorLerp(sp_c, WHITE, 0.30f);
            float ex = FS(3) + sp_u * FS(sp_mine ? 16 : 10);
            Rectangle halo = {cap.x - ex, cap.y - ex * 0.8f, cap.width + ex * 2.0f, cap.height + ex * 1.6f};
            DrawRectangleRoundedLinesEx(halo, 0.5f, 8, FS(sp_mine ? 2.4f : 1.6f), Fade(halo_c, sp_t * 0.85f));
        }
        Color cap_bg = flash > 0.0f ? ColorLerp(C_INK, ColorLerp(sp_c, C_GOLD, 0.45f), flash * (sp_mine ? 0.48f : 0.30f))
                                    : C_INK;
        Color cap_bd = flash > 0.0f ? ColorLerp(owner_c, sp_mine ? C_GOLD : WHITE, flash * 0.85f) : owner_c;
        float cap_lw = FS(1.5f) + flash * FS(sp_mine ? 1.8f : 1.0f);
        DrawRectangleRounded(cap, 0.5f, 8, cap_bg);
        DrawRectangleRoundedLinesEx(cap, 0.5f, 8, cap_lw, cap_bd);
        Color num_col = total_vis > 0 ? C_TEXT : C_DIM;
        if (gr->neutral_units > 0 && total_vis == gr->neutral_units)
            num_col = (Color){222, 210, 188, 255};
        if (flash > 0.0f)
            num_col = ColorLerp(num_col, sp_mine ? C_GOLD : WHITE, flash * 0.85f);
        text_center(num, cap, fsz, num_col);
        float below_y = cap.y + cap.height + FS(2.5f);
        if (castle_spawning(r)) {
            float rem_s = 0.0f;
            float prog = spawn_cycle_progress(&rem_s);
            bool mine_c = gr->owner == g.s.me;
            bool soon = rem_s <= 1.0f;
            float bar_w = fmaxf(FS(28), bw * 0.92f);
            float bar_h = FS(mine_c ? 4.5f : 3.5f);
            Rectangle track = {top.x - bar_w * 0.5f, below_y, bar_w, bar_h};
            DrawRectangleRounded(track, 1.0f, 4, Fade(C_INK, 0.88f));
            if (prog > 0.01f) {
                float pulse = soon ? (0.5f + 0.5f * sinf((float)g.now * 16.0f)) : 0.0f;
                Color fill_c = mine_c ? ColorLerp(owner_c, C_GOLD, soon ? 0.70f : 0.25f) : owner_c;
                if (soon)
                    fill_c = ColorLerp(fill_c, WHITE, pulse * (mine_c ? 0.45f : 0.25f));
                Rectangle fill = {track.x, track.y, fmaxf(bar_h, track.width * prog), track.height};
                DrawRectangleRounded(fill, 1.0f, 4, Fade(fill_c, mine_c ? 0.96f : 0.72f));
            }
            DrawRectangleRoundedLinesEx(track, 1.0f, 4, 1.0f,
                                        Fade(soon && mine_c ? C_GOLD : C_EDGE, mine_c ? 0.85f : 0.55f));
            below_y += bar_h + FS(2.5f);
        }
        if (allied_count >= 2) {
            float afsz = fmaxf(FS(10), fsz * 0.52f);
            float aw = text_size(ally_tag, afsz).x + FS(10);
            Rectangle acap = {top.x - aw * 0.5f, below_y, aw, afsz + FS(4)};
            DrawRectangleRounded(acap, 0.4f, 6, C_INK);
            text_center(ally_tag, acap, afsz, C_GOLD);
        }
    } else {
        int spot = 0;
        for (int k = 0; k < g.s.n; k++)
            if (gr->units[k] > 0 && g.v.spotlit[k])
                spot += gr->units[k];
        char num[16];
        snprintf(num, sizeof num, spot > 0 ? "%d" : "?", spot);
        float bw = badge_r * 2.0f, bh = badge_r * 1.7f;
        Rectangle cap = {top.x - bw * 0.5f, top.y - bh * 0.5f, bw, bh};
        DrawRectangleRounded(cap, 0.5f, 8, Fade(C_INK, 0.88f));
        DrawRectangleRoundedLinesEx(cap, 0.5f, 8, 1.0f, spot > 0 ? C_GOLD : Fade(C_EDGE, 0.7f));
        text_center(num, cap, fsz * 0.92f, spot > 0 ? C_GOLD : Fade(C_DIM, 0.75f));
    }

    /* 2. castle name plaque at front base */
    Vector3 front3 = castle_pos_3d(r, 0.02f);
    front3.z += rad3 * 1.15f;
    Vector2 front = project_3d(front3);
    char rn[8];
    gui_region_name(r, rn);
    float nfsz = fmaxf(FS(11), fminf(FS(14), pr * 0.36f));
    float pw = fmaxf(FS(30), text_size(rn, nfsz).x + FS(12));
    float ph = fmaxf(FS(16), nfsz + FS(4));
    Rectangle plaque = {front.x - pw * 0.5f, front.y - ph * 0.35f, pw, ph};
    Color pbg = is_hq ? (vis ? C_GOLD : Fade(C_GOLD, 0.75f)) : C_INK;
    Color pbd = is_hq ? C_DARK_TEXT : C_BRONZE;
    Color ptx = is_hq ? C_DARK_TEXT : C_TEXT;
    DrawRectangleRounded(plaque, 0.35f, 6, pbg);
    DrawRectangleRoundedLinesEx(plaque, 0.35f, 6, 1.0f, Fade(pbd, 0.85f));
    text_center(rn, plaque, nfsz, ptx);

    /* 3. opening protection (R2.10): a shield tag under the plaque, counting down */
    if (engine_hq_protected(&g.s.world, m, &g.s.params, r) != NO_PLAYER) {
        int left = (g.s.params.hq_protect_ticks - g.s.world.tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC;
        char tag[32];
        snprintf(tag, sizeof tag, "保護 %d 秒", left);
        float tfsz = fmaxf(FS(10), nfsz * 0.9f);
        float tw = text_size(tag, tfsz).x + FS(12), th = tfsz + FS(6);
        Rectangle tr = {front.x - tw * 0.5f, plaque.y + plaque.height + FS(3), tw, th};
        DrawRectangleRounded(tr, 0.45f, 6, Fade(C_INK, 0.9f));
        DrawRectangleRoundedLinesEx(tr, 0.45f, 6, 1.0f, C_CYAN);
        text_center(tag, tr, tfsz, C_CYAN);
    }
}

static void draw_marches_hud(void)
{
    const World *w = &g.s.world;
    int mt = g.s.params.march_ticks > 0 ? g.s.params.march_ticks : 1;
    int nth[MAX_R] = {0};
    float m_rad = base_rad_3d() * 0.34f;
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (!mv->used || mv->from >= g.s.map.n || !march_shown(mv))
            continue;
        int dest = g.s.march_dest[i];
        float left = (float)(mv->arrive_tick - w->tick) - g.frac;
        float p = 1.0f - left / (float)mt;
        p = fminf(1.0f, fmaxf(0.0f, p));
        Vector3 a = castle_pos_3d(mv->from, 0.0f);
        Color pc = player_color(mv->player);
        int k = nth[mv->from]++;
        Vector3 pos;
        char lab[24];
        bool known = dest >= 0 && dest < g.s.map.n;
        float hud_y = 0.62f * base_rad_3d() / 0.56f;
        if (hud_y < 0.48f)
            hud_y = 0.48f;

        if (known) {
            Vector3 b = castle_pos_3d(dest, 0.0f);
            float ease = p * p * (3.0f - 2.0f * p);
            float dx = b.x - a.x, dz = b.z - a.z;
            float dlen = sqrtf(dx * dx + dz * dz);
            float px = dlen > 0.01f ? -dz / dlen : 0.0f;
            float pz = dlen > 0.01f ? dx / dlen : 1.0f;
            float off = (float)((k % 3) - (k % 3 == 2 ? 3 : 0)) * m_rad * 1.4f;
            pos = (Vector3){a.x + dx * ease + px * off, hud_y, a.z + dz * ease + pz * off};
            snprintf(lab, sizeof lab, "%d", mv->count);
        } else {
            float orbit = castle_rad_3d(mv->from) + m_rad * 1.55f;
            float ang = unrevealed_march_angle(k);
            pos = (Vector3){a.x + cosf(ang) * orbit, hud_y, a.z + sinf(ang) * orbit};
            snprintf(lab, sizeof lab, "%d?", mv->count);
        }

        Vector2 sp = project_3d(pos);
        float brad = FS(12);
        DrawCircleV(sp, brad, C_INK);
        DrawRing(sp, brad - FS(1.2f), brad + FS(1.5f), -90, -90 + 360 * (1 - p), 20, pc);
        text_center(lab, (Rectangle){sp.x - brad, sp.y - brad, brad * 2, brad * 2}, FS(12), C_TEXT);

        if (CheckCollisionPointCircle(GetMousePosition(), sp, brad * 1.3f) && ui_live()) {
            char tipbuf[128], fr[8], de[8];
            gui_region_name(mv->from, fr);
            gui_region_name(dest, de);
            float secs = left / (float)TICKS_PER_SEC;
            if (known)
                snprintf(tipbuf, sizeof tipbuf, "%c %s 行軍 %d 人：%s → %s，%.1f 秒後抵達", pletter(mv->player),
                         g.s.name[mv->player], mv->count, fr, de, secs > 0 ? secs : 0);
            else
                snprintf(tipbuf, sizeof tipbuf, "%c %s 行軍 %d 人，從 %s 出發，目的地未揭曉（%.1f 秒）",
                         pletter(mv->player), g.s.name[mv->player], mv->count, fr, secs > 0 ? secs : 0);
            tooltip(tipbuf);
            g.mouse_taken = true;
        }
    }
}

void map_draw(void)
{
    const Map *m = &g.s.map;
    if (m->n == 0)
        return;

    /* 1. sand-table backdrop + 3D rendered texture + ornate frame */
    DrawRectangleRounded(g.map, 0.03f, 8, (Color){14, 11, 9, 255});
    if (map_rt.id != 0) {
        Rectangle src = {0, 0, (float)map_rt.texture.width, -(float)map_rt.texture.height};
        DrawTexturePro(map_rt.texture, src, g.map, (Vector2){0, 0}, 0.0f, WHITE);
    }
    draw_sand_texture(g.map, 0.12f);
    draw_ornate_frame(g.map, Fade(C_EDGE, 0.85f), Fade(C_GOLD, 0.28f));

    /* 2. crisp 2D castle HUD badges & name plaques (back-to-front by screen Y) */
    int order[MAX_R];
    float sy[MAX_R];
    for (int r = 0; r < m->n; r++) {
        order[r] = r;
        sy[r] = cell_center(r).y;
    }
    for (int i = 1; i < m->n; i++) {
        int key = order[i];
        float ky = sy[key];
        int j = i - 1;
        while (j >= 0 && sy[order[j]] > ky) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
    for (int i = 0; i < m->n; i++)
        draw_castle_hud(order[i]);

    /* 3. 2D selection / drag-to-send arrows & labels */
    int active_src = g.dragging && g.drag_src >= 0 ? g.drag_src : g.src;
    Color me_c = player_color(g.s.me);
    if (active_src >= 0 && !g.s.replay && !g.dragging) {
        Vector2 sc = cell_center(active_src);
        for (int j = 0; j < m->nadj[active_src]; j++) {
            int o = m->adj[active_src][j];
            if (o != g.hover)
                continue;
            Vector2 oc = cell_center(o);
            int n = send_amount(active_src);
            arrow_2d(sc, oc, FS(4), me_c);
            char lab[24];
            snprintf(lab, sizeof lab, "派 %d", n);
            Rectangle t = {oc.x - FS(30), oc.y - FS(12), FS(60), FS(24)};
            DrawRectangleRounded(t, 0.5f, 6, C_INK);
            DrawRectangleRoundedLinesEx(t, 0.5f, 6, 1.0f, C_GOLD);
            text_center(lab, t, FS(15), C_TEXT);
        }
    }
    if (g.dragging && g.drag_src >= 0 && !g.s.replay) {
        Vector2 sc = cell_center(g.drag_src);
        Vector2 target = GetMousePosition();
        bool valid_target = g.hover >= 0 && map_adjacent(m, g.drag_src, g.hover);
        if (valid_target)
            target = cell_center(g.hover);
        arrow_2d(sc, target, FS(4.5f), valid_target ? me_c : Fade(me_c, 0.55f));
        int n = send_amount(g.drag_src);
        if (n > 0) {
            Vector2 mid = {(sc.x + target.x) * 0.5f, (sc.y + target.y) * 0.5f};
            char lab[24];
            snprintf(lab, sizeof lab, "派 %d", n);
            Rectangle t = {mid.x - FS(30), mid.y - FS(12), FS(60), FS(24)};
            DrawRectangleRounded(t, 0.5f, 6, C_INK);
            DrawRectangleRoundedLinesEx(t, 0.5f, 6, 1.0f, C_GOLD);
            text_center(lab, t, FS(15), C_TEXT);
        }
    }

    /* 4. 2D march counters */
    draw_marches_hud();

    /* 5. subtle camera control hint in bottom-right corner */
    text_right("滾輪縮放 · 中鍵轉角 · R 復位", g.map.x + g.map.width - FS(16), g.map.y + g.map.height - FS(24),
               FS(11), Fade(C_DIM, 0.55f));
}

void map_draw_hover_card(void)
{
    int r = g.hover;
    if (r < 0 || !ui_live() || g.mouse_taken || g.dragging)
        return;
    const Region *gr = &g.s.world.region[r];
    const Map *m = &g.s.map;
    bool vis = region_visible(r);
    char buf[512], rn[8];
    gui_region_name(r, rn);
    const char *type = m->type[r] == REGION_HQ ? "主城" : "中立城";
    int n = snprintf(buf, sizeof buf, "%s  %s", rn, type);
    if (m->type[r] == REGION_HQ && m->hq_of[r] >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "（%c 的主城）", pletter(m->hq_of[r]));
    if (gr->owner >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n城主：%c %s", pletter(gr->owner), g.s.name[gr->owner]);
    else
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n城主：無（中立）");
    if (vis && gr->neutral_units > 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n中立守軍：%d 人", gr->neutral_units);
    bool any = false;
    for (int k = 0; k < g.s.n && n < (int)sizeof buf - 40; k++)
        if (gr->units[k] && (vis || g.v.spotlit[k])) {
            n += snprintf(buf + n, sizeof buf - (size_t)n, "%s%c %s ×%d", any ? "  " : "\n", pletter(k), g.s.name[k],
                          gr->units[k]);
            any = true;
        }
    if (!vis)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n（迷霧中：派兵靠近或用監視卡查看）");
    (void)n;
    tooltip(buf);
}

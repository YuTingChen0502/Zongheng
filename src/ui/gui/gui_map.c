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
static const float MIN_DIST = 2.2f;
static const float MAX_DIST = 24.0f;
static const float MIN_PITCH = 0.08f; /* ~4.6 deg low eye-level view */
static const float MAX_PITCH = 1.55f; /* ~88.8 deg near top-down view */
static const float MAX_PAN = 4.8f;
static const float CAM_PI = 3.14159265f;

static float cam_yaw = 0.0f, cam_pitch = 0.92f, cam_dist = 13.6f;
static float tgt_yaw = 0.0f, tgt_pitch = 0.92f, tgt_dist = 13.6f;
static float cam_pan_x = 0.0f, cam_pan_z = 0.0f;
static float tgt_pan_x = 0.0f, tgt_pan_z = 0.0f;
static float cam_ease = 12.0f; /* how fast the camera closes on its target, per second (map_cam_ease) */
static int cam_drag_mode = 0; /* 0 = none, 1 = orbit, 2 = pan */
static int cam_drag_btn = -1;
static Vector2 cam_drag_prev = {0};

/* World units across the map's 0..1 square. Spread every map across nearly the whole table so the
 * land between castles reads as open country instead of crowding the middle. */
static float map_span(void) { return 9.4f; }

static RenderTexture2D map_rt;
static int rt_w = 0, rt_h = 0;

/* Procedural antique cartography ground texture (1024x1024 per theme)
 * and dynamic contiguous Voronoi territory overlay (512x512). */
#define GROUND_TEX_SZ 1024
#define TERR_TEX_SZ   512
#define FOG_TEX_SZ    256

static Texture2D ground_tex[2];
static Texture2D terr_tex;
static Texture2D fog_mask_tex;
static Shader fog_shader;
static int fog_loc_time = -1;
static int fog_loc_step = -1;
static int fog_loc_gufeng = -1;
static int fog_loc_fwd = -1;
static bool fog_shader_tried = false;
static float *terr_warp_x = NULL;
static float *terr_warp_z = NULL;
static float *terr_grain = NULL;
static Color *terr_pixels = NULL;
static uint64_t terr_cache_sig = 0;
static bool terr_cache_valid = false;
static float *fog_warp_x = NULL;
static float *fog_warp_z = NULL;
static float *fog_wisp = NULL;
static Color *fog_pixels = NULL;
static uint64_t fog_cache_sig = 0;
static bool fog_cache_valid = false;
static bool fog_has_hidden = false;

/* 畫質：低 (see gfx_low): the board's still parts are drawn into static_rt only when something they show
 * changes, then copied, depth too, under what moves */
static RenderTexture2D static_rt;
static uint64_t static_sig;
static double static_at = -1.0;

/* Cached static 3D castle geometry (rebuilt only when map/owners/visibility/theme change) */
typedef struct {
    Vector3 a, b;
    Color c;
} StaticLine;

static float *rec_tri_v = NULL;
static unsigned char *rec_tri_c = NULL;
static int rec_tri_n = 0, rec_tri_cap = 0;
static StaticLine *static_lines = NULL;
static int static_line_n = 0, static_line_cap = 0;
static Mesh static_castle_mesh = {0};
static Material static_castle_mat = {0};
static bool static_castle_mat_ready = false;
static uint64_t static_castle_sig = 0;
static bool static_castle_valid = false;
static bool geom_recording = false;

static uint64_t base_rad_sig = 0;
static float base_rad_cached = 0.50f;
static bool base_rad_valid = false;

static float cam_target_y(float dist)
{
    float zoom_t = (10.0f - dist) / (10.0f - MIN_DIST);
    if (zoom_t < 0.0f)
        zoom_t = 0.0f;
    if (zoom_t > 1.0f)
        zoom_t = 1.0f;
    return 0.05f + 0.35f * zoom_t;
}

/* 38 degrees up and down on a square or wide board. A board narrower than it is tall (the player
 * widened the side panel) keeps the same view across instead, so the table is never cut at the sides. */
static float cam_fovy(void)
{
    float aspect = g.map.height > 1.0f ? g.map.width / g.map.height : 1.0f;
    if (aspect >= 1.0f)
        return 38.0f;
    /* a little extra margin: the table's near corners spread wider than its middle */
    float widen = 1.0f + 0.10f * (1.0f - aspect) / 0.25f;
    return 2.0f * atanf(tanf(19.0f * DEG2RAD) * fminf(widen, 1.12f) / aspect) * RAD2DEG;
}

static Camera3D make_camera(void)
{
    float cp = cosf(cam_pitch), sp = sinf(cam_pitch);
    float sy = sinf(cam_yaw), cy = cosf(cam_yaw);
    float sx = g.shake.x * 0.015f;
    float sz = g.shake.y * 0.015f;
    Vector3 target = {cam_pan_x + sx, cam_target_y(cam_dist), cam_pan_z + sz};
    Vector3 pos = {
        target.x + cam_dist * cp * sy,
        target.y + cam_dist * sp,
        target.z + cam_dist * cp * cy,
    };
    return (Camera3D){
        .position = pos,
        .target = target,
        .up = {0.0f, 1.0f, 0.0f},
        .fovy = cam_fovy(),
        .projection = CAMERA_PERSPECTIVE,
    };
}

static bool ray_hit_ground(Vector2 mp, float *out_x, float *out_z)
{
    if (g.map.width < 1.0f || g.map.height < 1.0f)
        return false;
    Camera3D cam = make_camera();
    Vector3 fwd = {cam.target.x - cam.position.x, cam.target.y - cam.position.y, cam.target.z - cam.position.z};
    float flen = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
    if (flen < 1e-5f)
        return false;
    fwd.x /= flen;
    fwd.y /= flen;
    fwd.z /= flen;

    /* right = normalize(cross(fwd, up)) with up = (0, 1, 0) */
    Vector3 right = {-fwd.z, 0.0f, fwd.x};
    float rlen = sqrtf(right.x * right.x + right.z * right.z);
    if (rlen < 1e-5f) {
        right = (Vector3){cosf(cam_yaw), 0.0f, -sinf(cam_yaw)};
    } else {
        right.x /= rlen;
        right.z /= rlen;
    }
    /* cam_up = cross(right, fwd) */
    Vector3 cup = {
        right.y * fwd.z - right.z * fwd.y,
        right.z * fwd.x - right.x * fwd.z,
        right.x * fwd.y - right.y * fwd.x,
    };

    float nx = ((mp.x - g.map.x) / g.map.width) * 2.0f - 1.0f;
    float ny = 1.0f - ((mp.y - g.map.y) / g.map.height) * 2.0f;
    float half_h = tanf(cam.fovy * 0.5f * DEG2RAD);
    float half_w = half_h * (g.map.width / g.map.height);

    Vector3 dir = {
        fwd.x + right.x * (nx * half_w) + cup.x * (ny * half_h),
        fwd.y + right.y * (nx * half_w) + cup.y * (ny * half_h),
        fwd.z + right.z * (nx * half_w) + cup.z * (ny * half_h),
    };
    float dlen = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (dlen < 1e-5f)
        return false;
    dir.x /= dlen;
    dir.y /= dlen;
    dir.z /= dlen;

    if (dir.y >= -0.04f)
        return false;
    float t = (0.05f - cam.position.y) / dir.y;
    if (t <= 0.0f || t > 60.0f)
        return false;
    float gx = cam.position.x + dir.x * t;
    float gz = cam.position.z + dir.z * t;
    if (gx < -MAX_PAN)
        gx = -MAX_PAN;
    if (gx > MAX_PAN)
        gx = MAX_PAN;
    if (gz < -MAX_PAN)
        gz = -MAX_PAN;
    if (gz > MAX_PAN)
        gz = MAX_PAN;
    *out_x = gx;
    *out_z = gz;
    return true;
}

static void clamp_pan(void)
{
    if (tgt_pan_x < -MAX_PAN)
        tgt_pan_x = -MAX_PAN;
    if (tgt_pan_x > MAX_PAN)
        tgt_pan_x = MAX_PAN;
    if (tgt_pan_z < -MAX_PAN)
        tgt_pan_z = -MAX_PAN;
    if (tgt_pan_z > MAX_PAN)
        tgt_pan_z = MAX_PAN;
}

static void update_camera(void)
{
    bool can_cam = ui_live() && !g.blocked;
    bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);

    if (can_cam && mouse_in(g.map)) {
        Vector2 mp = GetMousePosition();
        float wheel = GetMouseWheelMove();
        if (wheel != 0.0f) {
            if (wheel > 2.0f)
                wheel = 2.0f;
            if (wheel < -2.0f)
                wheel = -2.0f;
            float old_dist = tgt_dist;
            tgt_dist *= powf(0.94f, wheel);
            if (tgt_dist < MIN_DIST)
                tgt_dist = MIN_DIST;
            if (tgt_dist > MAX_DIST)
                tgt_dist = MAX_DIST;

            if (tgt_dist < old_dist) {
                float gx = 0.0f, gz = 0.0f;
                if (ray_hit_ground(mp, &gx, &gz)) {
                    float pull = 1.0f - tgt_dist / old_dist;
                    tgt_pan_x += (gx - tgt_pan_x) * pull;
                    tgt_pan_z += (gz - tgt_pan_z) * pull;
                    clamp_pan();
                }
            } else if (tgt_dist > old_dist) {
                if (old_dist < DEF_DIST) {
                    float rec = (tgt_dist - old_dist) / fmaxf(0.5f, DEF_DIST - old_dist);
                    if (rec > 1.0f)
                        rec = 1.0f;
                    tgt_pan_x *= (1.0f - rec);
                    tgt_pan_z *= (1.0f - rec);
                } else {
                    tgt_pan_x *= 0.8f;
                    tgt_pan_z *= 0.8f;
                }
            }
        }

        if (cam_drag_mode == 0) {
            int hit = cell_at(mp);
            if (IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) {
                cam_drag_mode = shift ? 2 : 1;
                cam_drag_btn = MOUSE_BUTTON_MIDDLE;
                cam_drag_prev = mp;
            } else if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && (hit < 0 || g.s.replay)) {
                cam_drag_mode = shift ? 2 : 1;
                cam_drag_btn = MOUSE_BUTTON_RIGHT;
                cam_drag_prev = mp;
            } else if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
                       (alt || (hit < 0 && (g.src < 0 || g.s.replay) && g.mode != MODE_COMPOSE))) {
                cam_drag_mode = shift ? 2 : 1;
                cam_drag_btn = MOUSE_BUTTON_LEFT;
                cam_drag_prev = mp;
            }
        }
    }

    if (cam_drag_mode != 0) {
        if (cam_drag_btn >= 0 && IsMouseButtonDown(cam_drag_btn)) {
            Vector2 mp = GetMousePosition();
            Vector2 delta = {mp.x - cam_drag_prev.x, mp.y - cam_drag_prev.y};
            cam_drag_prev = mp;
            int mode_now = shift ? 2 : 1;
            if (mode_now == 1) {
                tgt_yaw -= delta.x * 0.0065f;
                tgt_pitch += delta.y * 0.0065f;
                if (tgt_pitch < MIN_PITCH)
                    tgt_pitch = MIN_PITCH;
                if (tgt_pitch > MAX_PITCH)
                    tgt_pitch = MAX_PITCH;
            } else {
                float pan_speed = cam_dist * 0.0018f;
                float cy = cosf(cam_yaw), sy = sinf(cam_yaw);
                tgt_pan_x += (-delta.x * cy - delta.y * sy) * pan_speed;
                tgt_pan_z += (delta.x * sy - delta.y * cy) * pan_speed;
                clamp_pan();
            }
        } else {
            cam_drag_mode = 0;
            cam_drag_btn = -1;
        }
    }

    if (can_cam && g.mode == MODE_MAP && IsKeyPressed(KEY_R)) {
        /* unwrap cam_yaw to (-PI, PI] so reset takes the shortest rotation */
        float w = fmodf(cam_yaw, 2.0f * CAM_PI);
        if (w > CAM_PI)
            w -= 2.0f * CAM_PI;
        if (w < -CAM_PI)
            w += 2.0f * CAM_PI;
        cam_yaw = w;
        tgt_yaw = DEF_YAW;
        tgt_pitch = DEF_PITCH;
        tgt_dist = DEF_DIST;
        tgt_pan_x = 0.0f;
        tgt_pan_z = 0.0f;
    }

    float dt = g.dt > 0.0f && g.dt < 0.1f ? g.dt : 0.016f;
    float k = 1.0f - expf(-cam_ease * dt);
    cam_yaw += (tgt_yaw - cam_yaw) * k;
    cam_pitch += (tgt_pitch - cam_pitch) * k;
    cam_dist += (tgt_dist - cam_dist) * k;
    cam_pan_x += (tgt_pan_x - cam_pan_x) * k;
    cam_pan_z += (tgt_pan_z - cam_pan_z) * k;
}

static void ensure_rt(void)
{
    Vector2 dpi = GetWindowScaleDPI();
    float sx = g.sw_renderer ? 0.75f : (dpi.x > 0.5f ? dpi.x : 1.0f);
    float sy = g.sw_renderer ? 0.75f : (dpi.y > 0.5f ? dpi.y : 1.0f);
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
    if (static_rt.id != 0) {
        UnloadRenderTexture(static_rt);
        static_rt.id = 0;
    }
    static_at = -1.0;
    for (int i = 0; i < 2; i++) {
        if (ground_tex[i].id != 0) {
            UnloadTexture(ground_tex[i]);
            ground_tex[i].id = 0;
        }
    }
    if (terr_tex.id != 0) {
        UnloadTexture(terr_tex);
        terr_tex.id = 0;
    }
    if (fog_mask_tex.id != 0) {
        UnloadTexture(fog_mask_tex);
        fog_mask_tex.id = 0;
    }
    if (fog_shader.id != 0) {
        UnloadShader(fog_shader);
        fog_shader.id = 0;
    }
    fog_shader_tried = false;
    free(terr_warp_x);
    free(terr_warp_z);
    free(terr_grain);
    free(terr_pixels);
    terr_warp_x = NULL;
    terr_warp_z = NULL;
    terr_grain = NULL;
    terr_pixels = NULL;
    terr_cache_valid = false;
    free(fog_warp_x);
    free(fog_warp_z);
    free(fog_wisp);
    free(fog_pixels);
    fog_warp_x = NULL;
    fog_warp_z = NULL;
    fog_wisp = NULL;
    fog_pixels = NULL;
    fog_cache_valid = false;
    fog_has_hidden = false;
    if (static_castle_mesh.vaoId != 0) {
        UnloadMesh(static_castle_mesh);
        memset(&static_castle_mesh, 0, sizeof static_castle_mesh);
    }
    if (static_castle_mat_ready) {
        UnloadMaterial(static_castle_mat);
        memset(&static_castle_mat, 0, sizeof static_castle_mat);
        static_castle_mat_ready = false;
    }
    free(rec_tri_v);
    free(rec_tri_c);
    free(static_lines);
    rec_tri_v = NULL;
    rec_tri_c = NULL;
    rec_tri_n = rec_tri_cap = 0;
    static_lines = NULL;
    static_line_n = static_line_cap = 0;
    static_castle_valid = false;
    base_rad_valid = false;
}

/* ---------- 3D coordinates & 2D projection ---------- */

static float base_rad_3d(void)
{
    const Map *m = &g.s.map;
    if (m->n <= 1)
        return 0.50f;
    uint64_t sig = (uint64_t)m->n * 1099511628211ULL;
    for (int a = 0; a < m->n; a++) {
        uint64_t qx = (uint64_t)(int)floorf(m->x[a] * 1000.0f + 0.5f);
        uint64_t qy = (uint64_t)(int)floorf(m->y[a] * 1000.0f + 0.5f);
        sig ^= (qx << 16) ^ qy;
        sig *= 1099511628211ULL;
    }
    if (base_rad_valid && sig == base_rad_sig)
        return base_rad_cached;

    float min_d2 = 1e9f;
    for (int a = 0; a < m->n; a++) {
        float ax = (m->x[a] - 0.5f) * map_span();
        float az = (m->y[a] - 0.5f) * map_span();
        for (int b = a + 1; b < m->n; b++) {
            float bx = (m->x[b] - 0.5f) * map_span();
            float bz = (m->y[b] - 0.5f) * map_span();
            float dx = ax - bx, dz = az - bz;
            float d2 = dx * dx + dz * dz;
            if (d2 > 0.001f && d2 < min_d2)
                min_d2 = d2;
        }
    }
    float min_d = sqrtf(min_d2);
    float rad = min_d * (m->n > 14 ? 0.15f : 0.20f); /* leave airy open ground between castles on all maps */
    if (m->n > 14 && rad > 0.16f)
        rad = 0.16f;
    if (m->title[0] && rad > 0.15f)
        rad = 0.15f; /* named maps: slightly smaller castles, more open country between them */
    if (rad < 0.13f)
        rad = 0.13f;
    if (rad > 0.30f)
        rad = 0.30f;
    base_rad_sig = sig;
    base_rad_cached = rad;
    base_rad_valid = true;
    return rad;
}

static float castle_rad_3d(int r)
{
    float base = base_rad_3d();
    if (r >= 0 && r < g.s.map.n && g.s.map.type[r] == REGION_HQ)
        return base * 1.16f;
    if (r >= 0 && r < g.s.map.n && g.s.map.kind[r] == KIND_CITY)
        return base * 1.20f; /* 重鎮 (R2.12) reads a size bigger than an ordinary castle */
    return base;
}

/* Vertical scale for castle geometry so smaller castles on dense maps keep balanced proportions
 * and do not tower over and occlude neighbouring castles behind them. */
static float castle_y_scale(int r)
{
    float rad = castle_rad_3d(r);
    float ys = 0.50f + rad * 1.45f;
    if (ys < 0.65f)
        ys = 0.65f;
    if (ys > 1.0f)
        ys = 1.0f;
    return ys;
}

static float scale_castle_y(float y, float ys)
{
    if (y <= 0.025f)
        return y;
    return 0.025f + (y - 0.025f) * ys;
}

static Vector3 castle_pos_3d(int r, float y)
{
    if (r < 0 || r >= g.s.map.n)
        return (Vector3){0.0f, y, 0.0f};
    return (Vector3){
        (g.s.map.x[r] - 0.5f) * map_span(),
        y,
        (g.s.map.y[r] - 0.5f) * map_span(),
    };
}

static bool project_3d_vis(Vector3 p, Vector2 *out, float *out_depth)
{
    Camera3D cam = make_camera();
    Vector3 fwd = {cam.target.x - cam.position.x, cam.target.y - cam.position.y, cam.target.z - cam.position.z};
    float flen = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
    if (flen < 1e-5f)
        return false;
    Vector3 v = {p.x - cam.position.x, p.y - cam.position.y, p.z - cam.position.z};
    float depth = (v.x * fwd.x + v.y * fwd.y + v.z * fwd.z) / flen;
    if (out_depth)
        *out_depth = depth;
    if (depth <= 0.15f)
        return false;
    int mw = g.map.width > 1.0f ? (int)g.map.width : 1;
    int mh = g.map.height > 1.0f ? (int)g.map.height : 1;
    Vector2 s = GetWorldToScreenEx(p, cam, mw, mh);
    if (out)
        *out = (Vector2){g.map.x + s.x, g.map.y + s.y};
    return true;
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
    Vector3 center = castle_pos_3d(r, 0.28f);
    Vector2 c;
    if (!project_3d_vis(center, &c, NULL))
        return FS(16);
    float rad = castle_rad_3d(r);
    /* offset along camera's horizontal right vector so radius stays accurate at any yaw */
    Vector3 side = {
        center.x + cosf(cam_yaw) * rad,
        center.y,
        center.z - sinf(cam_yaw) * rad,
    };
    Vector2 edge = project_3d(side);
    float dx = edge.x - c.x, dy = edge.y - c.y;
    float pr = sqrtf(dx * dx + dy * dy);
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

bool cell_in_front(int r)
{
    if (r < 0 || r >= g.s.map.n)
        return false;
    return project_3d_vis(castle_pos_3d(r, 0.35f), NULL, NULL);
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
    float top_y = scale_castle_y(g.s.map.type[r] == REGION_HQ ? 1.66f : 1.06f, castle_y_scale(r));
    return project_3d(castle_pos_3d(r, top_y));
}

Rectangle cell_rect(int r)
{
    Vector2 c = cell_center(r);
    float rad = projected_rad(r);
    return (Rectangle){c.x - rad, c.y - rad, rad * 2, rad * 2};
}

/* The castle under the mouse. Castles are small on the big maps, so each one answers in a wide circle:
 * at least its own size, and out to just under half the way to its nearest neighbour on screen, so the
 * whole area around a castle picks it and the nearest castle wins. */
int cell_at(Vector2 p)
{
    if (!CheckCollisionPointRec(p, g.map) || g.s.map.n <= 0)
        return -1;
    int n = g.s.map.n;
    Vector2 c[MAX_R];
    bool on[MAX_R];
    for (int r = 0; r < n; r++)
        on[r] = project_3d_vis(castle_pos_3d(r, 0.35f), &c[r], NULL);
    int best = -1;
    float best_d2 = 1e9f;
    for (int r = 0; r < n; r++) {
        if (!on[r])
            continue;
        float nn2 = 1e12f; /* squared screen distance to the nearest other castle */
        for (int o = 0; o < n; o++) {
            if (o == r || !on[o])
                continue;
            float ox = c[o].x - c[r].x, oy = c[o].y - c[r].y;
            if (ox * ox + oy * oy < nn2)
                nn2 = ox * ox + oy * oy;
        }
        float hit = projected_rad(r) * 1.25f;
        float wide = fminf(sqrtf(nn2) * 0.48f, FS(140));
        if (wide > hit)
            hit = wide;
        float dx = p.x - c[r].x, dy = p.y - c[r].y;
        float d2 = dx * dx + dy * dy;
        if (d2 <= hit * hit && d2 < best_d2) {
            best_d2 = d2;
            best = r;
        }
    }
    return best;
}

bool can_send_to(int src, int r)
{
    if (src < 0 || r < 0 || src == r || g.s.me < 0)
        return false;
    return r < MAX_R && (engine_reach(&g.s.world, &g.s.map, g.s.me, src) >> r & 1u);
}

bool region_visible(int r) { return r >= 0 && r < g.s.map.n && g.v.visible[r]; }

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
    bool gf = theme_is_gufeng();
    float bob = fabsf(sinf(phase)) * 0.032f * sc;
    /* ground contact shadow (stays on surface) */
    DrawCylinderEx((Vector3){pos.x, pos.y + 0.012f, pos.z}, (Vector3){pos.x, pos.y + 0.014f, pos.z}, 0.14f * sc,
                   0.14f * sc, 10, Fade(gf ? C_TEXT : BLACK, gf ? 0.25f : 0.42f));

    rlPushMatrix();
    rlTranslatef(pos.x, pos.y + bob, pos.z);
    rlRotatef(yaw_deg, 0.0f, 1.0f, 0.0f);

    /* legs / lower skirt armor */
    Color skirt = gf ? (Color){68, 60, 52, 255} : (Color){38, 34, 30, 255};
    DrawCylinderEx((Vector3){0.0f, 0.0f, 0.0f}, (Vector3){0.0f, 0.12f * sc, 0.0f}, 0.095f * sc, 0.075f * sc, 8, skirt);
    /* armored torso */
    DrawCylinderEx((Vector3){0.0f, 0.12f * sc, 0.0f}, (Vector3){0.0f, 0.28f * sc, 0.0f}, 0.088f * sc, 0.078f * sc, 8,
                   faction);
    /* bronze belt & pauldrons */
    DrawCylinderEx((Vector3){0.0f, 0.125f * sc, 0.0f}, (Vector3){0.0f, 0.15f * sc, 0.0f}, 0.092f * sc, 0.092f * sc, 8,
                   C_BRONZE);
    DrawCubeV((Vector3){0.0f, 0.26f * sc, 0.0f}, (Vector3){0.20f * sc, 0.045f * sc, 0.09f * sc},
              ColorLerp(faction, C_BRONZE, 0.40f));

    /* head & Warring States helmet */
    DrawSphereEx((Vector3){0.0f, 0.33f * sc, 0.0f}, 0.062f * sc, 6, 8, (Color){224, 194, 162, 255});
    DrawCylinderEx((Vector3){0.0f, 0.35f * sc, 0.0f}, (Vector3){0.0f, 0.43f * sc, 0.0f}, 0.072f * sc, 0.018f * sc, 8,
                   ColorLerp(faction, C_BRONZE, 0.35f));

    if (bearer) {
        /* tall standard pole + double-sided fluttering triangular war banner */
        DrawCylinderEx((Vector3){0.11f * sc, 0.06f * sc, 0.02f * sc}, (Vector3){0.11f * sc, 0.64f * sc, 0.02f * sc},
                       0.013f * sc, 0.011f * sc, 6, C_BRONZE);
        DrawSphereEx((Vector3){0.11f * sc, 0.65f * sc, 0.02f * sc}, 0.024f * sc, 5, 6, C_GOLD);
        float flutter = sinf((float)g.now * 7.0f + phase) * 0.05f * sc;
        Vector3 f_top = {0.11f * sc, 0.61f * sc, 0.02f * sc};
        Vector3 f_bot = {0.11f * sc, 0.38f * sc, 0.02f * sc};
        Vector3 f_tip = {0.11f * sc + flutter, 0.48f * sc, -0.26f * sc};
        DrawTriangle3D(f_top, f_bot, f_tip, faction);
        DrawTriangle3D(f_top, f_tip, f_bot, faction);
    } else {
        /* bronze halberd angled forward (+Z) */
        DrawCylinderEx((Vector3){0.095f * sc, 0.14f * sc, -0.02f * sc}, (Vector3){0.095f * sc, 0.38f * sc, 0.24f * sc},
                       0.011f * sc, 0.009f * sc, 6, C_BRONZE);
        DrawCylinderEx((Vector3){0.095f * sc, 0.38f * sc, 0.24f * sc}, (Vector3){0.095f * sc, 0.43f * sc, 0.30f * sc},
                       0.018f * sc, 0.003f * sc, 6, C_GOLD);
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

/* ---------- faceted directional shading & Chinese architecture primitives ---------- */

static Color shade_face(Color base, Vector3 n)
{
    float len = sqrtf(n.x * n.x + n.y * n.y + n.z * n.z);
    if (len > 1e-5f) {
        n.x /= len;
        n.y /= len;
        n.z /= len;
    }
    bool gf = theme_is_gufeng();
    /* 1. warm key sun (upper-right-front) */
    float key = n.x * 0.44f + n.y * 0.80f + n.z * 0.40f;
    /* 2. cool sky/rim fill (upper-left-back) so shadow faces still show crisp relief */
    float rim = fmaxf(0.0f, -n.x * 0.55f + n.y * 0.45f - n.z * 0.40f);
    Color col = base;
    if (key >= 0.0f) {
        Color hi = gf ? (Color){255, 251, 238, 255} : (Color){255, 240, 206, 255};
        col = ColorLerp(col, hi, fminf(0.32f, key * 0.28f));
    } else {
        Color lo = gf ? (Color){46, 40, 36, 255} : (Color){8, 7, 6, 255};
        col = ColorLerp(col, lo, fminf(0.44f, -key * 0.40f));
    }
    if (rim > 0.0f) {
        Color sky = gf ? (Color){188, 204, 208, 255} : (Color){118, 134, 158, 255};
        col = ColorLerp(col, sky, rim * (gf ? 0.14f : 0.11f));
    }
    return col;
}

static Vector3 face_normal(Vector3 a, Vector3 b, Vector3 c)
{
    Vector3 u = {b.x - a.x, b.y - a.y, b.z - a.z};
    Vector3 v = {c.x - a.x, c.y - a.y, c.z - a.z};
    return (Vector3){
        u.y * v.z - u.z * v.y,
        u.z * v.x - u.x * v.z,
        u.x * v.y - u.y * v.x,
    };
}

/* ---------- static geometry recorder (falls back to immediate mode when not recording) ---------- */

static void rec_push_tri(Vector3 a, Vector3 b, Vector3 c, Color col)
{
    if (rec_tri_n + 3 > rec_tri_cap) {
        int ncap = rec_tri_cap ? rec_tri_cap * 2 : 32768;
        float *nv = realloc(rec_tri_v, (size_t)ncap * 3 * sizeof *nv);
        unsigned char *nc = realloc(rec_tri_c, (size_t)ncap * 4 * sizeof *nc);
        if (!nv || !nc) {
            if (nv)
                rec_tri_v = nv;
            if (nc)
                rec_tri_c = nc;
            return;
        }
        rec_tri_v = nv;
        rec_tri_c = nc;
        rec_tri_cap = ncap;
    }
    int i = rec_tri_n;
    float *vp = rec_tri_v + (size_t)i * 3;
    vp[0] = a.x;
    vp[1] = a.y;
    vp[2] = a.z;
    vp[3] = b.x;
    vp[4] = b.y;
    vp[5] = b.z;
    vp[6] = c.x;
    vp[7] = c.y;
    vp[8] = c.z;
    unsigned char *cp = rec_tri_c + (size_t)i * 4;
    for (int k = 0; k < 3; k++) {
        cp[k * 4 + 0] = col.r;
        cp[k * 4 + 1] = col.g;
        cp[k * 4 + 2] = col.b;
        cp[k * 4 + 3] = col.a;
    }
    rec_tri_n = i + 3;
}

static void g_tri(Vector3 a, Vector3 b, Vector3 c, Color col)
{
    if (geom_recording) {
        rec_push_tri(a, b, c, col);
        return;
    }
    DrawTriangle3D(a, b, c, col);
    DrawTriangle3D(c, b, a, col);
}

/* A quad whose colour runs from lo (a, b: the bottom edge) to hi (c, d: the top edge), for soft gradients
 * such as the shadow the eaves cast down a wall. Recorded per vertex; immediate mode draws both windings. */
static void g_quad_grad(Vector3 a, Vector3 b, Vector3 c, Vector3 d, Color lo, Color hi)
{
    if (geom_recording) {
        int base = rec_tri_n;
        rec_push_tri(a, b, c, lo);
        rec_push_tri(a, c, d, lo);
        if (rec_tri_n != base + 6)
            return;
        unsigned char *cp = rec_tri_c + (size_t)base * 4;
        const int top[6] = {0, 0, 1, 0, 1, 1}; /* a b c | a c d */
        for (int k = 0; k < 6; k++) {
            Color col = top[k] ? hi : lo;
            cp[k * 4 + 0] = col.r;
            cp[k * 4 + 1] = col.g;
            cp[k * 4 + 2] = col.b;
            cp[k * 4 + 3] = col.a;
        }
        return;
    }
    const Vector3 v[6] = {a, b, c, a, c, d};
    const int top[6] = {0, 0, 1, 0, 1, 1};
    rlBegin(RL_TRIANGLES);
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < 6; k++) {
            int j = pass ? 5 - k : k;
            Color col = top[j] ? hi : lo;
            rlColor4ub(col.r, col.g, col.b, col.a);
            rlVertex3f(v[j].x, v[j].y, v[j].z);
        }
    }
    rlEnd();
}

static void g_line(Vector3 a, Vector3 b, Color col)
{
    if (!geom_recording) {
        DrawLine3D(a, b, col);
        return;
    }
    if (static_line_n >= static_line_cap) {
        int ncap = static_line_cap ? static_line_cap * 2 : 8192;
        StaticLine *nl = realloc(static_lines, (size_t)ncap * sizeof *nl);
        if (!nl)
            return;
        static_lines = nl;
        static_line_cap = ncap;
    }
    static_lines[static_line_n++] = (StaticLine){a, b, col};
}

static void g_cube(Vector3 pos, Vector3 sz, Color col)
{
    if (!geom_recording) {
        DrawCubeV(pos, sz, col);
        return;
    }
    float hx = sz.x * 0.5f, hy = sz.y * 0.5f, hz = sz.z * 0.5f;
    Vector3 v0 = {pos.x - hx, pos.y - hy, pos.z + hz};
    Vector3 v1 = {pos.x + hx, pos.y - hy, pos.z + hz};
    Vector3 v2 = {pos.x + hx, pos.y + hy, pos.z + hz};
    Vector3 v3 = {pos.x - hx, pos.y + hy, pos.z + hz};
    Vector3 v4 = {pos.x - hx, pos.y - hy, pos.z - hz};
    Vector3 v5 = {pos.x + hx, pos.y - hy, pos.z - hz};
    Vector3 v6 = {pos.x + hx, pos.y + hy, pos.z - hz};
    Vector3 v7 = {pos.x - hx, pos.y + hy, pos.z - hz};
    rec_push_tri(v0, v1, v2, col);
    rec_push_tri(v0, v2, v3, col);
    rec_push_tri(v5, v4, v7, col);
    rec_push_tri(v5, v7, v6, col);
    rec_push_tri(v1, v5, v6, col);
    rec_push_tri(v1, v6, v2, col);
    rec_push_tri(v4, v0, v3, col);
    rec_push_tri(v4, v3, v7, col);
    rec_push_tri(v3, v2, v6, col);
    rec_push_tri(v3, v6, v7, col);
    rec_push_tri(v4, v5, v1, col);
    rec_push_tri(v4, v1, v0, col);
}

static void g_cyl(Vector3 start, Vector3 end, float r0, float r1, int sides, Color col)
{
    if (!geom_recording) {
        DrawCylinderEx(start, end, r0, r1, sides, col);
        return;
    }
    if (sides < 3)
        sides = 3;
    if (g.sw_renderer) {
        int max_s = (r0 > 0.20f || r1 > 0.20f) ? 8 : 4;
        if (sides > max_s)
            sides = max_s;
    }
    Vector3 d = {end.x - start.x, end.y - start.y, end.z - start.z};
    float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len < 1e-6f)
        return;
    Vector3 ax = {d.x / len, d.y / len, d.z / len};
    Vector3 ref = fabsf(ax.y) < 0.99f ? (Vector3){0.0f, 1.0f, 0.0f} : (Vector3){1.0f, 0.0f, 0.0f};
    Vector3 u = {
        ref.y * ax.z - ref.z * ax.y,
        ref.z * ax.x - ref.x * ax.z,
        ref.x * ax.y - ref.y * ax.x,
    };
    float ulen = sqrtf(u.x * u.x + u.y * u.y + u.z * u.z);
    if (ulen < 1e-6f)
        return;
    u.x /= ulen;
    u.y /= ulen;
    u.z /= ulen;
    Vector3 v = {
        ax.y * u.z - ax.z * u.y,
        ax.z * u.x - ax.x * u.z,
        ax.x * u.y - ax.y * u.x,
    };
    float step = 2.0f * CAM_PI / (float)sides;
    for (int s = 0; s < sides; s++) {
        float a0 = (float)s * step;
        float a1 = (float)(s + 1) * step;
        float c0 = cosf(a0), s0 = sinf(a0);
        float c1 = cosf(a1), s1 = sinf(a1);
        Vector3 n0 = {u.x * c0 + v.x * s0, u.y * c0 + v.y * s0, u.z * c0 + v.z * s0};
        Vector3 n1 = {u.x * c1 + v.x * s1, u.y * c1 + v.y * s1, u.z * c1 + v.z * s1};
        Vector3 p0 = {start.x + n0.x * r0, start.y + n0.y * r0, start.z + n0.z * r0};
        Vector3 p1 = {start.x + n1.x * r0, start.y + n1.y * r0, start.z + n1.z * r0};
        Vector3 q0 = {end.x + n0.x * r1, end.y + n0.y * r1, end.z + n0.z * r1};
        Vector3 q1 = {end.x + n1.x * r1, end.y + n1.y * r1, end.z + n1.z * r1};
        rec_push_tri(p0, p1, q1, col);
        rec_push_tri(p0, q1, q0, col);
        if (r0 > 1e-5f)
            rec_push_tri(start, p1, p0, col);
        if (r1 > 1e-5f)
            rec_push_tri(end, q0, q1, col);
    }
}

static void g_sphere(Vector3 center, float rad, Color col)
{
    const int rings = 4, slices = 6;
    if (!geom_recording) {
        DrawSphereEx(center, rad, rings, slices, col);
        return;
    }
    if (g.sw_renderer) {
        /* 8-triangle octahedron: identical to a sphere at 2-4px ornament size, 4.5x fewer tris */
        Vector3 px = {center.x + rad, center.y, center.z};
        Vector3 nx = {center.x - rad, center.y, center.z};
        Vector3 py = {center.x, center.y + rad, center.z};
        Vector3 ny = {center.x, center.y - rad, center.z};
        Vector3 pz = {center.x, center.y, center.z + rad};
        Vector3 nz = {center.x, center.y, center.z - rad};
        rec_push_tri(py, px, pz, col);
        rec_push_tri(py, pz, nx, col);
        rec_push_tri(py, nx, nz, col);
        rec_push_tri(py, nz, px, col);
        rec_push_tri(ny, pz, px, col);
        rec_push_tri(ny, nx, pz, col);
        rec_push_tri(ny, nz, nx, col);
        rec_push_tri(ny, px, nz, col);
        return;
    }
    for (int i = 0; i < rings; i++) {
        float phi0 = -0.5f * CAM_PI + (float)i / (float)rings * CAM_PI;
        float phi1 = -0.5f * CAM_PI + (float)(i + 1) / (float)rings * CAM_PI;
        float y0 = sinf(phi0) * rad, r0 = cosf(phi0) * rad;
        float y1 = sinf(phi1) * rad, r1 = cosf(phi1) * rad;
        for (int j = 0; j < slices; j++) {
            float th0 = (float)j / (float)slices * 2.0f * CAM_PI;
            float th1 = (float)(j + 1) / (float)slices * 2.0f * CAM_PI;
            float c0 = cosf(th0), s0 = sinf(th0);
            float c1 = cosf(th1), s1 = sinf(th1);
            Vector3 p00 = {center.x + c0 * r0, center.y + y0, center.z + s0 * r0};
            Vector3 p10 = {center.x + c1 * r0, center.y + y0, center.z + s1 * r0};
            Vector3 p01 = {center.x + c0 * r1, center.y + y1, center.z + s0 * r1};
            Vector3 p11 = {center.x + c1 * r1, center.y + y1, center.z + s1 * r1};
            if (i > 0)
                rec_push_tri(p00, p10, p11, col);
            if (i < rings - 1)
                rec_push_tri(p00, p11, p01, col);
        }
    }
}

static void draw_quad_lit(Vector3 a, Vector3 b, Vector3 c, Vector3 d, Color base, Color edge)
{
    Vector3 n = face_normal(a, b, c);
    Color col = shade_face(base, n);
    g_tri(a, b, c, col);
    g_tri(a, c, d, col);
    if (edge.a > 0) {
        g_line(a, b, edge);
        g_line(b, c, edge);
        g_line(c, d, edge);
        g_line(d, a, edge);
    }
}

static void draw_tri_lit(Vector3 a, Vector3 b, Vector3 c, Color base, Color edge)
{
    Vector3 n = face_normal(a, b, c);
    Color col = shade_face(base, n);
    g_tri(a, b, c, col);
    if (edge.a > 0) {
        g_line(a, b, edge);
        g_line(b, c, edge);
        g_line(c, a, edge);
    }
}

/* Tapered rectangular masonry platform / building block with facet shading and ink outlines. */
static void draw_frustum_box_3d(float cx, float cz, float y0, float hw0, float hd0, float y1, float hw1, float hd1,
                                Color wall_col, Color top_col, Color edge_col)
{
    Vector3 b0 = {cx - hw0, y0, cz + hd0}; /* front-left */
    Vector3 b1 = {cx + hw0, y0, cz + hd0}; /* front-right */
    Vector3 b2 = {cx + hw0, y0, cz - hd0}; /* back-right */
    Vector3 b3 = {cx - hw0, y0, cz - hd0}; /* back-left */

    Vector3 t0 = {cx - hw1, y1, cz + hd1};
    Vector3 t1 = {cx + hw1, y1, cz + hd1};
    Vector3 t2 = {cx + hw1, y1, cz - hd1};
    Vector3 t3 = {cx - hw1, y1, cz - hd1};

    draw_quad_lit(b0, b1, t1, t0, wall_col, edge_col); /* front (+Z) */
    draw_quad_lit(b1, b2, t2, t1, wall_col, edge_col); /* right (+X) */
    draw_quad_lit(b2, b3, t3, t2, wall_col, edge_col); /* back (-Z) */
    draw_quad_lit(b3, b0, t0, t3, wall_col, edge_col); /* left (-X) */
    draw_quad_lit(t0, t1, t2, t3, top_col, edge_col);  /* top (+Y) */
}

/* The shadow under deep eaves: on the four faces of a wall block drawn with draw_frustum_box_3d (same
 * arguments), a skin just off the face that darkens from nothing at ys to `amt` at the top y1. */
static void draw_wall_eave_shade_3d(float cx, float cz, float y0, float hw0, float hd0, float y1, float hw1, float hd1,
                                    float ys, Color wall_col, float amt)
{
    if (ys >= y1 || y1 <= y0)
        return;
    float t = (ys - y0) / (y1 - y0);
    float hws = hw0 + (hw1 - hw0) * t, hds = hd0 + (hd1 - hd0) * t;
    const float off = 0.0025f;
    Color dark = theme_is_gufeng() ? (Color){40, 26, 22, 255} : (Color){6, 4, 3, 255};
    for (int f = 0; f < 4; f++) {
        float sx = f == 1 ? 1.0f : f == 3 ? -1.0f : 0.0f; /* 0 front +Z, 1 right +X, 2 back -Z, 3 left -X */
        float sz = f == 0 ? 1.0f : f == 2 ? -1.0f : 0.0f;
        Vector3 a, b, c, d;
        if (sz != 0.0f) {
            a = (Vector3){cx - sz * (hws + off), ys, cz + sz * (hds + off)};
            b = (Vector3){cx + sz * (hws + off), ys, cz + sz * (hds + off)};
            c = (Vector3){cx + sz * (hw1 + off), y1, cz + sz * (hd1 + off)};
            d = (Vector3){cx - sz * (hw1 + off), y1, cz + sz * (hd1 + off)};
        } else {
            a = (Vector3){cx + sx * (hws + off), ys, cz + sx * (hds + off)};
            b = (Vector3){cx + sx * (hws + off), ys, cz - sx * (hds + off)};
            c = (Vector3){cx + sx * (hw1 + off), y1, cz - sx * (hd1 + off)};
            d = (Vector3){cx + sx * (hw1 + off), y1, cz + sx * (hd1 + off)};
        }
        Color lo = shade_face(wall_col, face_normal(a, b, c));
        g_quad_grad(a, b, c, d, lo, ColorLerp(lo, dark, amt));
    }
}

/* The dark mass inside a roof, between its eave plate and the mid-slope ring: four upright sides and a lid,
 * unlit. The plate under the eaves is flat while the eave corners turn up, so a low view along a diagonal
 * looks in between them; without this the roof is hollow there and shows the sky through the far corner. */
static void draw_roof_core_3d(float cx, float cz, float ylo, float yhi, float hw, float hd, Color col)
{
    Vector3 b[4] = {{cx - hw, ylo, cz + hd}, {cx + hw, ylo, cz + hd}, {cx + hw, ylo, cz - hd}, {cx - hw, ylo, cz - hd}};
    Vector3 t[4] = {{cx - hw, yhi, cz + hd}, {cx + hw, yhi, cz + hd}, {cx + hw, yhi, cz - hd}, {cx - hw, yhi, cz - hd}};
    for (int k = 0; k < 4; k++) {
        int k1 = (k + 1) % 4;
        g_tri(b[k], b[k1], t[k1], col);
        g_tri(b[k], t[k1], t[k], col);
    }
    g_tri(t[0], t[1], t[2], col);
    g_tri(t[0], t[2], t[3], col);
}

/* Curved Chinese roof (Wudian hipped or Xieshan hip-and-gable) with upturned flying eaves,
 * 3D cylindrical tile ribs, eave-end Wa-dang medallions, gable bargeboards (Bo-feng-ban),
 * 3-beast ridge procession, Chiwen dragon finials & corner wind bells. */
static void draw_swept_roof_3d(float cx, float cz, float y0, float hw0, float hd0, float y1, float rw, float rd,
                               float lift, Color tile_col, Color ridge_col, Color edge_col, int ribs, bool xieshan,
                               bool detail, bool top_roof)
{
    /* dark bracket shade under the eaves (the closed ceiling drawn with the soffit below) */
    Color under = ColorLerp(tile_col, (Color){18, 14, 12, 255}, 0.62f);

    /* projecting wooden rafter tails (Fei-chuan) tucked under the eave rim */
    if (detail) {
        Color rafter_c = ColorLerp(ridge_col, (Color){92, 52, 34, 255}, 0.68f);
        float rf_r = fmaxf(0.0045f, hw0 * 0.011f);
        int nr_x = (ribs > 0 ? ribs * 2 + 2 : 6);
        int nr_z = (ribs > 0 ? ribs * 2 : 5);
        for (int i = 0; i < nr_x; i++) {
            float t = ((float)i + 0.5f) / (float)nr_x * 2.0f - 1.0f;
            float u = fabsf(t);
            float ey = y0 + lift * u * u;
            float rx = cx + t * hw0 * 0.91f;
            for (int sz = -1; sz <= 1; sz += 2) {
                Vector3 r_in = {rx, ey - 0.014f, cz + (float)sz * hd0 * 0.85f};
                Vector3 r_out = {rx, ey - 0.004f, cz + (float)sz * hd0 * (0.94f + 0.03f * u)};
                g_cyl(r_in, r_out, rf_r, rf_r * 0.85f, 4, rafter_c);
            }
        }
        for (int i = 0; i < nr_z; i++) {
            float t = ((float)i + 0.5f) / (float)nr_z * 2.0f - 1.0f;
            float u = fabsf(t);
            float ey = y0 + lift * u * u;
            float rz = cz + t * hd0 * 0.91f;
            for (int sx = -1; sx <= 1; sx += 2) {
                Vector3 r_in = {cx + (float)sx * hw0 * 0.85f, ey - 0.014f, rz};
                Vector3 r_out = {cx + (float)sx * hw0 * (0.94f + 0.03f * u), ey - 0.004f, rz};
                g_cyl(r_in, r_out, rf_r, rf_r * 0.85f, 4, rafter_c);
            }
        }
    }

    /* lower flared eave corners (upturned by `lift`) */
    Vector3 e0 = {cx - hw0, y0 + lift, cz + hd0};
    Vector3 e1 = {cx + hw0, y0 + lift, cz + hd0};
    Vector3 e2 = {cx + hw0, y0 + lift, cz - hd0};
    Vector3 e3 = {cx - hw0, y0 + lift, cz - hd0};

    /* mid-slope concave curve ring (authentic Juzhe sagged roof curve) */
    float ym = y0 + (y1 - y0) * 0.42f;
    float hwm = rw + (hw0 - rw) * 0.56f;
    float hdm = rd + (hd0 - rd) * 0.56f;
    Vector3 m0 = {cx - hwm, ym, cz + hdm};
    Vector3 m1 = {cx + hwm, ym, cz + hdm};
    Vector3 m2 = {cx + hwm, ym, cz - hdm};
    Vector3 m3 = {cx - hwm, ym, cz - hdm};

    /* top ridge plateau */
    Vector3 r0 = {cx - rw, y1, cz + rd};
    Vector3 r1 = {cx + rw, y1, cz + rd};
    Vector3 r2 = {cx + rw, y1, cz - rd};
    Vector3 r3 = {cx - rw, y1, cz - rd};

    /* mid-edge sag points so eaves curve gracefully upward at the four corners */
    Vector3 ef = {cx, y0, cz + hd0 * 0.96f};
    Vector3 er = {cx + hw0 * 0.96f, y0, cz};
    Vector3 eb = {cx, y0, cz - hd0 * 0.96f};
    Vector3 el = {cx - hw0 * 0.96f, y0, cz};

    Vector3 mf = {cx, ym, cz + hdm};
    Vector3 mr = {cx + hwm, ym, cz};
    Vector3 mb = {cx, ym, cz - hdm};
    Vector3 ml = {cx - hwm, ym, cz};

    Color no_edge = {0, 0, 0, 0};

    /* lower swept eaves (split at mid-edge for upturned corner wings) */
    draw_quad_lit(e0, ef, mf, m0, tile_col, no_edge);
    draw_quad_lit(ef, e1, m1, mf, tile_col, no_edge);
    draw_quad_lit(e1, er, mr, m1, tile_col, no_edge);
    draw_quad_lit(er, e2, m2, mr, tile_col, no_edge);
    draw_quad_lit(e2, eb, mb, m2, tile_col, no_edge);
    draw_quad_lit(eb, e3, m3, mb, tile_col, no_edge);
    draw_quad_lit(e3, el, ml, m3, tile_col, no_edge);
    draw_quad_lit(el, e0, m0, ml, tile_col, no_edge);

    /* dark eave soffit: the same eight panels a hair lower, unlit. The mesh has no back-face culling, so
     * without it the underside of the eaves shows the sunlit tile colour; from above the tiles hide it,
     * from below it reads as the shadowed overhang and the eave gains a visible thickness. */
    {
        float sd = fmaxf(0.004f, (y1 - y0) * 0.035f);
        Color soffit = ColorLerp(tile_col, theme_is_gufeng() ? (Color){38, 30, 26, 255} : (Color){8, 6, 5, 255},
                                 0.62f);
        Vector3 ring_e[8] = {e0, ef, e1, er, e2, eb, e3, el};
        Vector3 ring_m[8] = {m0, mf, m1, mr, m2, mb, m3, ml};
        for (int k = 0; k < 8; k++) {
            int k1 = (k + 1) % 8;
            Vector3 a = ring_e[k], b = ring_e[k1], cc = ring_m[k1], d = ring_m[k];
            a.y -= sd;
            b.y -= sd;
            cc.y -= sd;
            d.y -= sd;
            g_tri(a, b, cc, soffit);
            g_tri(a, cc, d, soffit);
        }
        /* closed core up to just under the mid ring (the Xieshan gable shelf sits exactly at ym); its lid also
         * shuts the slit along the ridge, where the front and back upper slopes stop rd short of meeting */
        draw_roof_core_3d(cx, cz, y0 - 0.004f, ym - sd * 0.5f, hwm * 0.98f, hdm * 0.98f, soffit);
        /* eave ceiling: from the soffit's outer rim in to the bottom of the core, so the space between soffit
         * and core is shut. A flat plate here left a slot under each upturned corner (the rim rises by `lift`
         * there), and looking up under a corner showed the sky straight through the roof. */
        float hwc = hwm * 0.98f, hdc = hdm * 0.98f, yc = y0 - 0.004f;
        Vector3 ring_c[8] = {{cx - hwc, yc, cz + hdc}, {cx, yc, cz + hdc}, {cx + hwc, yc, cz + hdc},
                             {cx + hwc, yc, cz},       {cx + hwc, yc, cz - hdc}, {cx, yc, cz - hdc},
                             {cx - hwc, yc, cz - hdc}, {cx - hwc, yc, cz}};
        for (int k = 0; k < 8; k++) {
            int k1 = (k + 1) % 8;
            Vector3 a = ring_e[k], b = ring_e[k1];
            a.y -= sd;
            b.y -= sd;
            g_tri(a, b, ring_c[k1], under);
            g_tri(a, ring_c[k1], ring_c[k], under);
        }
    }

    /* upper steeper roof slopes */
    draw_quad_lit(m0, m1, r1, r0, tile_col, no_edge);
    draw_quad_lit(m2, m3, r3, r2, tile_col, no_edge);
    if (xieshan && rw > 0.04f) {
        /* Xieshan (hip-and-gable): recessed white plaster gable triangles + carved lattice + vermilion bargeboards + Xuan-yu */
        float gx = rw * 0.98f;
        Color gable_bg = theme_is_gufeng() ? (Color){242, 234, 218, 255} : (Color){186, 172, 148, 255};
        Color barge = ColorLerp(C_SEAL, ridge_col, 0.22f);
        for (int sx = -1; sx <= 1; sx += 2) {
            float x_wall = cx + (float)sx * gx;
            Vector3 g_peak = {x_wall, y1, cz};
            Vector3 g_fl = {x_wall, ym, cz + hdm};
            Vector3 g_bl = {x_wall, ym, cz - hdm};
            /* triangular recessed Shan-hua wall */
            draw_tri_lit(g_fl, g_bl, g_peak, gable_bg, edge_col);
            /* seal triangular gaps between front/back roof slopes and the gable eaves */
            Vector3 sm0 = sx > 0 ? m1 : m3;
            Vector3 sm1 = sx > 0 ? m2 : m0;
            Vector3 sr0 = sx > 0 ? r1 : r3;
            Vector3 sr1 = sx > 0 ? r2 : r0;
            Vector3 sg0 = sx > 0 ? g_fl : g_bl;
            Vector3 sg1 = sx > 0 ? g_bl : g_fl;
            draw_tri_lit(sm0, sr0, sg0, tile_col, no_edge);
            draw_tri_lit(sm1, sg1, sr1, tile_col, no_edge);
            draw_quad_lit(sm0, sm1, sg1, sg0, tile_col, no_edge);
            if (detail) {
                /* vertical Shan-hua timber lattice struts on the white plaster gable */
                float l_off = (float)sx * 0.004f;
                for (int gi = -1; gi <= 1; gi++) {
                    float gz_t = cz + (float)gi * hdm * 0.34f;
                    float g_top_y = y1 - 0.004f - fabsf((float)gi) * (y1 - ym) * 0.38f;
                    g_line((Vector3){x_wall + l_off, ym + 0.004f, gz_t},
                           (Vector3){x_wall + l_off, g_top_y, gz_t}, barge);
                }
            }
            /* outer timber bargeboards (Bo-feng-ban) */
            float bt = fmaxf(0.012f, hw0 * 0.030f);
            Vector3 bf0 = {x_wall + (float)sx * 0.012f, ym - 0.006f, cz + hdm * 0.98f};
            Vector3 bf1 = {x_wall + (float)sx * 0.012f, ym - 0.006f, cz - hdm * 0.98f};
            Vector3 bpk = {x_wall + (float)sx * 0.014f, y1 + 0.008f, cz};
            g_cyl(bf0, bpk, bt, bt, 4, barge);
            g_cyl(bf1, bpk, bt, bt, 4, barge);
            /* hanging two-tier golden Xuan-yu pendant ornament at gable apex */
            float xy_len = (y1 - ym) * 0.48f;
            g_cyl((Vector3){bpk.x, bpk.y - 0.008f, cz}, (Vector3){bpk.x, bpk.y - xy_len * 0.65f, cz},
                  bt * 0.78f, bt * 0.45f, 5, ridge_col);
            g_sphere((Vector3){bpk.x, bpk.y - xy_len * 0.68f, cz}, bt * 0.62f, ridge_col);
            g_cyl((Vector3){bpk.x, bpk.y - xy_len * 0.72f, cz}, (Vector3){bpk.x, bpk.y - xy_len, cz},
                  bt * 0.42f, bt * 0.16f, 4, ridge_col);
        }
    } else {
        draw_quad_lit(m1, m2, r2, r1, tile_col, no_edge);
        draw_quad_lit(m3, m0, r0, r3, tile_col, no_edge);
    }

    /* 3D cylindrical tile ribs (Tong-wa) + gilded eave-end Wa-dang medallions */
    if (ribs > 0) {
        int eff_ribs = detail ? (ribs * 2 + 1) : ribs;
        Color rib_hi = ColorLerp(tile_col, ridge_col, 0.24f);
        Color rib_ln = Fade(edge_col, 0.52f);
        float w_r = fmaxf(0.005f, hw0 * 0.0125f);
        for (int i = 1; i <= eff_ribs; i++) {
            float t = (float)i / (float)(eff_ribs + 1);
            float u = fabsf(t - 0.5f) * 2.0f;
            float ey = y0 + lift * u * u;
            float x_bot = cx + (t * 2.0f - 1.0f) * hw0;
            float x_mid = cx + (t * 2.0f - 1.0f) * hwm;
            float x_top = cx + (t * 2.0f - 1.0f) * rw;
            float z_eave = hd0 * (0.96f + 0.04f * u);
            for (int sz = -1; sz <= 1; sz += 2) {
                float y_off = 0.006f + w_r * 0.75f;
                Vector3 p_bot = {x_bot, ey + y_off, cz + (float)sz * z_eave};
                Vector3 p_mid = {x_mid, ym + y_off, cz + (float)sz * hdm};
                Vector3 p_top = {x_top, y1 + y_off * 0.8f, cz + (float)sz * rd};
                if (detail) {
                    g_cyl(p_bot, p_mid, w_r, w_r * 0.9f, 5, rib_hi);
                    g_cyl(p_mid, p_top, w_r * 0.9f, w_r * 0.8f, 5, rib_hi);
                    /* disc-shaped Wa-dang medallion facing outward at the eave edge */
                    Vector3 wd_in = {p_bot.x, p_bot.y - 0.003f, p_bot.z};
                    Vector3 wd_out = {p_bot.x, p_bot.y - 0.005f, p_bot.z + (float)sz * w_r * 1.35f};
                    g_cyl(wd_in, wd_out, w_r * 1.45f, w_r * 1.35f, 6, ridge_col);
                } else {
                    g_line(p_bot, p_mid, rib_ln);
                    g_line(p_mid, p_top, rib_ln);
                }
            }
        }
        int sribs = detail ? (eff_ribs > 3 ? eff_ribs - 2 : 3) : (ribs > 2 ? ribs - 2 : 2);
        for (int i = 1; i <= sribs; i++) {
            float t = (float)i / (float)(sribs + 1);
            float u = fabsf(t - 0.5f) * 2.0f;
            float ey = y0 + lift * u * u;
            float z_bot = cz + (t * 2.0f - 1.0f) * hd0;
            float z_mid = cz + (t * 2.0f - 1.0f) * hdm;
            float z_top = cz + (t * 2.0f - 1.0f) * rd;
            float x_eave = hw0 * (0.96f + 0.04f * u);
            for (int sx = -1; sx <= 1; sx += 2) {
                float y_off = 0.006f + w_r * 0.75f;
                Vector3 s_bot = {cx + (float)sx * x_eave, ey + y_off, z_bot};
                Vector3 s_mid = {cx + (float)sx * hwm, ym + y_off, z_mid};
                if (detail) {
                    g_cyl(s_bot, s_mid, w_r * 0.9f, w_r * 0.8f, 5, rib_hi);
                    Vector3 wd_out = {s_bot.x + (float)sx * w_r * 1.30f, s_bot.y - 0.005f, s_bot.z};
                    g_cyl(s_bot, wd_out, w_r * 1.35f, w_r * 1.25f, 6, ridge_col);
                    if (!xieshan) {
                        Vector3 s_top = {cx + (float)sx * rw, y1 + y_off * 0.8f, z_top};
                        g_cyl(s_mid, s_top, w_r * 0.8f, w_r * 0.7f, 5, rib_hi);
                    }
                } else {
                    g_line(s_bot, s_mid, rib_ln);
                    if (!xieshan) {
                        Vector3 s_top = {cx + (float)sx * rw, y1 + y_off * 0.8f, z_top};
                        g_line(s_mid, s_top, rib_ln);
                    }
                }
            }
        }
    }

    /* outer eave edge ink trim */
    if (edge_col.a > 0) {
        g_line(e0, ef, edge_col);
        g_line(ef, e1, edge_col);
        g_line(e1, er, edge_col);
        g_line(er, e2, edge_col);
        g_line(e2, eb, edge_col);
        g_line(eb, e3, edge_col);
        g_line(e3, el, edge_col);
        g_line(el, e0, edge_col);
    }

    /* 4 sweeping hip ridges (Chui-ji) + Immortal & Beast procession (Xian-ren Zou-shou) + corner wind bells */
    float rth = fmaxf(0.013f, hw0 * 0.036f);
    Vector3 ec[4] = {e0, e1, e2, e3};
    Vector3 mc[4] = {m0, m1, m2, m3};
    Vector3 rc[4] = {r0, r1, r2, r3};
    for (int k = 0; k < 4; k++) {
        g_cyl(ec[k], mc[k], rth * 1.08f, rth * 0.90f, 5, ridge_col);
        if (!xieshan)
            g_cyl(mc[k], rc[k], rth * 0.90f, rth * 0.85f, 5, ridge_col);
        /* Immortal riding phoenix at tip + descending guardian beasts along the corner ridge */
        int n_beasts = detail ? 4 : 2;
        for (int b = 0; b < n_beasts; b++) {
            float bt = 0.08f + (float)b * 0.145f;
            float sc_b = 1.05f - (float)b * 0.14f;
            Vector3 bp = {
                ec[k].x + (mc[k].x - ec[k].x) * bt,
                ec[k].y + (mc[k].y - ec[k].y) * bt + rth * 0.75f,
                ec[k].z + (mc[k].z - ec[k].z) * bt,
            };
            float bh = (b == 0 ? 1.85f : 1.30f) * rth * sc_b;
            g_cyl(bp, (Vector3){bp.x, bp.y + bh, bp.z}, rth * 0.82f * sc_b, rth * 0.35f * sc_b, 4, ridge_col);
            g_sphere((Vector3){bp.x, bp.y + bh, bp.z}, rth * 0.52f * sc_b, ridge_col);
        }
        /* tiny bronze wind-bell (Feng-duo) hanging from upturned corner tip */
        Vector3 bell_top = {ec[k].x, ec[k].y - 0.004f, ec[k].z};
        Vector3 bell_bot = {ec[k].x, ec[k].y - rth * 2.4f, ec[k].z};
        g_cyl(bell_top, bell_bot, rth * 0.24f, rth * 0.72f, 5, ridge_col);
        g_sphere((Vector3){ec[k].x, bell_bot.y - rth * 0.2f, ec[k].z}, rth * 0.28f, ridge_col);
    }

    /* main horizontal ridge beam (Zheng-ji) + openwork filigree crest + sculpted Chiwen dragon finials */
    if (top_roof && rw > 0.02f) {
        Vector3 rl = {cx - rw, y1 + rth * 0.45f, cz};
        Vector3 rr = {cx + rw, y1 + rth * 0.45f, cz};
        g_cyl(rl, rr, rth * 1.22f, rth * 1.22f, 6, ridge_col);
        if (detail) {
            /* raised openwork filigree crest bar + vertical lattice studs along main ridge */
            float cy_crest = rl.y + rth * 1.22f;
            g_cyl((Vector3){rl.x + rth, cy_crest, cz}, (Vector3){rr.x - rth, cy_crest, cz}, rth * 0.42f,
                  rth * 0.42f, 4, ridge_col);
            int n_posts = (int)fmaxf(3.0f, floorf((rw * 2.0f) / (rth * 4.5f)));
            for (int p = 0; p < n_posts; p++) {
                float px = (rl.x + rth * 1.6f) + ((float)p + 0.5f) / (float)n_posts * ((rr.x - rl.x) - rth * 3.2f);
                g_cyl((Vector3){px, rl.y + rth * 0.5f, cz}, (Vector3){px, cy_crest, cz}, rth * 0.28f,
                      rth * 0.28f, 4, ridge_col);
            }
        }
        /* multi-segment curved Chiwen dragon-tail finials at both ends */
        for (int sx = -1; sx <= 1; sx += 2) {
            Vector3 base_pt = sx < 0 ? rl : rr;
            float dir = (float)sx;
            Vector3 c1 = {base_pt.x + dir * rth * 0.75f, base_pt.y + rth * 1.9f, cz};
            Vector3 c2 = {base_pt.x - dir * rth * 0.15f, base_pt.y + rth * 3.1f, cz};
            Vector3 c3 = {base_pt.x + dir * rth * 0.55f, base_pt.y + rth * 3.9f, cz};
            g_cyl(base_pt, c1, rth * 1.15f, rth * 0.85f, 5, ridge_col);
            g_cyl(c1, c2, rth * 0.82f, rth * 0.52f, 5, ridge_col);
            g_cyl(c2, c3, rth * 0.48f, rth * 0.18f, 5, ridge_col);
            g_sphere(c1, rth * 0.75f, ridge_col);
        }
    }
}

/* Ornamental gnarled Chinese pine tree (Penjing / courtyard pine) with layered ink-green foliage pads. */
static void draw_pine_tree_3d(Vector3 base, float sc, bool vis)
{
    Color trunk = vis ? (Color){92, 62, 42, 255} : (Color){112, 104, 94, 255};
    Color leaf1 = vis ? (theme_is_gufeng() ? (Color){44, 92, 62, 255} : (Color){36, 78, 52, 255})
                      : (Color){108, 118, 108, 255};
    Color leaf2 = ColorLerp(leaf1, theme_is_gufeng() ? (Color){124, 162, 118, 255} : (Color){82, 134, 92, 255}, 0.38f);
    Vector3 mid = {base.x + 0.018f * sc, base.y + 0.075f * sc, base.z - 0.008f * sc};
    Vector3 top = {base.x - 0.010f * sc, base.y + 0.145f * sc, base.z + 0.006f * sc};
    g_cyl(base, mid, 0.016f * sc, 0.011f * sc, 5, trunk);
    g_cyl(mid, top, 0.011f * sc, 0.006f * sc, 5, trunk);
    /* three flat layered cloud-like pine foliage pads */
    g_cyl((Vector3){mid.x + 0.025f * sc, mid.y + 0.01f * sc, mid.z},
          (Vector3){mid.x + 0.025f * sc, mid.y + 0.036f * sc, mid.z}, 0.068f * sc, 0.034f * sc, 7, leaf1);
    g_cyl((Vector3){top.x - 0.022f * sc, top.y - 0.018f * sc, top.z + 0.012f * sc},
          (Vector3){top.x - 0.022f * sc, top.y + 0.008f * sc, top.z + 0.012f * sc}, 0.058f * sc, 0.028f * sc,
          7, leaf2);
    g_cyl((Vector3){top.x, top.y + 0.005f * sc, top.z}, (Vector3){top.x, top.y + 0.032f * sc, top.z},
          0.048f * sc, 0.014f * sc, 7, leaf2);
}

/* True multi-voussoir semicircular Chinese arched stone gate opening (+Z face). */
static void draw_stone_arch_gate_3d(float cx, float cz, float y0, float gw, float gh, Color void_c, Color arch_c,
                                    Color door_c, Color gold_c, Color edge_c, bool vis)
{
    float arch_y = y0 + gh * 0.58f;
    float arch_r = gw * 0.96f;
    Color arch_alt = ColorLerp(arch_c, edge_c, 0.22f);

    /* stone door jamb piers & threshold sill */
    draw_frustum_box_3d(cx, cz + 0.015f, y0, gw * 1.18f, 0.044f, y0 + 0.020f, gw * 1.18f, 0.044f, arch_c, arch_c,
                        edge_c);
    for (int sx = -1; sx <= 1; sx += 2) {
        float px = cx + (float)sx * gw * 1.09f;
        draw_frustum_box_3d(px, cz + 0.020f, y0, gw * 0.14f, 0.030f, arch_y + 0.006f, gw * 0.14f, 0.030f, arch_alt,
                            arch_c, edge_c);
        /* carved gate drum-stone (Bao-gu-shi) flanking the entrance */
        draw_frustum_box_3d(px + (float)sx * gw * 0.08f, cz + 0.056f, y0, gw * 0.11f, 0.020f, y0 + gh * 0.13f,
                            gw * 0.10f, 0.018f, arch_c, arch_c, edge_c);
        g_sphere((Vector3){px + (float)sx * gw * 0.08f, y0 + gh * 0.17f, cz + 0.056f}, gw * 0.095f, arch_c);
    }

    /* rectangular lower opening + arched dark upper recess */
    draw_frustum_box_3d(cx, cz - 0.004f, y0, gw * 1.02f, 0.036f, arch_y + 0.005f, gw * 1.02f, 0.036f, void_c, void_c,
                        (Color){0, 0, 0, 0});
    const int segs = g.sw_renderer ? 5 : 7;
    Color arch_edge = g.sw_renderer ? (Color){0, 0, 0, 0} : edge_c;
    for (int i = 0; i < segs; i++) {
        float a0 = (float)i / (float)segs * 3.1415926f;
        float a1 = (float)(i + 1) / (float)segs * 3.1415926f;
        Vector3 v0 = {cx + cosf(a0) * arch_r, arch_y + sinf(a0) * arch_r * 0.72f, cz + 0.033f};
        Vector3 v1 = {cx + cosf(a1) * arch_r, arch_y + sinf(a1) * arch_r * 0.72f, cz + 0.033f};
        Vector3 vc = {cx, arch_y, cz + 0.033f};
        g_tri(vc, v0, v1, void_c);
        /* alternating carved wedge voussoir arch stones + raised central keystone */
        bool is_key = (i == segs / 2);
        float r_out = arch_r * (is_key ? 1.32f : 1.24f);
        float z_out = cz + (is_key ? 0.050f : 0.044f);
        Vector3 o0 = {cx + cosf(a0) * r_out, arch_y + sinf(a0) * r_out * 0.74f, z_out};
        Vector3 o1 = {cx + cosf(a1) * r_out, arch_y + sinf(a1) * r_out * 0.74f, z_out};
        draw_quad_lit(v0, o0, o1, v1, (i % 2 == 0) ? arch_c : arch_alt, arch_edge);
    }
    /* studded vermilion timber double doors recessed inside the arch */
    draw_frustum_box_3d(cx, cz + 0.010f, y0 + 0.018f, gw * 0.84f, 0.025f, arch_y + arch_r * 0.46f, gw * 0.76f, 0.022f,
                        door_c, door_c, arch_edge);
    g_line((Vector3){cx, y0 + 0.020f, cz + 0.038f}, (Vector3){cx, arch_y + arch_r * 0.45f, cz + 0.036f}, void_c);
    if (vis && !g.sw_renderer) {
        for (int sx = -1; sx <= 1; sx += 2) {
            /* 3x2 golden door studs + ring knocker */
            for (int row = 0; row < 3; row++) {
                for (int col = 0; col < 2; col++) {
                    Vector3 st = {cx + (float)sx * gw * (0.24f + (float)col * 0.28f),
                                  y0 + gh * (0.20f + (float)row * 0.16f), cz + 0.040f};
                    g_sphere(st, gw * 0.055f, gold_c);
                }
            }
            g_sphere((Vector3){cx + (float)sx * gw * 0.14f, y0 + gh * 0.42f, cz + 0.044f}, gw * 0.085f, gold_c);
        }
    }
}

/* Animated water shimmer lines for an imperial moat (drawn dynamically each frame). */
static void draw_moat_shimmer_3d(float cx, float cz, float hw, bool vis)
{
    if (!vis)
        return;
    bool gf = theme_is_gufeng();
    Color ripple = Fade(gf ? (Color){232, 244, 238, 255} : (Color){126, 198, 212, 255}, 0.45f);
    float m_in = hw * 1.13f;
    float m_out = hw * 1.32f;
    float woff = sinf((float)g.now * 2.2f + cx + cz) * 0.04f;
    float mid_m = (m_in + m_out) * 0.5f;
    DrawLine3D((Vector3){cx - hw * 0.8f + woff, 0.025f, cz - mid_m},
               (Vector3){cx + hw * 0.6f + woff, 0.025f, cz - mid_m}, ripple);
    DrawLine3D((Vector3){cx - mid_m, 0.025f, cz - hw * 0.7f - woff},
               (Vector3){cx - mid_m, 0.025f, cz + hw * 0.7f - woff}, ripple);
    DrawLine3D((Vector3){cx + mid_m, 0.025f, cz - hw * 0.7f + woff},
               (Vector3){cx + mid_m, 0.025f, cz + hw * 0.7f + woff}, ripple);
}

/* Imperial jade-water moat & arched white-marble Golden Water Bridge (Jin-shui-qiao). */
static void draw_moat_and_bridge_3d(float cx, float cz, float hw, float sw, bool vis, Color marble, Color gold_c,
                                    Color edge_c)
{
    bool gf = theme_is_gufeng();
    Color bank = gf ? (vis ? (Color){166, 156, 138, 255} : (Color){160, 154, 144, 255})
                    : (vis ? (Color){62, 54, 44, 255} : (Color){32, 28, 24, 255});
    Color water = gf ? (vis ? (Color){96, 154, 146, 215} : (Color){142, 160, 156, 165})
                     : (vis ? (Color){26, 68, 84, 220} : (Color){18, 36, 44, 170});

    float m_in = hw * 1.13f;
    float m_out = hw * 1.32f;
    /* recessed stone outer curb + jade water channel along all 4 sides */
    draw_frustum_box_3d(cx, cz, 0.004f, m_out + 0.03f, m_out + 0.03f, 0.018f, m_out + 0.025f, m_out + 0.025f, bank,
                        bank, edge_c);
    draw_frustum_box_3d(cx, cz, 0.015f, m_out, m_out, 0.022f, m_out, m_out, water, water, (Color){0, 0, 0, 0});

    /* multi-segment arched white-marble Golden Water Bridge crossing the front (+Z) moat */
    float bz0 = cz + m_in - 0.02f;
    float bz1 = cz + m_out + 0.05f;
    float bw = sw * 1.05f;
    float peak_h = 0.068f;
    const int bsegs = 4;
    float py[5], pz[5];
    for (int i = 0; i <= bsegs; i++) {
        float t = (float)i / (float)bsegs; /* 0 = outer (bz1), 1 = inner (bz0) */
        pz[i] = bz1 + (bz0 - bz1) * t;
        py[i] = 0.024f + 0.006f * t + sinf(t * 3.1415926f) * peak_h;
    }
    for (int i = 0; i < bsegs; i++) {
        draw_quad_lit((Vector3){cx - bw, py[i], pz[i]}, (Vector3){cx + bw, py[i], pz[i]},
                      (Vector3){cx + bw, py[i + 1], pz[i + 1]}, (Vector3){cx - bw, py[i + 1], pz[i + 1]}, marble,
                      edge_c);
        /* carved stone step tread line across the bridge deck */
        float tm = 0.5f;
        float zm = pz[i] + (pz[i + 1] - pz[i]) * tm;
        float ym = py[i] + (py[i + 1] - py[i]) * tm + 0.002f;
        g_line((Vector3){cx - bw * 0.92f, ym, zm}, (Vector3){cx + bw * 0.92f, ym, zm}, edge_c);
    }
    /* side bridge spandrels + arched marble bridge rails & 5 carved finial posts per side */
    for (int sx = -1; sx <= 1; sx += 2) {
        float bx = cx + (float)sx * bw;
        for (int i = 0; i < bsegs; i++) {
            Vector3 p0 = {bx, py[i], pz[i]};
            Vector3 p1 = {bx, py[i + 1], pz[i + 1]};
            Vector3 b0 = {bx, 0.018f, pz[i]};
            Vector3 b1 = {bx, 0.018f, pz[i + 1]};
            draw_quad_lit(b0, b1, p1, p0, bank, (Color){0, 0, 0, 0});
            /* arched marble handrail segment */
            Vector3 r0 = {bx, py[i] + 0.040f, pz[i]};
            Vector3 r1 = {bx, py[i + 1] + 0.040f, pz[i + 1]};
            g_cyl(r0, r1, 0.010f, 0.010f, 4, marble);
        }
        for (int i = 0; i <= bsegs; i++) {
            Vector3 pb = {bx, py[i], pz[i]};
            Vector3 pt = {bx, py[i] + 0.044f, pz[i]};
            g_cyl(pb, pt, 0.011f, 0.010f, 5, marble);
            g_sphere(pt, (i == 0 || i == bsegs || i == 2) ? 0.016f : 0.013f,
                     (i == 0 || i == bsegs) ? gold_c : marble);
        }
    }
}

/* Imperial bronze incense tripod / gilded palace cauldron (Tai-ping-gang). */
static void draw_palace_vessel_3d(Vector3 base, float sc, Color gold_c)
{
    g_cyl(base, (Vector3){base.x, base.y + 0.024f * sc, base.z}, 0.022f * sc, 0.032f * sc, 6, gold_c);
    g_sphere((Vector3){base.x, base.y + 0.034f * sc, base.z}, 0.030f * sc, gold_c);
    g_cyl((Vector3){base.x, base.y + 0.046f * sc, base.z}, (Vector3){base.x, base.y + 0.056f * sc, base.z},
          0.026f * sc, 0.034f * sc, 6, gold_c);
}

/* Swept pyramidal pavilion roof (Cuan-jian-ding) with upturned flying eaves, mid-slope curve & lotus finial. */
static void draw_pavilion_cap_3d(float cx, float cz, float y0, float hw, float h, Color tile_col, Color ridge_col,
                                 Color edge_col)
{
    Color under = ColorLerp(tile_col, (Color){18, 14, 12, 255}, 0.58f);
    draw_frustum_box_3d(cx, cz, y0 - 0.022f, hw * 0.76f, hw * 0.76f, y0 + 0.004f, hw * 0.88f, hw * 0.88f, under, under,
                        (Color){0, 0, 0, 0});
    float lift = h * 0.22f;
    float ym = y0 + h * 0.42f;
    float hwm = hw * 0.54f;

    Vector3 e0 = {cx - hw, y0 + lift, cz + hw};
    Vector3 e1 = {cx + hw, y0 + lift, cz + hw};
    Vector3 e2 = {cx + hw, y0 + lift, cz - hw};
    Vector3 e3 = {cx - hw, y0 + lift, cz - hw};

    Vector3 ef = {cx, y0, cz + hw * 0.94f};
    Vector3 er = {cx + hw * 0.94f, y0, cz};
    Vector3 eb = {cx, y0, cz - hw * 0.94f};
    Vector3 el = {cx - hw * 0.94f, y0, cz};

    Vector3 m0 = {cx - hwm, ym, cz + hwm};
    Vector3 m1 = {cx + hwm, ym, cz + hwm};
    Vector3 m2 = {cx + hwm, ym, cz - hwm};
    Vector3 m3 = {cx - hwm, ym, cz - hwm};

    Vector3 mf = {cx, ym, cz + hwm};
    Vector3 mr = {cx + hwm, ym, cz};
    Vector3 mb = {cx, ym, cz - hwm};
    Vector3 ml = {cx - hwm, ym, cz};

    Vector3 peak = {cx, y0 + h, cz};
    Color no_edge = {0, 0, 0, 0};
    draw_roof_core_3d(cx, cz, y0, ym - h * 0.02f, hwm * 0.97f, hwm * 0.97f, under);

    draw_quad_lit(e0, ef, mf, m0, tile_col, no_edge);
    draw_quad_lit(ef, e1, m1, mf, tile_col, no_edge);
    draw_quad_lit(e1, er, mr, m1, tile_col, no_edge);
    draw_quad_lit(er, e2, m2, mr, tile_col, no_edge);
    draw_quad_lit(e2, eb, mb, m2, tile_col, no_edge);
    draw_quad_lit(eb, e3, m3, mb, tile_col, no_edge);
    draw_quad_lit(e3, el, ml, m3, tile_col, no_edge);
    draw_quad_lit(el, e0, m0, ml, tile_col, no_edge);

    draw_tri_lit(m0, m1, peak, tile_col, no_edge);
    draw_tri_lit(m1, m2, peak, tile_col, no_edge);
    draw_tri_lit(m2, m3, peak, tile_col, no_edge);
    draw_tri_lit(m3, m0, peak, tile_col, no_edge);

    if (edge_col.a > 0) {
        g_line(e0, ef, edge_col);
        g_line(ef, e1, edge_col);
        g_line(e1, er, edge_col);
        g_line(er, e2, edge_col);
        g_line(e2, eb, edge_col);
        g_line(eb, e3, edge_col);
        g_line(e3, el, edge_col);
        g_line(el, e0, edge_col);
    }

    float rth = fmaxf(0.008f, hw * 0.062f);
    Vector3 ec[4] = {e0, e1, e2, e3};
    Vector3 mc[4] = {m0, m1, m2, m3};
    for (int k = 0; k < 4; k++) {
        g_cyl(ec[k], mc[k], rth, rth * 0.85f, 4, ridge_col);
        g_cyl(mc[k], peak, rth * 0.85f, rth * 0.55f, 4, ridge_col);
        if (!g.sw_renderer) {
            /* tiny corner ridge beast & hanging wind bell */
            Vector3 bp = {ec[k].x + (mc[k].x - ec[k].x) * 0.16f, ec[k].y + (mc[k].y - ec[k].y) * 0.16f + rth * 0.8f,
                          ec[k].z + (mc[k].z - ec[k].z) * 0.16f};
            g_sphere(bp, rth * 0.72f, ridge_col);
            g_cyl(ec[k], (Vector3){ec[k].x, ec[k].y - rth * 1.9f, ec[k].z}, rth * 0.22f, rth * 0.55f, 4,
                  ridge_col);
        }
    }
    /* lotus pedestal + gilded finial orb */
    g_cyl((Vector3){cx, y0 + h - 0.004f, cz}, (Vector3){cx, y0 + h + 0.012f, cz}, hw * 0.20f, hw * 0.12f, 5,
          ridge_col);
    g_sphere((Vector3){cx, y0 + h + 0.022f, cz}, hw * 0.14f, ridge_col);
    if (!g.sw_renderer)
        g_cyl((Vector3){cx, y0 + h + 0.028f, cz}, (Vector3){cx, y0 + h + 0.048f, cz}, hw * 0.05f, 0.002f, 4,
              ridge_col);
}

/* Horizontal & staggered vertical stone/brick mortar courses along all 4 sides of a tapered wall. */
static void draw_masonry_courses_3d(float cx, float cz, float y0, float hw0, float hd0, float y1, float hw1, float hd1,
                                    int rows, Color col)
{
    if (g.sw_renderer)
        return;
    Color v_col = Fade(col, 0.65f);
    for (int i = 0; i <= rows; i++) {
        float t0 = (float)i / (float)(rows + 1);
        float t1 = (float)(i + 1) / (float)(rows + 1);
        float y_bot = y0 + (y1 - y0) * t0;
        float y_top = y0 + (y1 - y0) * t1;
        float hw_bot = hw0 + (hw1 - hw0) * t0 + 0.003f;
        float hd_bot = hd0 + (hd1 - hd0) * t0 + 0.003f;
        float hw_top = hw0 + (hw1 - hw0) * t1 + 0.003f;
        float hd_top = hd0 + (hd1 - hd0) * t1 + 0.003f;

        if (i > 0) {
            Vector3 p0 = {cx - hw_bot, y_bot, cz + hd_bot};
            Vector3 p1 = {cx + hw_bot, y_bot, cz + hd_bot};
            Vector3 p2 = {cx + hw_bot, y_bot, cz - hd_bot};
            Vector3 p3 = {cx - hw_bot, y_bot, cz - hd_bot};
            g_line(p0, p1, col);
            g_line(p1, p2, col);
            g_line(p2, p3, col);
            g_line(p3, p0, col);
        }

        /* staggered vertical ashlar joints inside each course */
        int ncols = 4;
        float shift = (i % 2 == 0) ? 0.0f : (0.5f / (float)ncols);
        for (int c = 0; c < ncols; c++) {
            float u = ((float)c / (float)ncols + shift) * 2.0f - 1.0f;
            if (fabsf(u) >= 0.94f)
                continue;
            /* front & back */
            for (int sz = -1; sz <= 1; sz += 2) {
                g_line((Vector3){cx + u * hw_bot, y_bot, cz + (float)sz * hd_bot},
                       (Vector3){cx + u * hw_top, y_top, cz + (float)sz * hd_top}, v_col);
            }
            /* left & right */
            for (int sx = -1; sx <= 1; sx += 2) {
                g_line((Vector3){cx + (float)sx * hw_bot, y_bot, cz + u * hd_bot},
                       (Vector3){cx + (float)sx * hw_top, y_top, cz + u * hd_top}, v_col);
            }
        }
    }
}

/* Painted architrave frieze (He-xi Cai-hua) + two-tier stepped Dougong bracket clusters under eaves. */
static void draw_dougong_frieze_3d(float cx, float cz, float y, float hw, float hd, float bh, Color band_col,
                                   Color bracket_col, int n_per_side)
{
    Color no_edge = {0, 0, 0, 0};
    if (bh < 0.035f) {
        draw_frustum_box_3d(cx, cz, y - bh, hw * 1.02f, hd * 1.02f, y, hw * 1.04f, hd * 1.04f, band_col, band_col,
                            no_edge);
    } else {
        /* a tall frieze is two beams, the way a hall's is: the broad painted architrave (大額枋) on top and the
         * darker, slightly recessed lesser one (小額枋) under it, gilded line between, painted medallions along
         * the top beam, and a dark ceiling under it so a veranda behind the columns reads as shade */
        float split = y - bh * 0.56f;
        Color lesser = ColorLerp(band_col, (Color){30, 50, 92, 255}, 0.50f);
        draw_frustum_box_3d(cx, cz, split, hw * 1.02f, hd * 1.02f, y, hw * 1.04f, hd * 1.04f, band_col, band_col,
                            no_edge);
        draw_frustum_box_3d(cx, cz, y - bh, hw * 1.00f, hd * 1.00f, split, hw * 1.01f, hd * 1.01f, lesser, lesser,
                            no_edge);
        Color ceil_c = ColorLerp(lesser, (Color){20, 16, 14, 255}, 0.55f);
        Vector3 c0 = {cx - hw * 1.00f, y - bh, cz + hd * 1.00f}, c1 = {cx + hw * 1.00f, y - bh, cz + hd * 1.00f};
        Vector3 c2 = {cx + hw * 1.00f, y - bh, cz - hd * 1.00f}, c3 = {cx - hw * 1.00f, y - bh, cz - hd * 1.00f};
        g_tri(c0, c1, c2, ceil_c);
        g_tri(c0, c2, c3, ceil_c);
        /* gilded line between the two beams */
        Vector3 s0 = {cx - hw * 1.022f, split, cz + hd * 1.022f}, s1 = {cx + hw * 1.022f, split, cz + hd * 1.022f};
        Vector3 s2 = {cx + hw * 1.022f, split, cz - hd * 1.022f}, s3 = {cx - hw * 1.022f, split, cz - hd * 1.022f};
        g_line(s0, s1, bracket_col);
        g_line(s1, s2, bracket_col);
        g_line(s2, s3, bracket_col);
        g_line(s3, s0, bracket_col);
        /* painted medallions (旋子) between the bracket sets, pale on the green-blue beam */
        Color med = ColorLerp(band_col, (Color){236, 228, 206, 255}, 0.42f);
        int nm = n_per_side > 1 ? n_per_side : 3;
        float mh = (y - split) * 0.28f, my = (split + y) * 0.5f;
        for (int i = 0; i <= nm; i++) {
            float t = (float)i / (float)nm * 2.0f - 1.0f;
            float mx = cx + t * hw * 0.86f, mw = hw * 0.05f;
            float mz = cz + t * hd * 0.86f, md = hd * 0.05f;
            for (int s = -1; s <= 1; s += 2) {
                float fz = cz + (float)s * hd * 1.043f, fx = cx + (float)s * hw * 1.043f;
                g_tri((Vector3){mx - mw, my - mh, fz}, (Vector3){mx + mw, my - mh, fz}, (Vector3){mx + mw, my + mh, fz},
                      med);
                g_tri((Vector3){mx - mw, my - mh, fz}, (Vector3){mx + mw, my + mh, fz}, (Vector3){mx - mw, my + mh, fz},
                      med);
                g_tri((Vector3){fx, my - mh, mz - md}, (Vector3){fx, my - mh, mz + md}, (Vector3){fx, my + mh, mz + md},
                      med);
                g_tri((Vector3){fx, my - mh, mz - md}, (Vector3){fx, my + mh, mz + md}, (Vector3){fx, my + mh, mz - md},
                      med);
            }
        }
    }
    /* gilded architrave trim line framing the painted frieze */
    Vector3 f0 = {cx - hw * 1.025f, y - bh + 0.002f, cz + hd * 1.025f};
    Vector3 f1 = {cx + hw * 1.025f, y - bh + 0.002f, cz + hd * 1.025f};
    Vector3 f2 = {cx + hw * 1.025f, y - bh + 0.002f, cz - hd * 1.025f};
    Vector3 f3 = {cx - hw * 1.025f, y - bh + 0.002f, cz - hd * 1.025f};
    g_line(f0, f1, bracket_col);
    g_line(f1, f2, bracket_col);
    g_line(f2, f3, bracket_col);
    g_line(f3, f0, bracket_col);

    if (n_per_side < 2 || g.sw_renderer)
        return;
    float bw = fmaxf(0.015f, hw * 0.105f);
    Color dou_dark = ColorLerp(bracket_col, (Color){42, 24, 14, 255}, 0.35f);
    for (int i = 0; i < n_per_side; i++) {
        float t = ((float)i + 0.5f) / (float)n_per_side * 2.0f - 1.0f;
        /* front & back two-tier stepped Dougong */
        float bx = cx + t * hw * 0.86f;
        for (int sz = -1; sz <= 1; sz += 2) {
            float z1 = cz + (float)sz * hd * 1.045f;
            float z2 = cz + (float)sz * hd * 1.080f;
            g_cube((Vector3){bx, y - 0.004f, z1}, (Vector3){bw * 0.78f, 0.014f, bw * 0.85f}, dou_dark);
            g_cube((Vector3){bx, y + 0.007f, z2}, (Vector3){bw * 1.25f, 0.013f, bw * 1.15f}, bracket_col);
        }
        /* left & right two-tier stepped Dougong */
        float bz = cz + t * hd * 0.86f;
        for (int sx = -1; sx <= 1; sx += 2) {
            float x1 = cx + (float)sx * hw * 1.045f;
            float x2 = cx + (float)sx * hw * 1.080f;
            g_cube((Vector3){x1, y - 0.004f, bz}, (Vector3){bw * 0.85f, 0.014f, bw * 0.78f}, dou_dark);
            g_cube((Vector3){x2, y + 0.007f, bz}, (Vector3){bw * 1.15f, 0.013f, bw * 1.25f}, bracket_col);
        }
    }
}

/* Carved Chinese lattice window with wooden outer frame & double-grid muntin mullions. */
static void draw_lattice_window_3d(Vector3 center, float half_w, float half_h, bool on_x_face, Color void_col,
                                   Color frame_col)
{
    float d = 0.014f;
    Vector3 sz = on_x_face ? (Vector3){d, half_h * 2.0f, half_w * 2.0f} : (Vector3){half_w * 2.0f, half_h * 2.0f, d};
    if (g.sw_renderer) {
        Vector3 fsz = on_x_face ? (Vector3){d * 0.9f, half_h * 2.18f, half_w * 2.18f}
                                : (Vector3){half_w * 2.18f, half_h * 2.18f, d * 0.9f};
        g_cube(center, fsz, frame_col);
        g_cube(center, sz, void_col);
        return;
    }
    g_cube(center, sz, void_col);
    float bar = fmaxf(0.006f, half_w * 0.14f);
    float sub = bar * 0.52f;
    if (!on_x_face) {
        g_cube((Vector3){center.x, center.y + half_h, center.z}, (Vector3){half_w * 2.15f, bar, d * 1.2f}, frame_col);
        g_cube((Vector3){center.x, center.y - half_h, center.z}, (Vector3){half_w * 2.15f, bar, d * 1.2f}, frame_col);
        g_cube((Vector3){center.x - half_w, center.y, center.z}, (Vector3){bar, half_h * 2.05f, d * 1.2f}, frame_col);
        g_cube((Vector3){center.x + half_w, center.y, center.z}, (Vector3){bar, half_h * 2.05f, d * 1.2f}, frame_col);
        /* 2 horizontal + 2 vertical lattice muntins */
        for (int s = -1; s <= 1; s += 2) {
            g_cube((Vector3){center.x, center.y + (float)s * half_h * 0.36f, center.z},
                   (Vector3){half_w * 1.96f, sub, d * 1.3f}, frame_col);
            g_cube((Vector3){center.x + (float)s * half_w * 0.36f, center.y, center.z},
                   (Vector3){sub, half_h * 1.96f, d * 1.3f}, frame_col);
        }
    } else {
        g_cube((Vector3){center.x, center.y + half_h, center.z}, (Vector3){d * 1.2f, bar, half_w * 2.15f}, frame_col);
        g_cube((Vector3){center.x, center.y - half_h, center.z}, (Vector3){d * 1.2f, bar, half_w * 2.15f}, frame_col);
        g_cube((Vector3){center.x, center.y, center.z - half_w}, (Vector3){d * 1.2f, half_h * 2.05f, bar}, frame_col);
        g_cube((Vector3){center.x, center.y, center.z + half_w}, (Vector3){d * 1.2f, half_h * 2.05f, bar}, frame_col);
        for (int s = -1; s <= 1; s += 2) {
            g_cube((Vector3){center.x, center.y + (float)s * half_h * 0.36f, center.z},
                   (Vector3){d * 1.3f, sub, half_w * 1.96f}, frame_col);
            g_cube((Vector3){center.x, center.y, center.z + (float)s * half_w * 0.36f},
                   (Vector3){d * 1.3f, half_h * 1.96f, sub}, frame_col);
        }
    }
}

/* White marble / wooden balustrade with carved finial posts around a terrace. */
static void draw_balustrade_3d(float cx, float cz, float y, float hw, float hd, int n_per_side, float post_h,
                               bool front_gap, Color post_col, Color rail_col)
{
    float pr = fmaxf(0.011f, hw * 0.026f);
    int n_posts = g.sw_renderer ? (n_per_side > 2 ? 2 : n_per_side) : n_per_side;
    int p_sides = g.sw_renderer ? 4 : 5;
    for (int side = 0; side < 4; side++) {
        for (int i = 0; i <= n_posts; i++) {
            float t = (float)i / (float)n_posts * 2.0f - 1.0f;
            if (front_gap && side == 0 && fabsf(t) < 0.36f)
                continue;
            float px = cx + (side == 0 ? t * hw : side == 1 ? hw : side == 2 ? -t * hw : -hw);
            float pz = cz + (side == 0 ? hd : side == 1 ? -t * hd : side == 2 ? -hd : t * hd);
            g_cyl((Vector3){px, y, pz}, (Vector3){px, y + post_h, pz}, pr, pr * 0.9f, p_sides, post_col);
            g_sphere((Vector3){px, y + post_h + pr * 0.8f, pz}, pr * 1.25f, post_col);
        }
    }
    /* horizontal railing bars */
    float ry = y + post_h * 0.58f;
    float rth = pr * 0.65f;
    if (front_gap) {
        g_cyl((Vector3){cx - hw, ry, cz + hd}, (Vector3){cx - hw * 0.38f, ry, cz + hd}, rth, rth, 4, rail_col);
        g_cyl((Vector3){cx + hw * 0.38f, ry, cz + hd}, (Vector3){cx + hw, ry, cz + hd}, rth, rth, 4, rail_col);
    } else {
        g_cyl((Vector3){cx - hw, ry, cz + hd}, (Vector3){cx + hw, ry, cz + hd}, rth, rth, 4, rail_col);
    }
    g_cyl((Vector3){cx - hw, ry, cz - hd}, (Vector3){cx + hw, ry, cz - hd}, rth, rth, 4, rail_col);
    g_cyl((Vector3){cx + hw, ry, cz - hd}, (Vector3){cx + hw, ry, cz + hd}, rth, rth, 4, rail_col);
    g_cyl((Vector3){cx - hw, ry, cz - hd}, (Vector3){cx - hw, ry, cz + hd}, rth, rth, 4, rail_col);
}

/* Hanging palace lantern with cord, gilded cap, glowing body & tassel (pure triangles to avoid rlgl flushes). */
static void draw_lantern_3d(Vector3 hang, float sc, Color body_col, Color gold_col)
{
    Vector3 body = {hang.x, hang.y - 0.068f * sc, hang.z};
    DrawCylinderEx(hang, (Vector3){hang.x, hang.y - 0.045f * sc, hang.z}, 0.004f * sc, 0.004f * sc, 3, gold_col);
    DrawCylinderEx((Vector3){body.x, body.y + 0.022f * sc, body.z}, (Vector3){body.x, body.y + 0.032f * sc, body.z},
                   0.026f * sc, 0.016f * sc, 5, gold_col);
    DrawSphereEx(body, 0.030f * sc, 4, 6, body_col);
    DrawCylinderEx((Vector3){body.x, body.y - 0.028f * sc, body.z}, (Vector3){body.x, body.y - 0.020f * sc, body.z},
                   0.014f * sc, 0.022f * sc, 5, gold_col);
    DrawCylinderEx((Vector3){body.x, body.y - 0.028f * sc, body.z}, (Vector3){body.x, body.y - 0.056f * sc, body.z},
                   0.005f * sc, 0.002f * sc, 3, body_col);
}

/* Bronze tripod beacon brazier with flickering ember flame. */
static void draw_brazier_3d(Vector3 base, float sc, bool lit, float phase)
{
    Color bronze = theme_is_gufeng() ? (Color){88, 72, 50, 255} : C_BRONZE;
    DrawCylinderEx(base, (Vector3){base.x, base.y + 0.045f * sc, base.z}, 0.034f * sc, 0.022f * sc, 6, bronze);
    DrawCylinderEx((Vector3){base.x, base.y + 0.045f * sc, base.z}, (Vector3){base.x, base.y + 0.080f * sc, base.z},
                   0.028f * sc, 0.048f * sc, 6, bronze);
    if (lit) {
        float fl = 0.85f + 0.25f * sinf(phase);
        Color ember = (Color){236, 104, 34, 240};
        Color core = (Color){252, 206, 78, 255};
        DrawCylinderEx((Vector3){base.x, base.y + 0.075f * sc, base.z},
                       (Vector3){base.x, base.y + (0.145f * fl) * sc, base.z}, 0.032f * sc, 0.004f * sc, 5, ember);
        DrawSphereEx((Vector3){base.x, base.y + 0.095f * sc, base.z}, 0.022f * sc * fl, 5, 6, core);
    }
}

/* Fluttering castle banner planted on the parapet. The cloth flies along x towards dir (+1 / -1) and is fw
 * wide; it only ever billows forward (+z), away from the buildings, which all stand behind the banners.
 * Callers size fw from the castle's radius: the buildings shrink with it, so an absolute width would reach
 * into the next roof on maps with small castles. */
static void draw_castle_banner_3d(Vector3 base, float h, float fw, float dir, Color faction, float phase)
{
    DrawCylinderEx(base, (Vector3){base.x, base.y + h, base.z}, 0.011f, 0.008f, 5, C_BRONZE);
    DrawSphereEx((Vector3){base.x, base.y + h + 0.014f, base.z}, 0.018f, 5, 6, C_GOLD);
    float w1 = (0.5f + 0.5f * sinf(phase)) * fw * 0.12f;
    float w2 = (0.5f + 0.5f * sinf(phase - 1.1f)) * fw * 0.23f;
    float fh = h * 0.42f;
    Vector3 a0 = {base.x, base.y + h - 0.02f, base.z};
    Vector3 a1 = {base.x, base.y + h - 0.02f - fh, base.z};
    Vector3 m0 = {base.x + dir * fw * 0.52f, a0.y - 0.01f, base.z + w1};
    Vector3 m1 = {base.x + dir * fw * 0.52f, a1.y + 0.02f, base.z + w1};
    Vector3 tip = {base.x + dir * fw, (a0.y + a1.y) * 0.5f, base.z + w2};
    DrawTriangle3D(a0, a1, m1, faction);
    DrawTriangle3D(a0, m1, m0, faction);
    DrawTriangle3D(m1, a1, a0, faction);
    DrawTriangle3D(m0, m1, a0, faction);
    DrawTriangle3D(m0, m1, tip, ColorLerp(faction, C_GOLD, 0.18f));
    DrawTriangle3D(tip, m1, m0, ColorLerp(faction, C_GOLD, 0.18f));
}

/* pale 0..1: 0 = near ink, 1 = far hill fading into the paper (aerial perspective) */
static void draw_ink_hill_tone_3d(Vector3 pos, float r, float h, float pale)
{
    /* faceted blue-green ink-wash mountain peak with crisp ridge strokes */
    Color mist = Fade((Color){174, 182, 166, 68}, 1.0f - pale * 0.5f);
    Color slope = ColorLerp((Color){132, 150, 134, 210}, (Color){196, 198, 186, 170}, pale);
    Color edge = Fade((Color){68, 76, 68, 255}, 0.45f * (1.0f - pale * 0.6f));
    if (!theme_is_gufeng()) {
        /* 玄銅: dark patinated bronze relief on the black sand table, gilt ridge lines, a soft shadow at the
         * foot instead of a pale mist ring (pale sage peaks looked pasted on); far hills sink into the dark */
        mist = Fade((Color){6, 5, 4, 120}, 1.0f - pale * 0.4f);
        slope = ColorLerp((Color){70, 60, 44, 235}, (Color){42, 37, 30, 200}, pale);
        edge = Fade((Color){206, 168, 96, 255}, 0.62f * (1.0f - pale * 0.55f));
    }
    DrawCylinderEx((Vector3){pos.x, 0.006f, pos.z}, (Vector3){pos.x, 0.008f, pos.z}, r * 1.32f, r * 1.32f, 14, mist);
    Vector3 peak = {pos.x + r * 0.08f, h, pos.z - r * 0.06f};
    const int n = 6;
    for (int i = 0; i < n; i++) {
        float a0 = (float)i * (6.283185f / (float)n) + 0.25f;
        float a1 = (float)(i + 1) * (6.283185f / (float)n) + 0.25f;
        float r0 = r * (i % 2 ? 0.85f : 1.05f);
        float r1 = r * ((i + 1) % 2 ? 0.85f : 1.05f);
        Vector3 v0 = {pos.x + cosf(a0) * r0, 0.008f, pos.z + sinf(a0) * r0};
        Vector3 v1 = {pos.x + cosf(a1) * r1, 0.008f, pos.z + sinf(a1) * r1};
        draw_tri_lit(v0, v1, peak, slope, edge);
    }
}

static void draw_ink_hill_3d(Vector3 pos, float r, float h) { draw_ink_hill_tone_3d(pos, r, h, 0.0f); }

/* A natural clump: one main peak and one or two lower shoulders of different sizes, offset at random
 * (from seed) - never a row of identical cones. size is the main peak's footprint radius. */
static float hrnd(uint32_t *x)
{
    *x = *x * 1664525u + 1013904223u;
    return (float)((*x >> 8) & 0xFFFF) / 65535.0f;
}

static void draw_hill_cluster_3d(Vector3 c, float size, float h, uint32_t seed, float pale)
{
    uint32_t x = seed * 2654435761u + 0x9E3779B9u;
    int n = 2 + (int)(hrnd(&x) * 2.0f); /* 2 or 3 peaks */
    float a0 = hrnd(&x) * 6.2831853f;
    /* shoulders first (they sit behind or beside), the main peak last */
    for (int i = 1; i < n; i++) {
        float a = a0 + (float)i * (2.2f + hrnd(&x) * 0.8f);
        float d = size * (0.75f + hrnd(&x) * 0.45f);
        Vector3 p = {c.x + cosf(a) * d, 0.0f, c.z + sinf(a) * d};
        draw_ink_hill_tone_3d(p, size * (0.55f + hrnd(&x) * 0.25f), h * (0.50f + hrnd(&x) * 0.25f),
                              fminf(1.0f, pale + 0.15f));
    }
    draw_ink_hill_tone_3d(c, size, h * (0.9f + hrnd(&x) * 0.2f), pale);
}

/* ---------- procedural antique cartography ground & contiguous territory aura ---------- */

static uint32_t map_hash2i(int x, int y, uint32_t seed)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

static float map_vnoise(float x, float y, uint32_t seed)
{
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float xf = x - (float)xi, yf = y - (float)yi;
    float ux = xf * xf * (3.0f - 2.0f * xf);
    float uy = yf * yf * (3.0f - 2.0f * yf);
    float a = (float)(map_hash2i(xi, yi, seed) & 0xFFFFu) / 65535.0f;
    float b = (float)(map_hash2i(xi + 1, yi, seed) & 0xFFFFu) / 65535.0f;
    float c = (float)(map_hash2i(xi, yi + 1, seed) & 0xFFFFu) / 65535.0f;
    float d = (float)(map_hash2i(xi + 1, yi + 1, seed) & 0xFFFFu) / 65535.0f;
    return (a + (b - a) * ux) * (1.0f - uy) + (c + (d - c) * ux) * uy;
}

static float map_fbm(float x, float y, int oct, uint32_t seed)
{
    float sum = 0.0f, amp = 0.5f, norm = 0.0f;
    for (int i = 0; i < oct; i++) {
        sum += map_vnoise(x, y, seed + (uint32_t)i * 97u) * amp;
        norm += amp;
        x *= 2.03f;
        y *= 2.03f;
        amp *= 0.5f;
    }
    return sum / norm;
}

static float smoothstepf(float e0, float e1, float x)
{
    if (fabsf(e1 - e0) < 1e-6f)
        return x < e0 ? 0.0f : 1.0f;
    float t = (x - e0) / (e1 - e0);
    if (t < 0.0f)
        t = 0.0f;
    if (t > 1.0f)
        t = 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

static void blend_rgb(float *r, float *g_c, float *b, float sr, float sg, float sb, float a)
{
    if (a <= 0.0f)
        return;
    if (a > 1.0f)
        a = 1.0f;
    *r += (sr - *r) * a;
    *g_c += (sg - *g_c) * a;
    *b += (sb - *b) * a;
}

static float dist_to_seg2d(float px, float py, float ax, float ay, float bx, float by)
{
    float dx = bx - ax, dy = by - ay;
    float l2 = dx * dx + dy * dy;
    if (l2 < 1e-8f)
        return sqrtf((px - ax) * (px - ax) + (py - ay) * (py - ay));
    float t = ((px - ax) * dx + (py - ay) * dy) / l2;
    if (t < 0.0f)
        t = 0.0f;
    if (t > 1.0f)
        t = 1.0f;
    float qx = ax + t * dx - px;
    float qy = ay + t * dy - py;
    return sqrtf(qx * qx + qy * qy);
}

/* Smoothed map rivers, rebuilt when the map's river lines change. */
#define RC_SUB 10
#define RC_MAXP (MAX_TLINE_PTS * RC_SUB + 1)
static struct {
    uint32_t sig;
    int nriv;
    int n[MAX_TLINES];
    float x[MAX_TLINES][RC_MAXP], z[MAX_TLINES][RC_MAXP], hw[MAX_TLINES][RC_MAXP];
} rc;

static int river_cache_build(const Map *m)
{
    uint32_t sig = 2166136261u;
    int nriv = 0;
    for (int k = 0; k < m->ntlines; k++) {
        if (m->tline_kind[k] != TLINE_RIVER)
            continue;
        nriv++;
        for (int i = 0; i < m->tline_n[k]; i++) {
            sig = (sig ^ (uint32_t)(m->tline_x[k][i] * 10000.0f)) * 16777619u;
            sig = (sig ^ (uint32_t)(m->tline_y[k][i] * 10000.0f)) * 16777619u;
        }
    }
    if (nriv == 0)
        return 0;
    if (sig == rc.sig && rc.nriv == nriv)
        return 1;
    rc.sig = sig;
    rc.nriv = 0;
    for (int k = 0; k < m->ntlines; k++) {
        if (m->tline_kind[k] != TLINE_RIVER)
            continue;
        int seen = rc.nriv;
        float base = seen == 0 ? 0.12f : seen == 2 ? 0.13f : 0.060f;
        int np = m->tline_n[k];
        float px[MAX_TLINE_PTS], pz[MAX_TLINE_PTS];
        for (int i = 0; i < np; i++) {
            px[i] = (m->tline_x[k][i] - 0.5f) * map_span();
            pz[i] = (m->tline_y[k][i] - 0.5f) * map_span();
        }
        int out = 0;
        float total = 0.0f, len[RC_MAXP];
        for (int i = 0; i + 1 < np; i++) {
            float x0 = px[i > 0 ? i - 1 : 0], z0 = pz[i > 0 ? i - 1 : 0];
            float x1 = px[i], z1 = pz[i], x2 = px[i + 1], z2 = pz[i + 1];
            float x3 = px[i + 2 < np ? i + 2 : np - 1], z3 = pz[i + 2 < np ? i + 2 : np - 1];
            for (int j = 0; j < RC_SUB; j++) {
                float t = (float)j / RC_SUB, t2 = t * t, t3 = t2 * t;
                float x = 0.5f * (2 * x1 + (-x0 + x2) * t + (2 * x0 - 5 * x1 + 4 * x2 - x3) * t2 +
                                  (-x0 + 3 * x1 - 3 * x2 + x3) * t3);
                float z = 0.5f * (2 * z1 + (-z0 + z2) * t + (2 * z0 - 5 * z1 + 4 * z2 - z3) * t2 +
                                  (-z0 + 3 * z1 - 3 * z2 + z3) * t3);
                if (out > 0)
                    total += sqrtf((x - rc.x[seen][out - 1]) * (x - rc.x[seen][out - 1]) +
                                   (z - rc.z[seen][out - 1]) * (z - rc.z[seen][out - 1]));
                len[out] = total;
                rc.x[seen][out] = x;
                rc.z[seen][out] = z;
                out++;
            }
        }
        rc.x[seen][out] = px[np - 1];
        rc.z[seen][out] = pz[np - 1];
        total += sqrtf((px[np - 1] - rc.x[seen][out - 1]) * (px[np - 1] - rc.x[seen][out - 1]) +
                       (pz[np - 1] - rc.z[seen][out - 1]) * (pz[np - 1] - rc.z[seen][out - 1]));
        len[out] = total;
        out++;
        /* gentle meander perpendicular to the course (ends stay put so confluences still meet) and a channel
         * that widens from source to mouth */
        float ox[RC_MAXP], oz[RC_MAXP];
        for (int i = 0; i < out; i++) {
            int a = i > 0 ? i - 1 : 0, b = i + 1 < out ? i + 1 : out - 1;
            float dx = rc.x[seen][b] - rc.x[seen][a], dz = rc.z[seen][b] - rc.z[seen][a];
            float dl = sqrtf(dx * dx + dz * dz);
            float u = total > 0.0f ? len[i] / total : 0.0f;
            float amp = 0.07f * sinf(u * 3.14159f) * sinf(len[i] * 3.1f + (float)seen * 1.7f);
            ox[i] = rc.x[seen][i] + (dl > 1e-6f ? -dz / dl * amp : 0.0f);
            oz[i] = rc.z[seen][i] + (dl > 1e-6f ? dx / dl * amp : 0.0f);
            rc.hw[seen][i] = base * (0.45f + 0.55f * sqrtf(u));
        }
        for (int i = 0; i < out; i++) {
            rc.x[seen][i] = ox[i];
            rc.z[seen][i] = oz[i];
        }
        rc.n[seen] = out;
        rc.nriv++;
    }
    return 1;
}

/* Winding river distance + channel half-width in world coordinates [-5, 5]^2 */
static float sample_river_dist(float wx, float wz, float *out_hw)
{
    /* Maps that draw their own rivers ("river" lines, e.g. 黃河 and 長江 on 戰國七雄) replace the default pair:
     * the first river is the widest, the third (長江) wide too, the rest are tributaries. Each line is a few
     * control points; it is drawn as a smooth Catmull-Rom curve with a gentle meander, thin at its source
     * (first point) and widening downstream. */
    {
        const Map *m = &g.s.map;
        if (river_cache_build(m)) {
            float best = 1e9f, best_ratio = 1e9f, best_hw = 0.1f;
            for (int k = 0; k < rc.nriv; k++) {
                for (int i = 0; i + 1 < rc.n[k]; i++) {
                    float ax = rc.x[k][i], az = rc.z[k][i], bx = rc.x[k][i + 1], bz = rc.z[k][i + 1];
                    /* cheap reject: farther than any channel could matter */
                    if (fabsf(wx - ax) > 1.2f && fabsf(wx - bx) > 1.2f && (wx - ax) * (wx - bx) > 0.0f)
                        continue;
                    float d = dist_to_seg2d(wx, wz, ax, az, bx, bz);
                    float hw = rc.hw[k][i];
                    if (d / hw < best_ratio) {
                        best_ratio = d / hw;
                        best = d;
                        best_hw = hw;
                    }
                }
            }
            *out_hw = best_hw;
            return best;
        }
    }
    /* Main river: winds from NW (-4.9, -1.65) curving south of the center compass to SE (4.9, 2.25) */
    float mz = 0.40f * wx + 1.18f * sinf(wx * 0.56f + 0.55f) + 0.34f * sinf(wx * 1.32f - 0.85f) + 0.42f;
    float dmz = 0.40f + 1.18f * 0.56f * cosf(wx * 0.56f + 0.55f) + 0.34f * 1.32f * cosf(wx * 1.32f - 0.85f);
    float d_main = fabsf(wz - mz) / sqrtf(1.0f + dmz * dmz);
    float hw_main = 0.165f + 0.045f * sinf(wx * 0.82f + 1.1f);

    /* Tributary: flows from NE (4.8, -2.55) southwest to join main river near wx = -0.85 */
    float d_trib = 10.0f;
    float hw_trib = 0.095f;
    if (wx > -1.05f) {
        float tz = -0.46f * wx - 0.58f + 0.52f * sinf(wx * 0.72f - 0.9f);
        float dtz = -0.46f + 0.52f * 0.72f * cosf(wx * 0.72f - 0.9f);
        /* Only draw tributary on the north side before merging with the main river */
        if (tz <= mz + 0.18f) {
            float dt_raw = fabsf(wz - tz) / sqrtf(1.0f + dtz * dtz);
            float end_fade = smoothstepf(-1.05f, -0.55f, wx);
            hw_trib = (0.080f + 0.030f * (1.0f - (wx + 1.0f) / 6.0f)) * end_fade;
            if (hw_trib > 0.01f)
                d_trib = dt_raw;
        }
    }

    /* Keep rivers comfortably inside the inner cloud-scroll frame */
    float frame_d = fmaxf(fabsf(wx), fabsf(wz));
    if (frame_d > 4.72f) {
        float push = (frame_d - 4.72f) * 3.0f;
        d_main += push;
        d_trib += push;
    }

    if (d_trib / fmaxf(0.02f, hw_trib) < d_main / hw_main) {
        *out_hw = hw_trib;
        return d_trib;
    }
    *out_hw = hw_main;
    return d_main;
}

/* Traditional Chinese cloud-key (Huiwen) corner fret motif in local corner coords u, v >= 0 */
static float corner_huiwen_alpha(float u, float v, float px_w)
{
    if (u < 0.0f || v < 0.0f || u > 0.72f || v > 0.72f)
        return 0.0f;
    float d = 1e9f;
    /* Outer L-bracket */
    d = fminf(d, dist_to_seg2d(u, v, 0.0f, 0.0f, 0.66f, 0.0f));
    d = fminf(d, dist_to_seg2d(u, v, 0.0f, 0.0f, 0.0f, 0.66f));
    /* Stepped spiral hook along X arm */
    d = fminf(d, dist_to_seg2d(u, v, 0.66f, 0.0f, 0.66f, 0.18f));
    d = fminf(d, dist_to_seg2d(u, v, 0.66f, 0.18f, 0.36f, 0.18f));
    d = fminf(d, dist_to_seg2d(u, v, 0.36f, 0.18f, 0.36f, 0.09f));
    d = fminf(d, dist_to_seg2d(u, v, 0.36f, 0.09f, 0.54f, 0.09f));
    /* Stepped spiral hook along Z arm */
    d = fminf(d, dist_to_seg2d(u, v, 0.0f, 0.66f, 0.18f, 0.66f));
    d = fminf(d, dist_to_seg2d(u, v, 0.18f, 0.66f, 0.18f, 0.36f));
    d = fminf(d, dist_to_seg2d(u, v, 0.18f, 0.36f, 0.09f, 0.36f));
    d = fminf(d, dist_to_seg2d(u, v, 0.09f, 0.36f, 0.09f, 0.54f));
    /* Inner nested square key in the corner pocket */
    d = fminf(d, dist_to_seg2d(u, v, 0.10f, 0.10f, 0.28f, 0.10f));
    d = fminf(d, dist_to_seg2d(u, v, 0.10f, 0.10f, 0.10f, 0.28f));
    d = fminf(d, dist_to_seg2d(u, v, 0.28f, 0.10f, 0.28f, 0.28f));
    d = fminf(d, dist_to_seg2d(u, v, 0.10f, 0.28f, 0.28f, 0.28f));
    d = fminf(d, dist_to_seg2d(u, v, 0.18f, 0.18f, 0.22f, 0.18f));
    return 1.0f - smoothstepf(0.008f, 0.008f + px_w * 1.4f, d);
}

static uint32_t ground_sig[2];

static uint32_t scenery_sig(void)
{
    const Map *m = &g.s.map;
    uint32_t h = (2166136261u ^ m->ntlines ^ ((uint32_t)m->nlabels << 8)) * 16777619u;
    for (const char *c = m->title; *c; c++)
        h = (h ^ (uint8_t)*c) * 16777619u;
    for (int k = 0; k < m->nlabels; k++)
        for (const char *c = m->label_text[k]; *c; c++)
            h = (h ^ (uint8_t)*c) * 16777619u;
    for (int k = 0; k < m->ntlines; k++)
        for (int i = 0; i < m->tline_n[k]; i++) {
            h = (h ^ (uint32_t)(int32_t)lrintf(m->tline_x[k][i] * 1000.0f)) * 16777619u;
            h = (h ^ (uint32_t)(int32_t)lrintf(m->tline_y[k][i] * 1000.0f)) * 16777619u;
        }
    return h;
}

static void ensure_ground_tex(bool gf)
{
    int idx = gf ? 1 : 0;
    {
        int gi = gf ? 1 : 0;
        uint32_t sig = scenery_sig();
        if (ground_tex[gi].id != 0 && ground_sig[gi] != sig) {
            UnloadTexture(ground_tex[gi]);
            ground_tex[gi].id = 0;
        }
        ground_sig[gi] = sig;
    }
    if (ground_tex[idx].id != 0)
        return;

    const int S = GROUND_TEX_SZ;
    const float world_span = 10.0f;
    const float px_w = world_span / (float)S;

    float *elev = malloc((size_t)S * (size_t)S * sizeof *elev);
    Color *pix = malloc((size_t)S * (size_t)S * sizeof *pix);
    if (!elev || !pix) {
        free(elev);
        free(pix);
        return;
    }

    /* Pass 1: continuous topographic elevation field (basin open in center, mountains near edges/corners) */
    for (int py = 0; py < S; py++) {
        float wz = (((float)py + 0.5f) / (float)S - 0.5f) * world_span;
        for (int px = 0; px < S; px++) {
            float wx = (((float)px + 0.5f) / (float)S - 0.5f) * world_span;
            float n = map_fbm(wx * 0.42f + 1.85f, wz * 0.42f - 0.75f, 4, 101u);
            float detail = map_fbm(wx * 1.25f - 3.1f, wz * 1.25f + 2.4f, 2, 317u);
            float r_norm = sqrtf(wx * wx + wz * wz) / 6.8f;
            float corner_lift = smoothstepf(0.42f, 1.02f, r_norm);
            float e = n * 0.68f + detail * 0.12f + corner_lift * 0.44f;
            elev[(size_t)py * (size_t)S + (size_t)px] = e;
        }
    }

    /* sea polygons of named maps, in world units */
    const Map *gm = &g.s.map;
    bool named = gm->title[0] != '\0';
    static float sea_x[4][MAX_TLINE_PTS], sea_z[4][MAX_TLINE_PTS];
    int sea_n[4], nsea = 0;
    for (int k = 0; k < gm->ntlines && nsea < 4; k++) {
        if (gm->tline_kind[k] != TLINE_SEA || gm->tline_n[k] < 3)
            continue;
        for (int i = 0; i < gm->tline_n[k]; i++) {
            sea_x[nsea][i] = (gm->tline_x[k][i] - 0.5f) * map_span();
            sea_z[nsea][i] = (gm->tline_y[k][i] - 0.5f) * map_span();
        }
        sea_n[nsea++] = gm->tline_n[k];
    }

    /* Pass 2: render antique cartographic paper/sand, ink mountains, contours, river, compass & Huiwen border */
    for (int py = 0; py < S; py++) {
        float wz = (((float)py + 0.5f) / (float)S - 0.5f) * world_span;
        int ym = py > 0 ? py - 1 : 0;
        int yp = py < S - 1 ? py + 1 : S - 1;
        for (int px = 0; px < S; px++) {
            float wx = (((float)px + 0.5f) / (float)S - 0.5f) * world_span;
            int xm = px > 0 ? px - 1 : 0;
            int xp = px < S - 1 ? px + 1 : S - 1;
            size_t o = (size_t)py * (size_t)S + (size_t)px;

            float e = elev[o];
            float gx = (elev[(size_t)py * (size_t)S + (size_t)xp] - elev[(size_t)py * (size_t)S + (size_t)xm]) * 0.5f;
            float gy = (elev[(size_t)yp * (size_t)S + (size_t)px] - elev[(size_t)ym * (size_t)S + (size_t)px]) * 0.5f;
            float grad = sqrtf(gx * gx + gy * gy) + 1e-5f;

            /* 1. Base Xuan paper or obsidian sand grain + aged patina vignette */
            float r_c, g_c, b_c;
            float r_edge = fmaxf(fabsf(wx), fabsf(wz)) / 5.0f;
            float vig = smoothstepf(0.60f, 1.02f, r_edge);
            float mottling = map_fbm(wx * 0.65f + 4.2f, wz * 0.65f - 2.7f, 3, 521u) - 0.5f;
            if (gf) {
                float fiber = (map_vnoise(wx * 22.0f, wz * 3.2f, 701u) - 0.5f) * 7.0f +
                              (map_vnoise(wx * 3.2f, wz * 22.0f, 733u) - 0.5f) * 6.0f +
                              (map_vnoise(wx * 48.0f, wz * 48.0f, 769u) - 0.5f) * 4.5f;
                r_c = 236.0f + mottling * 14.0f + fiber - vig * 18.0f;
                g_c = 226.0f + mottling * 12.0f + fiber * 0.95f - vig * 20.0f;
                b_c = 204.0f + mottling * 10.0f + fiber * 0.85f - vig * 22.0f;
            } else {
                float grain = (map_vnoise(wx * 36.0f, wz * 36.0f, 811u) - 0.5f) * 6.5f +
                              (map_vnoise(wx * 14.0f, wz * 14.0f, 829u) - 0.5f) * 5.0f;
                float center_glow = 1.0f - smoothstepf(0.0f, 5.2f, sqrtf(wx * wx + wz * wz));
                r_c = 22.0f + mottling * 8.0f + grain + center_glow * 8.0f - vig * 6.0f;
                g_c = 18.0f + mottling * 6.5f + grain * 0.9f + center_glow * 6.0f - vig * 5.0f;
                b_c = 15.0f + mottling * 5.0f + grain * 0.8f + center_glow * 3.5f - vig * 4.0f;
            }

            /* 2. Soft ink-wash mountain tinting + directional hillshade */
            float hill = smoothstepf(0.46f, 0.92f, e);
            float shade = (-gx * 0.65f - gy * 0.65f) / (grad + 0.004f);
            if (hill > 0.001f) {
                if (gf) {
                    /* mineral blue-green celadon & tea-wash terrain relief */
                    float tr = 184.0f - hill * 34.0f + shade * 14.0f;
                    float tg = 196.0f - hill * 26.0f + shade * 14.0f;
                    float tb = 176.0f - hill * 22.0f + shade * 12.0f;
                    blend_rgb(&r_c, &g_c, &b_c, tr, tg, tb, hill * 0.34f);
                } else {
                    float tr = 46.0f + hill * 24.0f + shade * 10.0f;
                    float tg = 37.0f + hill * 18.0f + shade * 8.0f;
                    float tb = 26.0f + hill * 11.0f + shade * 5.0f;
                    blend_rgb(&r_c, &g_c, &b_c, tr, tg, tb, hill * 0.36f);
                }
            }

            /* 3. Crisp anti-aliased cartographic contour lines */
            float river_hw = 0.16f;
            float river_d = sample_river_dist(wx, wz, &river_hw);
            float river_mask = smoothstepf(river_hw * 0.95f, river_hw * 1.45f, river_d);
            float inside_frame = 1.0f - smoothstepf(4.64f, 4.74f, fmaxf(fabsf(wx), fabsf(wz)));

            float levels = e * 13.0f;
            float nearest = floorf(levels + 0.5f);
            float dist_px = fabsf(levels - nearest) / (grad * 13.0f);
            bool major = (((int)nearest) % 3) == 0;
            float c_alpha = (1.0f - smoothstepf(0.45f, major ? 1.55f : 1.15f, dist_px)) * river_mask * inside_frame;
            if (c_alpha > 0.001f) {
                float strength = major ? (gf ? 0.24f : 0.20f) : (gf ? 0.11f : 0.09f);
                if (gf)
                    blend_rgb(&r_c, &g_c, &b_c, 96.0f, 88.0f, 72.0f, c_alpha * strength);
                else
                    blend_rgb(&r_c, &g_c, &b_c, 152.0f, 122.0f, 76.0f, c_alpha * strength);
            }

            /* 4. Winding ink-wash river with banks and delicate water ripples */
            if (river_d < river_hw * 2.2f) {
                /* outer moist shoal wash */
                float bank_wash = (1.0f - smoothstepf(river_hw, river_hw * 2.15f, river_d)) * inside_frame;
                if (gf)
                    blend_rgb(&r_c, &g_c, &b_c, 198.0f, 206.0f, 194.0f, bank_wash * 0.35f);
                else
                    blend_rgb(&r_c, &g_c, &b_c, 34.0f, 46.0f, 48.0f, bank_wash * 0.35f);

                /* water body */
                float water = (1.0f - smoothstepf(river_hw - px_w * 1.4f, river_hw + px_w * 1.4f, river_d)) * inside_frame;
                if (water > 0.001f) {
                    float depth_t = 1.0f - fminf(1.0f, river_d / fmaxf(0.01f, river_hw));
                    if (gf) {
                        float wr = 186.0f - depth_t * 24.0f;
                        float wg = 208.0f - depth_t * 16.0f;
                        float wb = 202.0f - depth_t * 10.0f;
                        blend_rgb(&r_c, &g_c, &b_c, wr, wg, wb, water * 0.88f);
                    } else {
                        float wr = 20.0f - depth_t * 5.0f;
                        float wg = 36.0f - depth_t * 4.0f;
                        float wb = 44.0f + depth_t * 4.0f;
                        blend_rgb(&r_c, &g_c, &b_c, wr, wg, wb, water * 0.90f);
                    }
                    /* delicate traditional ripple strokes parallel to banks */
                    float rip_phase = sinf(river_d * 48.0f) * sinf((wx + wz) * 3.8f + 0.7f);
                    float rip = smoothstepf(0.68f, 0.96f, rip_phase) * water * (1.0f - depth_t * 0.45f);
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 240.0f, 244.0f, 236.0f, rip * 0.42f);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 92.0f, 134.0f, 140.0f, rip * 0.30f);
                }

                /* crisp ink/bronze shoreline stroke */
                float shore = (1.0f - smoothstepf(0.0f, px_w * 1.8f, fabsf(river_d - river_hw))) * inside_frame;
                if (shore > 0.001f) {
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 86.0f, 102.0f, 96.0f, shore * 0.48f);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 128.0f, 112.0f, 78.0f, shore * 0.42f);
                }
            }

            /* 4b. Sea ("sea" polygons on named maps): flat wash, coast ink line, wave lines along the shore */
            if (nsea > 0 && inside_frame > 0.01f) {
                float coast = 1e9f;
                bool in_sea = false;
                for (int q = 0; q < nsea; q++) {
                    bool in = false;
                    for (int i = 0, j = sea_n[q] - 1; i < sea_n[q]; j = i++) {
                        float xi = sea_x[q][i], zi = sea_z[q][i], xj = sea_x[q][j], zj = sea_z[q][j];
                        if ((zi > wz) != (zj > wz) && wx < (xj - xi) * (wz - zi) / (zj - zi) + xi)
                            in = !in;
                        float dd = dist_to_seg2d(wx, wz, xi, zi, xj, zj);
                        if (dd < coast)
                            coast = dd;
                    }
                    in_sea = in_sea || in;
                }
                if (in_sea) {
                    float body = smoothstepf(0.0f, px_w * 1.5f, coast) * inside_frame;
                    float deep = smoothstepf(0.05f, 0.9f, coast);
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 196.0f - deep * 26.0f, 212.0f - deep * 18.0f, 206.0f - deep * 8.0f, body * 0.85f);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 18.0f, 34.0f - deep * 4.0f, 44.0f + deep * 6.0f, body * 0.90f);
                    /* wave lines parallel to the coast, fading out to sea, broken into strokes */
                    float wave = smoothstepf(0.80f, 0.97f, sinf(coast * 34.0f)) *
                                 smoothstepf(0.15f, 0.55f, sinf(wx * 2.3f + wz * 3.1f + coast * 5.0f) * 0.5f + 0.5f) *
                                 (1.0f - smoothstepf(0.2f, 1.1f, coast)) * body;
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 120.0f, 138.0f, 136.0f, wave * 0.50f);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 90.0f, 120.0f, 120.0f, wave * 0.40f);
                }
                float line = (1.0f - smoothstepf(px_w * 0.6f, px_w * 2.0f, coast)) * inside_frame;
                if (line > 0.001f) {
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 92.0f, 96.0f, 88.0f, line * 0.60f);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 150.0f, 130.0f, 84.0f, line * 0.55f);
                }
            }

            /* 5. Subtle Jili Huafang dotted grid + intersection crosshairs (not on named maps: they are maps of
             * a real land, not a game board) */
            if (inside_frame > 0.01f && !named) {
                float fx = fabsf(wx - floorf(wx + 0.5f));
                float fz = fabsf(wz - floorf(wz + 0.5f));
                float gx_ln = 1.0f - smoothstepf(0.0f, px_w * 1.15f, fx);
                float gz_ln = 1.0f - smoothstepf(0.0f, px_w * 1.15f, fz);
                float dash_x = smoothstepf(0.20f, 0.45f, sinf(wz * 26.0f));
                float dash_z = smoothstepf(0.20f, 0.45f, sinf(wx * 26.0f));
                float g_line = fmaxf(gx_ln * dash_x, gz_ln * dash_z) * 0.09f;
                float cross = fmaxf(gx_ln * (1.0f - smoothstepf(0.045f, 0.065f, fz)),
                                    gz_ln * (1.0f - smoothstepf(0.045f, 0.065f, fx))) *
                              0.22f;
                float ga = fmaxf(g_line, cross) * inside_frame;
                if (ga > 0.001f) {
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 108.0f, 88.0f, 64.0f, ga);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 166.0f, 134.0f, 82.0f, ga * 0.90f);
                }
            }

            /* 6. Central antique compass rose (8-point star + graduated rings) */
            float rad = sqrtf(wx * wx + wz * wz);
            if (rad < 1.85f && !named) {
                float ang = atan2f(wz, wx);
                float comp_a = 0.0f;
                float ring1 = 1.0f - smoothstepf(0.004f, 0.004f + px_w * 1.4f, fabsf(rad - 1.62f));
                float ring2 = 1.0f - smoothstepf(0.003f, 0.003f + px_w * 1.3f, fabsf(rad - 1.53f));
                float ring3 = 1.0f - smoothstepf(0.003f, 0.003f + px_w * 1.3f, fabsf(rad - 0.92f));
                float ring4 = 1.0f - smoothstepf(0.004f, 0.004f + px_w * 1.3f, fabsf(rad - 0.22f));
                comp_a = fmaxf(comp_a, ring1 * 0.26f);
                comp_a = fmaxf(comp_a, ring2 * 0.18f);
                comp_a = fmaxf(comp_a, ring3 * 0.14f);
                comp_a = fmaxf(comp_a, ring4 * 0.24f);

                /* 32 graduation ticks between r=1.53 and r=1.62 */
                if (rad >= 1.50f && rad <= 1.65f) {
                    float sector = ang / (2.0f * CAM_PI / 32.0f);
                    float tick_d = fabsf(sector - floorf(sector + 0.5f)) * (2.0f * CAM_PI / 32.0f) * rad;
                    int tick_i = ((int)floorf(sector + 0.5f) % 32 + 32) % 32;
                    bool maj_tick = (tick_i % 4) == 0;
                    float tick_r0 = maj_tick ? 1.44f : 1.53f;
                    if (rad >= tick_r0 && rad <= 1.62f) {
                        float ta = 1.0f - smoothstepf(0.002f, 0.002f + px_w * 1.2f, tick_d);
                        comp_a = fmaxf(comp_a, ta * (maj_tick ? 0.26f : 0.16f));
                    }
                }

                /* 8-point faceted compass star (cardinal longer than intercardinal) */
                if (rad > 0.02f && rad < 1.52f) {
                    float sector8 = ang / (CAM_PI * 0.25f);
                    int idx8 = ((int)floorf(sector8 + 0.5f) % 8 + 8) % 8;
                    float da = (sector8 - floorf(sector8 + 0.5f)) * (CAM_PI * 0.25f);
                    float tip_r = (idx8 % 2 == 0) ? 1.48f : 1.06f;
                    float base_w = (idx8 % 2 == 0) ? 0.24f : 0.17f;
                    if (rad <= tip_r) {
                        float half_ang = atan2f(base_w * (1.0f - rad / tip_r), rad + 0.001f);
                        float edge_d = (half_ang - fabsf(da)) * rad;
                        float star = smoothstepf(-px_w * 1.2f, px_w * 1.2f, edge_d);
                        if (star > 0.001f) {
                            /* split each needle into dark/light halves like engraved brass */
                            float side_a = (da >= 0.0f) ? 0.18f : 0.08f;
                            comp_a = fmaxf(comp_a, star * side_a);
                        }
                        float outline = 1.0f - smoothstepf(0.0f, px_w * 1.5f, fabsf(edge_d));
                        comp_a = fmaxf(comp_a, outline * 0.22f);
                    }
                }

                /* subtle center dot */
                float cdot = 1.0f - smoothstepf(0.055f, 0.055f + px_w * 1.5f, rad);
                comp_a = fmaxf(comp_a, cdot * 0.30f);

                if (comp_a > 0.001f) {
                    if (gf)
                        blend_rgb(&r_c, &g_c, &b_c, 92.0f, 68.0f, 44.0f, comp_a);
                    else
                        blend_rgb(&r_c, &g_c, &b_c, 198.0f, 158.0f, 84.0f, comp_a);
                }
            }

            /* 7. Antique double framing lines + four-corner Huiwen cloud-scroll ornaments */
            float ax = fabsf(wx), az = fabsf(wz);
            float m_edge = fmaxf(ax, az);
            float f_outer = 1.0f - smoothstepf(0.006f, 0.006f + px_w * 1.5f, fabsf(m_edge - 4.84f));
            float f_inner = 1.0f - smoothstepf(0.004f, 0.004f + px_w * 1.3f, fabsf(m_edge - 4.74f));
            float hw_a = corner_huiwen_alpha(4.74f - ax, 4.74f - az, px_w);
            /* tiny diamond ticks at midpoints of the 4 sides */
            float mid_d = fminf(fabsf(ax) + fabsf(az - 4.79f), fabsf(az) + fabsf(ax - 4.79f));
            float mid_a = 1.0f - smoothstepf(0.055f, 0.055f + px_w * 1.5f, mid_d);
            float frame_a = fmaxf(fmaxf(f_outer * 0.50f, f_inner * 0.34f), fmaxf(hw_a * 0.44f, mid_a * 0.46f));
            if (frame_a > 0.001f) {
                if (gf)
                    blend_rgb(&r_c, &g_c, &b_c, 68.0f, 52.0f, 36.0f, frame_a);
                else
                    blend_rgb(&r_c, &g_c, &b_c, 192.0f, 154.0f, 86.0f, frame_a);
            }

            int ri = (int)fmaxf(0.0f, fminf(255.0f, r_c));
            int gi = (int)fmaxf(0.0f, fminf(255.0f, g_c));
            int bi = (int)fmaxf(0.0f, fminf(255.0f, b_c));
            pix[o] = (Color){(unsigned char)ri, (unsigned char)gi, (unsigned char)bi, 255};
        }
    }

    /* Place names ("label" lines): large pale ink characters painted into the paper, like a hand-drawn map */
    for (int k = 0; k < gm->nlabels; k++) {
        int lpx = (int)(gm->label_size[k] * map_span() / world_span * (float)S + 0.5f);
        if (lpx < 8)
            continue;
        Image t = font_text_image(gm->label_text[k], lpx);
        if (!t.data)
            continue;
        ImageFormat(&t, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        const Color *tp = t.data;
        float cx = ((gm->label_x[k] - 0.5f) * map_span() / world_span + 0.5f) * (float)S;
        float cy = ((gm->label_y[k] - 0.5f) * map_span() / world_span + 0.5f) * (float)S;
        int x0 = (int)(cx - (float)t.width * 0.5f), y0 = (int)(cy - (float)t.height * 0.5f);
        /* small labels (rivers, mountains, seas) a little lighter than the states' names */
        float strength = gm->label_size[k] >= 0.07f ? (gf ? 0.30f : 0.26f) : (gf ? 0.42f : 0.36f);
        for (int y = 0; y < t.height; y++) {
            int py = y0 + y;
            if (py < 0 || py >= S)
                continue;
            for (int x = 0; x < t.width; x++) {
                int px = x0 + x;
                if (px < 0 || px >= S)
                    continue;
                float a = (float)tp[y * t.width + x].a / 255.0f * strength;
                if (a <= 0.002f)
                    continue;
                Color *c = &pix[(size_t)py * (size_t)S + (size_t)px];
                float r = c->r, gg = c->g, b = c->b;
                if (gf)
                    blend_rgb(&r, &gg, &b, 52.0f, 40.0f, 30.0f, a);
                else
                    blend_rgb(&r, &gg, &b, 214.0f, 176.0f, 100.0f, a);
                *c = (Color){(unsigned char)r, (unsigned char)gg, (unsigned char)b, 255};
            }
        }
        UnloadImage(t);
    }

    Image img = {
        .data = pix,
        .width = S,
        .height = S,
        .mipmaps = 1,
        .format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8,
    };
    Texture2D tex = LoadTextureFromImage(img);
    if (tex.id != 0) {
        GenTextureMipmaps(&tex);
        SetTextureFilter(tex, TEXTURE_FILTER_TRILINEAR);
        SetTextureWrap(tex, TEXTURE_WRAP_CLAMP);
    }
    ground_tex[idx] = tex;
    free(elev);
    free(pix);
}

static void ensure_terr_tables(void)
{
    if (terr_warp_x && terr_warp_z && terr_grain && terr_pixels)
        return;
    const int S = TERR_TEX_SZ;
    size_t n = (size_t)S * (size_t)S;
    terr_warp_x = malloc(n * sizeof *terr_warp_x);
    terr_warp_z = malloc(n * sizeof *terr_warp_z);
    terr_grain = malloc(n * sizeof *terr_grain);
    terr_pixels = calloc(n, sizeof *terr_pixels);
    if (!terr_warp_x || !terr_warp_z || !terr_grain || !terr_pixels)
        return;

    for (int py = 0; py < S; py++) {
        float wz = (((float)py + 0.5f) / (float)S - 0.5f) * 10.0f;
        for (int px = 0; px < S; px++) {
            float wx = (((float)px + 0.5f) / (float)S - 0.5f) * 10.0f;
            size_t o = (size_t)py * (size_t)S + (size_t)px;
            /* Organic low-frequency domain warping so territory borders curve naturally */
            terr_warp_x[o] = (map_fbm(wx * 0.58f + 2.3f, wz * 0.58f - 1.4f, 3, 911u) - 0.5f) * 0.48f;
            terr_warp_z[o] = (map_fbm(wx * 0.58f - 3.7f, wz * 0.58f + 4.1f, 3, 953u) - 0.5f) * 0.48f;
            /* Soft ink-wash mottling variation for interior territory tint */
            terr_grain[o] = 0.84f + map_fbm(wx * 1.4f + 0.9f, wz * 1.4f - 2.1f, 2, 991u) * 0.32f;
        }
    }
}

static uint64_t compute_territory_sig(void)
{
    const Map *m = &g.s.map;
    uint64_t h = 1469598103934665603ULL;
    h ^= (uint64_t)(theme_is_gufeng() ? 1 : 0);
    h *= 1099511628211ULL;
    h ^= (uint64_t)m->n;
    h *= 1099511628211ULL;
    for (int r = 0; r < m->n; r++) {
        uint64_t own = (uint64_t)(g.s.world.region[r].owner + 2);
        uint64_t vis = (uint64_t)(region_visible(r) ? 1 : 0);
        uint64_t hq = (uint64_t)(m->type[r] == REGION_HQ ? 1 : 0);
        uint64_t qx = (uint64_t)(int)floorf(m->x[r] * 1000.0f + 0.5f);
        uint64_t qy = (uint64_t)(int)floorf(m->y[r] * 1000.0f + 0.5f);
        h ^= (own << 24) ^ (vis << 20) ^ (hq << 18) ^ (qx << 9) ^ qy;
        h *= 1099511628211ULL;
    }
    return h;
}

static void update_territory_tex(void)
{
    const Map *m = &g.s.map;
    if (m->n <= 0)
        return;
    ensure_terr_tables();
    if (!terr_warp_x || !terr_warp_z || !terr_grain || !terr_pixels)
        return;

    uint64_t sig = compute_territory_sig();
    if (terr_cache_valid && terr_tex.id != 0 && sig == terr_cache_sig)
        return;

    const int S = TERR_TEX_SZ;
    bool gf = theme_is_gufeng();
    float b_rad = base_rad_3d();
    float max_reach = fmaxf(1.85f, fminf(2.95f, b_rad * 4.7f));

    float cx[MAX_R], cz[MAX_R], reach[MAX_R];
    int own[MAX_R];
    bool vis[MAX_R];
    Color pcol[MAX_P];
    bool any_owned = false;

    for (int k = 0; k < MAX_P; k++)
        pcol[k] = player_color(k);
    for (int r = 0; r < m->n; r++) {
        Vector3 p = castle_pos_3d(r, 0.0f);
        cx[r] = p.x;
        cz[r] = p.z;
        own[r] = g.s.world.region[r].owner;
        vis[r] = region_visible(r);
        reach[r] = m->type[r] == REGION_HQ ? max_reach * 1.12f : max_reach;
        if (own[r] >= 0)
            any_owned = true;
    }

    if (!any_owned) {
        memset(terr_pixels, 0, (size_t)S * (size_t)S * sizeof *terr_pixels);
    } else {
        float foot_r = b_rad * 1.48f;
        float foot_inv = 1.0f / (foot_r * foot_r);

        for (int py = 0; py < S; py++) {
            float wz = (((float)py + 0.5f) / (float)S - 0.5f) * 10.0f;
            float az = fabsf(wz);
            for (int px = 0; px < S; px++) {
                float wx = (((float)px + 0.5f) / (float)S - 0.5f) * 10.0f;
                size_t o = (size_t)py * (size_t)S + (size_t)px;

                float frame_fade = 1.0f - smoothstepf(4.56f, 4.73f, fmaxf(fabsf(wx), az));
                if (frame_fade <= 0.001f) {
                    terr_pixels[o] = (Color){0, 0, 0, 0};
                    continue;
                }

                float qx = wx + terr_warp_x[o];
                float qz = wz + terr_warp_z[o];

                int best_r = -1;
                float best_d2 = 1e9f;
                for (int r = 0; r < m->n; r++) {
                    float dx = qx - cx[r], dz = qz - cz[r];
                    float d2 = dx * dx + dz * dz;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        best_r = r;
                    }
                }

                if (best_r < 0 || own[best_r] < 0) {
                    terr_pixels[o] = (Color){0, 0, 0, 0};
                    continue;
                }

                int o1 = own[best_r];
                float d1 = sqrtf(best_d2);

                /* Find nearest region belonging to any other faction (including neutral) so
                 * adjacent castles of the SAME owner merge into one seamless contiguous domain. */
                float diff_d2 = 1e9f;
                bool diff_enemy = false;
                for (int r = 0; r < m->n; r++) {
                    if (own[r] == o1)
                        continue;
                    float dx = qx - cx[r], dz = qz - cz[r];
                    float d2 = dx * dx + dz * dz;
                    if (d2 < diff_d2) {
                        diff_d2 = d2;
                        diff_enemy = (own[r] >= 0);
                    }
                }

                float outer_d = reach[best_r] - d1;
                if (outer_d <= 0.0f) {
                    terr_pixels[o] = (Color){0, 0, 0, 0};
                    continue;
                }

                float edge_d = diff_d2 < 1e8f ? (sqrtf(diff_d2) - d1) * 0.5f : 10.0f;
                bool is_frontier = (edge_d <= outer_d);
                float bd = is_frontier ? edge_d : outer_d;

                /* Soft outer feathering so no hard pixel steps appear */
                float mask = smoothstepf(0.0f, 0.048f, bd) * frame_fade;
                if (mask <= 0.001f) {
                    terr_pixels[o] = (Color){0, 0, 0, 0};
                    continue;
                }

                bool v1 = vis[best_r];
                float vis_mul = v1 ? 1.0f : 0.46f;

                /* 1. Soft watercolor interior wash (stronger near castle, subtle outward) */
                float core = 0.58f + 0.42f * expf(-best_d2 / (reach[best_r] * reach[best_r] * 0.30f));
                float fill_a = (gf ? 0.135f : 0.125f) * core * terr_grain[o] * vis_mul;

                /* 2. Cartographic inner-border wash band along the territory perimeter */
                float band_w = is_frontier && diff_enemy ? 7.2f : 5.8f;
                float band_a = expf(-bd * band_w) * (gf ? 0.19f : 0.17f) * vis_mul;

                /* 3. Crisp national frontier line (solid between rivals, refined dashes toward neutral/edge) */
                float line_band = 1.0f - smoothstepf(0.0f, 0.028f, fabsf(bd - 0.036f));
                float line_a = 0.0f;
                if (line_band > 0.001f) {
                    if (is_frontier && diff_enemy) {
                        line_a = line_band * (gf ? 0.58f : 0.56f) * vis_mul;
                    } else {
                        /* elegant dashed frontier along neutral / uncontested outer rim */
                        float dash = smoothstepf(-0.10f, 0.25f, sinf((wx * 9.5f - wz * 9.5f) + terr_warp_x[o] * 14.0f));
                        line_a = line_band * dash * (gf ? 0.36f : 0.32f) * vis_mul;
                    }
                }

                /* 4. Gentle unwarped foot glow directly beneath the castle base */
                float rdx = wx - cx[best_r], rdz = wz - cz[best_r];
                float foot_a = expf(-(rdx * rdx + rdz * rdz) * foot_inv * 1.45f) * (gf ? 0.12f : 0.11f) * vis_mul;

                float alpha = (fill_a + band_a + foot_a) * mask + line_a * frame_fade;
                if (alpha > 0.72f)
                    alpha = 0.72f;

                Color base_c = pcol[o1 % MAX_P];
                /* Slightly deepen the frontier line in gufeng or brighten it in dark bronze theme */
                float cr = (float)base_c.r;
                float cg = (float)base_c.g;
                float cb = (float)base_c.b;
                if (line_a > 0.01f) {
                    float lt = fminf(1.0f, line_a / fmaxf(0.02f, alpha));
                    if (gf) {
                        cr = cr * (1.0f - lt * 0.24f);
                        cg = cg * (1.0f - lt * 0.24f);
                        cb = cb * (1.0f - lt * 0.24f);
                    } else {
                        cr = cr + (255.0f - cr) * (lt * 0.24f);
                        cg = cg + (255.0f - cg) * (lt * 0.24f);
                        cb = cb + (255.0f - cb) * (lt * 0.24f);
                    }
                }

                terr_pixels[o] = (Color){
                    (unsigned char)fmaxf(0.0f, fminf(255.0f, cr)),
                    (unsigned char)fmaxf(0.0f, fminf(255.0f, cg)),
                    (unsigned char)fmaxf(0.0f, fminf(255.0f, cb)),
                    (unsigned char)fmaxf(0.0f, fminf(255.0f, alpha * 255.0f)),
                };
            }
        }
    }

    if (terr_tex.id == 0) {
        Image img = {
            .data = terr_pixels,
            .width = S,
            .height = S,
            .mipmaps = 1,
            .format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8,
        };
        terr_tex = LoadTextureFromImage(img);
        if (terr_tex.id != 0) {
            SetTextureFilter(terr_tex, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(terr_tex, TEXTURE_WRAP_CLAMP);
        }
    } else {
        UpdateTexture(terr_tex, terr_pixels);
    }

    terr_cache_sig = sig;
    terr_cache_valid = true;
}

static void draw_ground_quad_3d(Texture2D tex, float y, float half_size, Color tint)
{
    if (tex.id == 0)
        return;
    rlCheckRenderBatchLimit(4);
    rlSetTexture(tex.id);
    rlBegin(RL_QUADS);
    rlColor4ub(tint.r, tint.g, tint.b, tint.a);
    rlNormal3f(0.0f, 1.0f, 0.0f);
    rlTexCoord2f(0.0f, 0.0f);
    rlVertex3f(-half_size, y, -half_size);
    rlTexCoord2f(0.0f, 1.0f);
    rlVertex3f(-half_size, y, half_size);
    rlTexCoord2f(1.0f, 1.0f);
    rlVertex3f(half_size, y, half_size);
    rlTexCoord2f(1.0f, 0.0f);
    rlVertex3f(half_size, y, -half_size);
    rlEnd();
    rlSetTexture(0);
}

static void draw_table_3d(void)
{
    bool gf = theme_is_gufeng();
    Texture2D gtex = ground_tex[gf ? 1 : 0];

    if (gf) {
        /* rosewood / sandalwood scroll table base */
        DrawCubeV((Vector3){0.0f, -0.32f, 0.0f}, (Vector3){10.8f, 0.52f, 10.8f}, (Color){82, 50, 32, 255});
        DrawCubeWiresV((Vector3){0.0f, -0.32f, 0.0f}, (Vector3){10.8f, 0.52f, 10.8f}, Fade(C_BRONZE, 0.65f));

        /* carved rosewood rim bars around the Xuan paper map */
        Color rim = (Color){118, 74, 46, 255};
        DrawCubeV((Vector3){0.0f, -0.02f, -5.20f}, (Vector3){10.76f, 0.12f, 0.36f}, rim);
        DrawCubeV((Vector3){0.0f, -0.02f, 5.20f}, (Vector3){10.76f, 0.12f, 0.36f}, rim);
        DrawCubeV((Vector3){-5.20f, -0.02f, 0.0f}, (Vector3){0.36f, 0.12f, 10.04f}, rim);
        DrawCubeV((Vector3){5.20f, -0.02f, 0.0f}, (Vector3){0.36f, 0.12f, 10.04f}, rim);

        /* antique brass corner mounts */
        Color brass = (Color){178, 132, 62, 255};
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sz = -1; sz <= 1; sz += 2) {
                DrawCubeV((Vector3){(float)sx * 5.22f, 0.01f, (float)sz * 5.22f}, (Vector3){0.46f, 0.16f, 0.46f}, brass);
            }
        }

        /* warm aged Xuan paper slab backing + high-res antique cartography top surface */
        DrawCubeV((Vector3){0.0f, -0.036f, 0.0f}, (Vector3){10.0f, 0.06f, 10.0f}, (Color){236, 226, 204, 255});
        draw_ground_quad_3d(gtex, 0.000f, 5.0f, WHITE);

        /* decorative ink-wash corner mountains + miniature mountain pines */
        static const float hills[8][4] = {
            {-4.35f, -4.35f, 0.56f, 0.36f}, {-3.75f, -4.48f, 0.38f, 0.24f},
            {4.35f, -4.32f, 0.54f, 0.34f},  {4.48f, -3.72f, 0.36f, 0.22f},
            {-4.38f, 4.35f, 0.50f, 0.30f},  {-4.48f, 3.78f, 0.34f, 0.20f},
            {4.36f, 4.36f, 0.52f, 0.32f},   {3.76f, 4.46f, 0.36f, 0.22f},
        };
        for (int i = 0; i < 8; i++) {
            if (g.s.map.title[0] && hills[i][0] > 0.0f)
                continue; /* named maps: the east is sea (戰國七雄's 渤海 and 黃海) */
            draw_ink_hill_3d((Vector3){hills[i][0], 0.0f, hills[i][1]}, hills[i][2], hills[i][3]);
            if (i % 2 == 0) {
                float sx = hills[i][0] > 0 ? -0.42f : 0.42f;
                float sz = hills[i][1] > 0 ? -0.30f : 0.30f;
                draw_pine_tree_3d((Vector3){hills[i][0] + sx, 0.01f, hills[i][1] + sz}, 1.35f, true);
            }
        }
        return;
    }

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

    /* obsidian-warm sand slab backing + high-res engraved bronze cartography top surface */
    DrawCubeV((Vector3){0.0f, -0.036f, 0.0f}, (Vector3){10.0f, 0.06f, 10.0f}, (Color){20, 16, 13, 255});
    draw_ground_quad_3d(gtex, 0.000f, 5.0f, WHITE);
}

static void draw_road_3d(Vector3 a, Vector3 b, bool linked, Color link_c, int same_owner, bool any_vis)
{
    bool gf = theme_is_gufeng();
    Vector3 ra = {a.x, 0.016f, a.z};
    Vector3 rb = {b.x, 0.016f, b.z};
    Color under = gf ? (Color){184, 168, 142, 200} : (Color){12, 10, 8, 230};
    Color mid = gf ? (linked ? Fade(link_c, 0.50f) : Fade((Color){128, 106, 78, 255}, 0.45f))
                   : (linked ? Fade(link_c, 0.55f) : Fade(C_EDGE, 0.45f));
    draw_flat_bar_3d(ra, rb, linked ? 0.16f : 0.12f, 0.018f, under);
    draw_flat_bar_3d((Vector3){a.x, 0.026f, a.z}, (Vector3){b.x, 0.026f, b.z}, linked ? 0.10f : 0.075f, 0.012f, mid);

    /* segmented bronze/ink stone dashes */
    Vector3 d = {b.x - a.x, 0.0f, b.z - a.z};
    float len = sqrtf(d.x * d.x + d.z * d.z);
    if (len > 0.2f) {
        d.x /= len;
        d.z /= len;
        float dash = 0.22f, step = 0.38f;
        Color dc = linked ? link_c : (gf ? Fade((Color){68, 56, 44, 255}, 0.78f) : Fade(C_BRONZE, 0.72f));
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
                         Fade(player_color(same_owner), gf ? 0.45f : 0.35f));
    }
}

/* ---------- terrain castles (R2.11 關隘, R2.12 重鎮) ---------- */

/* One straight crenellated wall run from a to b (ground level), merlons capped in the owner's colour. */
static void draw_wall_run_3d(Vector3 a, Vector3 b, float thick, float h, Color wall_c, Color top_c, Color cap_c,
                             Color ink_edge)
{
    Vector3 d = {b.x - a.x, 0.0f, b.z - a.z};
    float len = sqrtf(d.x * d.x + d.z * d.z);
    if (len < 0.01f)
        return;
    draw_flat_bar_3d((Vector3){a.x, h * 0.5f, a.z}, (Vector3){b.x, h * 0.5f, b.z}, thick, h, wall_c);
    draw_flat_bar_3d((Vector3){a.x, h + 0.006f, a.z}, (Vector3){b.x, h + 0.006f, b.z}, thick * 1.18f, 0.012f, top_c);
    /* ink outline along the outer face, like the other castles' edge strokes */
    float nx = -d.z / len * thick * 0.5f, nz = d.x / len * thick * 0.5f;
    DrawLine3D((Vector3){a.x + nx, h, a.z + nz}, (Vector3){b.x + nx, h, b.z + nz}, ink_edge);
    DrawLine3D((Vector3){a.x - nx, h, a.z - nz}, (Vector3){b.x - nx, h, b.z - nz}, ink_edge);
    int nm = (int)(len / (thick * 1.6f));
    if (nm < 2)
        nm = 2;
    for (int i = 0; i < nm; i++) {
        float t0 = ((float)i + 0.15f) / (float)nm, t1 = ((float)i + 0.60f) / (float)nm;
        Vector3 m0 = {a.x + d.x * t0, h + 0.030f, a.z + d.z * t0}, m1 = {a.x + d.x * t1, h + 0.030f, a.z + d.z * t1};
        draw_flat_bar_3d(m0, m1, thick * 0.92f, 0.050f, cap_c);
    }
}

/* A small square watch tower with a pavilion cap, at the end of a wall run. */
static void draw_watch_tower_3d(Vector3 p, float hw, float h, Color stone_c, Color top_c, Color tile_c, Color ridge_c,
                                Color ink_edge)
{
    draw_frustum_box_3d(p.x, p.z, 0.0f, hw, hw, h, hw * 0.86f, hw * 0.86f, stone_c, top_c, ink_edge);
    draw_pavilion_cap_3d(p.x, p.z, h + 0.02f, hw * 1.25f, hw * 1.5f, tile_c, ridge_c, ink_edge);
}

/* 關隘: wing walls run out from both sides of the fortress across the approach from the map centre,
 * each ending in a watch tower - the castle reads as a gate in a long wall, the one way through.
 * 重鎮: a bigger castle inside an outer square city wall with a gate gap on every side and corner towers. */
static void draw_terrain_extras_3d(int r, Vector3 c, float rad, bool vis, Color owner_c, Color ink_edge)
{
    const Map *m = &g.s.map;
    int kind = m->kind[r];
    if (kind != KIND_PASS && kind != KIND_CITY)
        return;
    bool gf = theme_is_gufeng();
    bool owned = g.s.world.region[r].owner >= 0;
    Color stone = gf ? (vis ? (Color){168, 158, 138, 255} : (Color){170, 164, 152, 255})
                     : (vis ? (Color){62, 53, 43, 255} : (Color){32, 28, 24, 255});
    Color wall_c = ColorLerp(stone, owner_c, vis ? (owned ? 0.22f : 0.08f) : 0.06f);
    Color top_c = ColorLerp(wall_c, gf ? (Color){240, 232, 214, 255} : (Color){112, 98, 80, 255}, 0.30f);
    Color cap_c = vis && owned ? ColorLerp(wall_c, owner_c, 0.62f) : ColorLerp(wall_c, ink_edge, 0.20f);
    Color tile_c = gf ? (vis ? ColorLerp((Color){52, 72, 78, 255}, owner_c, 0.30f) : (Color){124, 126, 122, 255})
                      : (vis ? ColorLerp((Color){46, 52, 58, 255}, owner_c, 0.40f) : (Color){34, 32, 30, 255});
    Color ridge_c = vis ? (owned ? ColorLerp(owner_c, C_GOLD, 0.5f) : C_BRONZE) : C_EDGE;

    float ys = castle_y_scale(r);
    if (kind == KIND_PASS) {
        /* the wall runs across the line from this pass to the map centre */
        float dx = -c.x, dz = -c.z, dl = sqrtf(dx * dx + dz * dz);
        if (dl < 0.001f) {
            dx = 0.0f;
            dz = 1.0f;
        } else {
            dx /= dl;
            dz /= dl;
        }
        float px = -dz, pz = dx; /* perpendicular */
        float h = 0.26f * ys, thick = rad * 0.17f;
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            Vector3 a = {c.x + px * rad * 0.92f * (float)sgn, 0.0f, c.z + pz * rad * 0.92f * (float)sgn};
            Vector3 b = {c.x + px * rad * 1.85f * (float)sgn + dx * rad * 0.15f, 0.0f,
                         c.z + pz * rad * 1.85f * (float)sgn + dz * rad * 0.15f};
            draw_wall_run_3d(a, b, thick, h, wall_c, top_c, cap_c, ink_edge);
            draw_watch_tower_3d(b, rad * 0.17f, h + 0.10f * ys, stone, top_c, tile_c, ridge_c, ink_edge);
            /* the wall runs into a clump of mountains, lower than the castle so the castle stays the subject */
            Vector3 hc = {b.x + px * rad * 0.62f * (float)sgn - dx * rad * 0.12f, 0.0f,
                          b.z + pz * rad * 0.62f * (float)sgn - dz * rad * 0.12f};
            draw_hill_cluster_3d(hc, rad * 0.72f, 0.34f * ys, (uint32_t)(r * 2 + (sgn > 0)), 0.0f);
        }
    } else {
        float R = rad * 1.32f, h = 0.20f * ys, thick = rad * 0.13f, gap = rad * 0.28f;
        Vector3 k[4] = {{c.x - R, 0, c.z - R}, {c.x + R, 0, c.z - R}, {c.x + R, 0, c.z + R}, {c.x - R, 0, c.z + R}};
        for (int i = 0; i < 4; i++) {
            Vector3 a = k[i], b = k[(i + 1) % 4];
            Vector3 mid = {(a.x + b.x) * 0.5f, 0, (a.z + b.z) * 0.5f};
            float ex = b.x - a.x, ez = b.z - a.z, el = sqrtf(ex * ex + ez * ez);
            ex /= el;
            ez /= el;
            draw_wall_run_3d(a, (Vector3){mid.x - ex * gap, 0, mid.z - ez * gap}, thick, h, wall_c, top_c, cap_c,
                             ink_edge);
            draw_wall_run_3d((Vector3){mid.x + ex * gap, 0, mid.z + ez * gap}, b, thick, h, wall_c, top_c, cap_c,
                             ink_edge);
            /* gate towers either side of each gap */
            for (int sgn = -1; sgn <= 1; sgn += 2)
                draw_frustum_box_3d(mid.x + ex * gap * (float)sgn, mid.z + ez * gap * (float)sgn, 0.0f, thick * 0.9f,
                                    thick * 0.9f, h + 0.07f * ys, thick * 0.8f, thick * 0.8f, stone, cap_c, ink_edge);
        }
        for (int i = 0; i < 4; i++)
            draw_watch_tower_3d(k[i], rad * 0.16f, h + 0.12f * ys, stone, top_c, tile_c, ridge_c, ink_edge);
    }
}

/* ---------- every castle its own look (畫面 only: the rules never see any of this) ----------
 * The buildings come from the castle's name, so 許昌 is built the same on every map and every screen; the
 * surroundings come from what lies around it: by a river or the sea a jetty with a boat, under a mountain
 * range a crag, elsewhere a village, a pine grove, a pagoda or fields, and at a pass a grove or a beacon
 * tower. Ordinary castles, passes and great cities also differ in their tower, corner towers, wall and roof
 * glaze; the capitals keep their palace and differ in glaze and surroundings. Nothing here hints at a rule: a castle
 * that looks sturdier fights no better (R2.11 and R2.12 have their own marks). */
enum {
    LOOK_NONE = 0,
    LOOK_DOCK,    /* 碼頭: a jetty out to the water and a moored boat */
    LOOK_CRAG,    /* 山崖: rock spires and a pine behind the castle */
    LOOK_VILLAGE, /* 村落: a few houses and a field */
    LOOK_GROVE,   /* 松林 */
    LOOK_PAGODA,  /* 寶塔 */
    LOOK_FIELDS,  /* 田疇: a patchwork of paddies and wheat */
    LOOK_BEACON,  /* 烽火台 (passes) */
};

typedef struct {
    uint8_t tower;   /* 0 重簷箭樓, 1 三重樓閣, 2 雙鼓樓, 3 單簷大殿 */
    uint8_t drums;   /* round drum towers on the corners instead of square piers */
    uint8_t earth;   /* rammed-earth walls instead of grey brick */
    uint8_t tile;    /* roof glaze, 0..3 */
    uint8_t setting; /* LOOK_* */
    uint32_t seed;
    float sx, sz; /* the setting's centre (LOOK_DOCK: where the jetty starts), world coordinates */
    float wx, wz; /* LOOK_DOCK: where the jetty meets the water */
} CastleLook;

static uint32_t castle_name_seed(int r)
{
    const Map *m = &g.s.map;
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)m->label[r]; *p; p++)
        h = (h ^ *p) * 16777619u;
    if (!m->label[r][0])
        h ^= (uint32_t)(r + 1) * 2654435761u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

/* How far (x, z) is from open water: below 0 in a river or the sea. */
static float look_water_gap(float x, float z)
{
    float hw = 0.1f;
    float d = sample_river_dist(x, z, &hw) - hw;
    if (fmaxf(fabsf(x), fabsf(z)) > 4.6f)
        d = fmaxf(d, 0.5f); /* rivers fade out at the cloud frame */
    const Map *m = &g.s.map;
    for (int k = 0; k < m->ntlines; k++) {
        if (m->tline_kind[k] != TLINE_SEA || m->tline_n[k] < 3)
            continue;
        bool in = false;
        float coast = 1e9f;
        int n = m->tline_n[k];
        for (int i = 0, j = n - 1; i < n; j = i++) {
            float xi = (m->tline_x[k][i] - 0.5f) * map_span(), zi = (m->tline_y[k][i] - 0.5f) * map_span();
            float xj = (m->tline_x[k][j] - 0.5f) * map_span(), zj = (m->tline_y[k][j] - 0.5f) * map_span();
            if ((zi > z) != (zj > z) && x < (xj - xi) * (z - zi) / (zj - zi) + xi)
                in = !in;
            coast = fminf(coast, dist_to_seg2d(x, z, xi, zi, xj, zj));
        }
        d = fminf(d, in ? -coast : coast);
    }
    return d;
}

/* Room around (x, z) before another castle, a road or a pass wall: how big a thing castle `self` may put there. */
static float look_room(int self, float x, float z)
{
    const Map *m = &g.s.map;
    float room = 1e9f;
    for (int q = 0; q < m->n; q++) {
        Vector3 cq = castle_pos_3d(q, 0.0f);
        float rq = castle_rad_3d(q);
        float dq = sqrtf((x - cq.x) * (x - cq.x) + (z - cq.z) * (z - cq.z));
        room = fminf(room, dq - rq * (m->kind[q] == KIND_CITY ? 2.05f : q == self ? 1.25f : 1.45f));
        for (int e = 0; e < m->nadj[q]; e++) {
            int o = m->adj[q][e];
            if (o <= q)
                continue;
            Vector3 co = castle_pos_3d(o, 0.0f);
            room = fminf(room, dist_to_seg2d(x, z, cq.x, cq.z, co.x, co.z) - rq * 0.30f);
        }
        if (m->kind[q] == KIND_PASS) { /* the pass wall: see draw_terrain_extras_3d */
            float dx = -cq.x, dz = -cq.z, dl = sqrtf(dx * dx + dz * dz);
            if (dl < 0.001f) {
                dx = 0.0f;
                dz = 1.0f;
            } else {
                dx /= dl;
                dz /= dl;
            }
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                float ax = cq.x - dz * rq * 0.92f * (float)sgn, az = cq.z + dx * rq * 0.92f * (float)sgn;
                float bx = cq.x - dz * rq * 3.10f * (float)sgn + dx * rq * 0.18f;
                float bz = cq.z + dx * rq * 3.10f * (float)sgn + dz * rq * 0.18f;
                room = fminf(room, dist_to_seg2d(x, z, ax, az, bx, bz) - rq * 0.45f);
            }
        }
    }
    if (fmaxf(fabsf(x), fabsf(z)) > 4.5f)
        room = fminf(room, 4.7f - fmaxf(fabsf(x), fabsf(z)));
    return room;
}

static float look_range_dist(float x, float z)
{
    const Map *m = &g.s.map;
    float best = 1e9f;
    for (int k = 0; k < m->ntlines; k++) {
        if (m->tline_kind[k] != TLINE_RANGE)
            continue;
        for (int i = 0; i + 1 < m->tline_n[k]; i++) {
            float ax = (m->tline_x[k][i] - 0.5f) * map_span(), az = (m->tline_y[k][i] - 0.5f) * map_span();
            float bx = (m->tline_x[k][i + 1] - 0.5f) * map_span(), bz = (m->tline_y[k][i + 1] - 0.5f) * map_span();
            best = fminf(best, dist_to_seg2d(x, z, ax, az, bx, bz));
        }
    }
    return best;
}

static CastleLook castle_look(int r)
{
    const Map *m = &g.s.map;
    CastleLook L;
    memset(&L, 0, sizeof L);
    uint32_t s = castle_name_seed(r);
    bool hq = m->type[r] == REGION_HQ;
    int kind = m->kind[r];
    L.seed = s;
    int trait = m->trait[r];
    /* What looks sturdy, rich or martial is what is (R2.11-R2.13): round drum towers on a pass or a 要塞 (rammed
     * earth walls on a 要塞), glazed roofs only on a 富庶 castle or a great city, twin drum towers on a 兵營;
     * the rest - tower type of the others, which plain roof - comes from the name. */
    bool fort = trait == TRAIT_FORT;
    L.tower = (uint8_t)(kind == KIND_PASS || fort ? s % 3 : s % 4); /* a pass or fort is no hall */
    if (trait == TRAIT_BARRACKS)
        L.tower = 2;
    L.drums = (uint8_t)(kind == KIND_PASS || fort);
    L.earth = (uint8_t)fort;
    L.tile = (uint8_t)((s >> 7) & 1);           /* 青灰, 黛黑 */
    if (kind == KIND_CITY || trait == TRAIT_RICH)
        L.tile = (uint8_t)(2 + ((s >> 7) & 1)); /* 琉璃綠, 赭紅 */
    if (hq) {
        L.tower = 0;
        L.tile = (uint8_t)((s >> 7) % 4); /* the palace's own glaze (hq_glaze) */
    }

    Vector3 c = castle_pos_3d(r, 0.0f);
    float rad = castle_rad_3d(r);
    float ox = c.x, oz = c.z, ol = sqrtf(ox * ox + oz * oz); /* outwards, away from the map centre */
    if (ol < 0.001f) {
        ox = 0.0f;
        oz = -1.0f;
    } else {
        ox /= ol;
        oz /= ol;
    }

    /* 1. water near enough for a jetty: the shortest one that stays clear of roads (a 要塞 or 兵營 keeps its own
     * setting below; a 富庶 castle by the water is a port) */
    if (!fort && trait != TRAIT_BARRACKS) {
        float pier0 = rad * (kind == KIND_CITY ? 1.55f : hq ? 1.35f : 1.12f);
        float best_len = 1e9f;
        for (int i = 0; i < 16; i++) {
            float a = (float)i * (6.2831853f / 16.0f);
            float dx = cosf(a), dz = sinf(a);
            if (kind == KIND_PASS && dx * ox + dz * oz < 0.30f)
                continue;
            if (dz > 0.80f)
                continue; /* straight in front: the gate stair and the name plate */
            for (float t = pier0; t < rad * 3.0f; t += rad * 0.08f) {
                float px = c.x + dx * t, pz = c.z + dz * t;
                if (look_water_gap(px, pz) < -rad * 0.05f) {
                    float mx = c.x + dx * (pier0 + t) * 0.5f, mz = c.z + dz * (pier0 + t) * 0.5f;
                    if (t < best_len && look_room(r, mx, mz) > rad * 0.12f &&
                        look_room(r, c.x + dx * pier0, c.z + dz * pier0) > rad * 0.05f) {
                        best_len = t;
                        L.sx = c.x + dx * pier0;
                        L.sz = c.z + dz * pier0;
                        L.wx = px;
                        L.wz = pz;
                    }
                    break;
                }
                if (look_room(r, px, pz) < -rad * 0.2f)
                    break; /* ran into a road or another castle first */
            }
        }
        if (best_len < 1e8f && look_water_gap(c.x, c.z) > 0.0f) {
            L.setting = LOOK_DOCK;
            return L;
        }
    }

    /* 2. otherwise the roomiest spot round the back or the sides */
    float dist = rad * (kind == KIND_CITY ? 2.15f : hq ? 1.95f : 1.75f);
    float best = -1e9f;
    for (int i = 0; i < 12; i++) {
        float a = (float)i * (6.2831853f / 12.0f) + (float)(s % 7) * 0.04f;
        float dx = cosf(a), dz = sinf(a);
        if (kind == KIND_PASS && dx * ox + dz * oz < 0.55f)
            continue; /* the pass wall runs across the inward side */
        float px = c.x + dx * dist, pz = c.z + dz * dist;
        float score = look_room(r, px, pz) - (dz > 0.45f ? rad * 0.7f : 0.0f); /* keep the front clear */
        if (score > best) {
            best = score;
            L.sx = px;
            L.sz = pz;
        }
    }
    if (best < rad * 0.55f)
        return L; /* nowhere to put anything: the castle alone */

    if (kind == KIND_PASS)
        L.setting = (s >> 10) & 1 ? LOOK_BEACON : LOOK_GROVE;
    else if (fort)
        L.setting = LOOK_BEACON;  /* 烽火台 */
    else if (trait == TRAIT_RICH)
        L.setting = LOOK_VILLAGE; /* a market town */
    else if (trait == TRAIT_BARRACKS)
        L.setting = LOOK_FIELDS;  /* 屯田 */
    else if (look_range_dist(c.x, c.z) < rad * 3.2f || look_range_dist(L.sx, L.sz) < rad * 1.6f)
        L.setting = LOOK_CRAG;
    else
        L.setting = (s >> 10) & 1 ? LOOK_PAGODA : LOOK_GROVE;
    return L;
}

/* castle_look() searches the land round every castle, so it runs once per map, not on every capture (the
 * static castle mesh is rebuilt whenever an owner or the fog changes). Keyed on what it reads: castle
 * names, places, kinds, specialties and roads, and the map's rivers, ranges and seas. */
static CastleLook look_cache[MAX_R];
static uint64_t look_cache_sig = 0;
static bool look_cache_valid = false;

static uint64_t look_sig(void)
{
    const Map *m = &g.s.map;
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)m->n ^ ((uint64_t)m->ntlines << 8);
#define LOOK_MIX(v) (h = (h ^ (uint64_t)(v)) * 1099511628211ULL)
    LOOK_MIX((int64_t)(map_span() * 1000.0f));
    LOOK_MIX((int64_t)(base_rad_3d() * 100000.0f));
    for (int r = 0; r < m->n; r++) {
        LOOK_MIX((int64_t)floorf(m->x[r] * 1000.0f + 0.5f));
        LOOK_MIX((int64_t)floorf(m->y[r] * 1000.0f + 0.5f));
        LOOK_MIX(m->kind[r] | (m->type[r] << 4) | (m->nadj[r] << 8) | (m->trait[r] << 16));
        for (int e = 0; e < m->nadj[r]; e++)
            LOOK_MIX(m->adj[r][e]);
        for (const unsigned char *c = (const unsigned char *)m->label[r]; *c; c++)
            LOOK_MIX(*c);
    }
    for (int k = 0; k < m->ntlines; k++) {
        LOOK_MIX(m->tline_kind[k] | (m->tline_n[k] << 4));
        for (int i = 0; i < m->tline_n[k]; i++) {
            LOOK_MIX((int64_t)floorf(m->tline_x[k][i] * 1000.0f + 0.5f));
            LOOK_MIX((int64_t)floorf(m->tline_y[k][i] * 1000.0f + 0.5f));
        }
    }
#undef LOOK_MIX
    return h;
}

static const CastleLook *castle_look_cached(int r)
{
    static CastleLook none;
    const Map *m = &g.s.map;
    if (r < 0 || r >= m->n)
        return &none;
    uint64_t sig = look_sig();
    if (!look_cache_valid || sig != look_cache_sig) {
        for (int q = 0; q < m->n; q++)
            look_cache[q] = castle_look(q);
        look_cache_sig = sig;
        look_cache_valid = true;
    }
    return &look_cache[r];
}

/* Roof glaze for ordinary castles: 青灰, 黛黑, 琉璃綠, 赭紅. */
static Color look_tile_base(int tile, bool gf)
{
    static const Color light[4] = {{52, 72, 78, 255}, {48, 48, 54, 255}, {44, 104, 74, 255}, {136, 66, 42, 255}};
    static const Color dark[4] = {{46, 52, 58, 255}, {28, 28, 32, 255}, {32, 78, 56, 255}, {98, 46, 32, 255}};
    return (gf ? light : dark)[tile & 3];
}

static Color look_tone(Color c, bool vis)
{
    if (vis)
        return c;
    return ColorLerp(c, theme_is_gufeng() ? (Color){164, 158, 148, 255} : (Color){32, 29, 26, 255}, 0.62f);
}

/* A small house with a gable roof; the ridge runs along x, or along z when along_z. */
static void draw_house_3d(Vector3 p, float hw, float hd, float h, bool along_z, Color wall, Color roof, Color edge)
{
    if (along_z) {
        float t = hw;
        hw = hd;
        hd = t;
    }
    draw_frustum_box_3d(p.x, p.z, 0.0f, hw, hd, h, hw, hd, wall, wall, edge);
    float o = fminf(hw, hd) * 0.28f, rh = fminf(hw, hd) * 0.95f;
    float y0 = h, y1 = h + rh;
    if (!along_z) {
        Vector3 a0 = {p.x - hw - o, y0 - o * 0.4f, p.z + hd + o}, a1 = {p.x + hw + o, y0 - o * 0.4f, p.z + hd + o};
        Vector3 b0 = {p.x - hw - o, y0 - o * 0.4f, p.z - hd - o}, b1 = {p.x + hw + o, y0 - o * 0.4f, p.z - hd - o};
        Vector3 k0 = {p.x - hw - o, y1, p.z}, k1 = {p.x + hw + o, y1, p.z};
        draw_quad_lit(a0, a1, k1, k0, roof, edge);
        draw_quad_lit(b1, b0, k0, k1, roof, edge);
        draw_tri_lit((Vector3){p.x - hw, y0, p.z + hd}, (Vector3){p.x - hw, y0, p.z - hd},
                     (Vector3){p.x - hw, y1 - o * 0.3f, p.z}, wall, edge);
        draw_tri_lit((Vector3){p.x + hw, y0, p.z - hd}, (Vector3){p.x + hw, y0, p.z + hd},
                     (Vector3){p.x + hw, y1 - o * 0.3f, p.z}, wall, edge);
    } else {
        Vector3 a0 = {p.x + hw + o, y0 - o * 0.4f, p.z - hd - o}, a1 = {p.x + hw + o, y0 - o * 0.4f, p.z + hd + o};
        Vector3 b0 = {p.x - hw - o, y0 - o * 0.4f, p.z - hd - o}, b1 = {p.x - hw - o, y0 - o * 0.4f, p.z + hd + o};
        Vector3 k0 = {p.x, y1, p.z - hd - o}, k1 = {p.x, y1, p.z + hd + o};
        draw_quad_lit(a0, a1, k1, k0, roof, edge);
        draw_quad_lit(b1, b0, k0, k1, roof, edge);
        draw_tri_lit((Vector3){p.x - hw, y0, p.z + hd}, (Vector3){p.x + hw, y0, p.z + hd},
                     (Vector3){p.x, y1 - o * 0.3f, p.z + hd}, wall, edge);
        draw_tri_lit((Vector3){p.x + hw, y0, p.z - hd}, (Vector3){p.x - hw, y0, p.z - hd},
                     (Vector3){p.x, y1 - o * 0.3f, p.z - hd}, wall, edge);
    }
}

/* A river junk heading along yaw (radians, 0 = +x): hull, deck house and a battened sail. */
static void draw_boat_3d(Vector3 p, float yaw, float sc, Color hull, Color sail, Color edge)
{
    float cs = cosf(yaw), sn = sinf(yaw);
#define BOAT_PT(lx, ly, lz) ((Vector3){p.x + (lx) * cs - (lz) * sn, p.y + (ly), p.z + (lx) * sn + (lz) * cs})
    float L = 0.16f * sc, W = 0.045f * sc, H = 0.030f * sc;
    Vector3 top[6] = {BOAT_PT(L, H * 1.5f, 0), BOAT_PT(L * 0.45f, H, W), BOAT_PT(-L * 0.85f, H * 1.2f, W * 0.85f),
                      BOAT_PT(-L, H * 1.6f, 0), BOAT_PT(-L * 0.85f, H * 1.2f, -W * 0.85f), BOAT_PT(L * 0.45f, H, -W)};
    Vector3 bot[6];
    for (int i = 0; i < 6; i++) {
        bot[i] = (Vector3){p.x + (top[i].x - p.x) * 0.62f, p.y, p.z + (top[i].z - p.z) * 0.62f};
    }
    for (int i = 0; i < 6; i++) {
        int j = (i + 1) % 6;
        draw_quad_lit(bot[i], bot[j], top[j], top[i], hull, edge);
    }
    Color deck = ColorLerp(hull, (Color){214, 186, 140, 255}, 0.35f);
    for (int i = 1; i + 1 < 6; i++)
        draw_tri_lit(top[0], top[i], top[i + 1], deck, (Color){0, 0, 0, 0});
    /* deck house aft */
    Vector3 hc = BOAT_PT(-L * 0.45f, H, 0);
    draw_frustum_box_3d(hc.x, hc.z, hc.y, W * 0.55f, W * 0.55f, hc.y + H * 1.3f, W * 0.5f, W * 0.5f, hull, sail, edge);
    /* mast and a sail across the hull */
    Vector3 m0 = BOAT_PT(L * 0.15f, H, 0), m1 = BOAT_PT(L * 0.15f, H + 0.20f * sc, 0);
    g_cyl(m0, m1, 0.0045f * sc, 0.0030f * sc, 4, ColorLerp(hull, BLACK, 0.3f));
    Vector3 s0 = BOAT_PT(L * 0.15f - 0.012f * sc, H + 0.045f * sc, -0.050f * sc);
    Vector3 s1 = BOAT_PT(L * 0.15f - 0.012f * sc, H + 0.045f * sc, 0.050f * sc);
    Vector3 s2 = BOAT_PT(L * 0.15f - 0.006f * sc, H + 0.185f * sc, 0.038f * sc);
    Vector3 s3 = BOAT_PT(L * 0.15f - 0.006f * sc, H + 0.185f * sc, -0.042f * sc);
    draw_quad_lit(s0, s1, s2, s3, sail, edge);
    if (!g.sw_renderer) {
        for (int k = 1; k < 4; k++) {
            float t = (float)k / 4.0f;
            g_line((Vector3){s0.x + (s3.x - s0.x) * t, s0.y + (s3.y - s0.y) * t, s0.z + (s3.z - s0.z) * t},
                   (Vector3){s1.x + (s2.x - s1.x) * t, s1.y + (s2.y - s1.y) * t, s1.z + (s2.z - s1.z) * t},
                   ColorLerp(sail, BLACK, 0.45f));
        }
    }
#undef BOAT_PT
}

/* A slim pagoda of `tiers` storeys. */
static void draw_pagoda_3d(Vector3 p, float sc, int tiers, Color wall, Color tile, Color ridge, Color edge)
{
    float w = 0.055f * sc, y = 0.0f;
    draw_frustum_box_3d(p.x, p.z, 0.0f, w * 1.45f, w * 1.45f, 0.022f * sc, w * 1.38f, w * 1.38f, wall, wall, edge);
    y = 0.022f * sc;
    for (int t = 0; t < tiers; t++) {
        float bh = (t == 0 ? 0.085f : 0.055f) * sc;
        draw_frustum_box_3d(p.x, p.z, y, w, w, y + bh, w * 0.97f, w * 0.97f, wall, wall, edge);
        y += bh;
        draw_pavilion_cap_3d(p.x, p.z, y, w * 1.55f, t == tiers - 1 ? 0.085f * sc : 0.026f * sc, tile, ridge,
                             g.sw_renderer ? (Color){0, 0, 0, 0} : edge);
        y += 0.012f * sc;
        w *= 0.86f;
    }
    if (!g.sw_renderer)
        g_cyl((Vector3){p.x, y + 0.07f * sc, p.z}, (Vector3){p.x, y + 0.13f * sc, p.z}, 0.006f * sc, 0.001f, 4,
              ridge);
}

/* Steep rock spires (recorded geometry: no mist ring, unlike the ink hills). */
static void draw_crag_3d(Vector3 c, float size, float h, uint32_t seed, Color slope, Color edge)
{
    uint32_t x = seed * 2654435761u + 0x7F4A7C15u;
    int n = 2 + (int)(hrnd(&x) * 2.0f);
    for (int k = 0; k < n; k++) {
        float a = hrnd(&x) * 6.2831853f, d = k == 0 ? 0.0f : size * (0.45f + hrnd(&x) * 0.35f);
        Vector3 pc = {c.x + cosf(a) * d, 0.0f, c.z + sinf(a) * d * 0.7f};
        float rr = size * (k == 0 ? 0.55f : 0.32f + hrnd(&x) * 0.15f);
        float hh = h * (k == 0 ? 1.0f : 0.55f + hrnd(&x) * 0.30f);
        Vector3 peak = {pc.x + rr * 0.15f, hh, pc.z - rr * 0.10f};
        Color sl = ColorLerp(slope, (Color){255, 255, 255, 255}, k == 0 ? 0.0f : 0.10f);
        for (int i = 0; i < 5; i++) {
            float a0 = (float)i * 1.2566371f + a, a1 = (float)(i + 1) * 1.2566371f + a;
            float r0 = rr * (i % 2 ? 0.80f : 1.05f), r1 = rr * ((i + 1) % 2 ? 0.80f : 1.05f);
            Vector3 v0 = {pc.x + cosf(a0) * r0, 0.006f, pc.z + sinf(a0) * r0};
            Vector3 v1 = {pc.x + cosf(a1) * r1, 0.006f, pc.z + sinf(a1) * r1};
            Vector3 mid = {pc.x + (cosf(a0) * r0 + cosf(a1) * r1) * 0.22f, hh * 0.55f,
                           pc.z + (sinf(a0) * r0 + sinf(a1) * r1) * 0.22f};
            draw_tri_lit(v0, v1, mid, sl, (Color){0, 0, 0, 0});
            draw_tri_lit(v0, mid, peak, sl, edge);
            draw_tri_lit(mid, v1, peak, sl, edge);
        }
    }
}

/* A patch of fields: hw x hd cells, alternately paddy green and ripe wheat, with furrows and bunds. */
static void draw_fields_3d(Vector3 c, float cell, int nx, int nz, uint32_t seed, bool vis, bool gf)
{
    Color green = look_tone(gf ? (Color){150, 176, 112, 255} : (Color){48, 64, 36, 255}, vis);
    Color wheat = look_tone(gf ? (Color){214, 186, 112, 255} : (Color){84, 68, 34, 255}, vis);
    Color bund = look_tone(gf ? (Color){150, 128, 96, 255} : (Color){58, 48, 36, 255}, vis);
    uint32_t x = seed;
    float y = 0.009f;
    for (int i = 0; i < nx; i++) {
        for (int k = 0; k < nz; k++) {
            float x0 = c.x + ((float)i - (float)nx * 0.5f) * cell, z0 = c.z + ((float)k - (float)nz * 0.5f) * cell;
            Color col = hrnd(&x) < 0.5f ? green : wheat;
            Vector3 a = {x0 + cell * 0.06f, y, z0 + cell * 0.94f}, b = {x0 + cell * 0.94f, y, z0 + cell * 0.94f};
            Vector3 d = {x0 + cell * 0.06f, y, z0 + cell * 0.06f}, e = {x0 + cell * 0.94f, y, z0 + cell * 0.06f};
            draw_quad_lit(a, b, e, d, col, bund);
            if (!g.sw_renderer) {
                bool along_x = ((i + k) & 1) != 0;
                for (int f = 1; f < 4; f++) {
                    float t = cell * (0.06f + 0.88f * (float)f / 4.0f);
                    Color fc = ColorLerp(col, bund, 0.55f);
                    if (along_x)
                        g_line((Vector3){x0 + cell * 0.08f, y + 0.001f, z0 + t},
                               (Vector3){x0 + cell * 0.92f, y + 0.001f, z0 + t}, fc);
                    else
                        g_line((Vector3){x0 + t, y + 0.001f, z0 + cell * 0.08f},
                               (Vector3){x0 + t, y + 0.001f, z0 + cell * 0.92f}, fc);
                }
            }
        }
    }
}

/* What stands round castle r besides the castle itself (recorded with the static castles). */
static void draw_castle_setting_3d(int r, const CastleLook *L, Vector3 c, float rad, bool vis, Color owner_c,
                                   Color ink_edge)
{
    const Map *m = &g.s.map;
    bool gf = theme_is_gufeng();
    Color sub_edge = g.sw_renderer ? (Color){0, 0, 0, 0} : ink_edge;
    Color whitewash = look_tone(gf ? (Color){230, 222, 204, 255} : (Color){76, 68, 56, 255}, vis);
    Color roof_c = look_tone(gf ? (Color){74, 78, 80, 255} : (Color){34, 32, 30, 255}, vis);
    Color thatch = look_tone(gf ? (Color){176, 146, 96, 255} : (Color){70, 56, 36, 255}, vis);
    Color timber = look_tone(gf ? (Color){120, 84, 56, 255} : (Color){66, 46, 32, 255}, vis);
    Color sail = look_tone(gf ? (Color){214, 196, 160, 255} : (Color){96, 84, 66, 255}, vis);
    if (vis && g.s.world.region[r].owner >= 0)
        sail = ColorLerp(sail, owner_c, 0.30f);
    uint32_t x = L->seed ^ 0xA5A5A5A5u;
    float sc = rad / 0.45f;

    /* a great city: houses in the yards between the castle and its outer wall */
    if (m->kind[r] == KIND_CITY && m->type[r] != REGION_HQ) {
        const float hx[4] = {-1.10f, 1.10f, -1.18f, 1.18f}, hz[4] = {-1.10f, -1.10f, -0.42f, 0.38f};
        for (int i = 0; i < 4; i++) {
            float w = rad * (0.10f + hrnd(&x) * 0.04f);
            draw_house_3d((Vector3){c.x + hx[i] * rad, 0.0f, c.z + hz[i] * rad}, w * 1.3f, w, rad * 0.16f, i >= 2,
                          whitewash, hrnd(&x) < 0.75f ? roof_c : thatch, sub_edge);
        }
    }

    /* the surroundings are drawn a size up: at castle scale a house or a boat is lost on the board */
    float rs = rad * 1.40f, ss = sc * 1.40f;
    Vector3 s = {L->sx, 0.0f, L->sz};
    switch (L->setting) {
    case LOOK_DOCK: {
        float dx = L->wx - L->sx, dz = L->wz - L->sz, dl = sqrtf(dx * dx + dz * dz);
        if (dl < 0.001f)
            break;
        dx /= dl;
        dz /= dl;
        float px = -dz, pz = dx, w = rs * 0.075f, end = dl + rs * 0.32f;
        /* planks on piles */
        Vector3 a0 = {L->sx + px * w, 0.034f, L->sz + pz * w}, a1 = {L->sx - px * w, 0.034f, L->sz - pz * w};
        Vector3 b0 = {L->sx + dx * end + px * w, 0.034f, L->sz + dz * end + pz * w};
        Vector3 b1 = {L->sx + dx * end - px * w, 0.034f, L->sz + dz * end - pz * w};
        draw_quad_lit(a1, a0, b0, b1, timber, sub_edge);
        int np = (int)(end / (rs * 0.22f)) + 1;
        for (int i = 0; i <= np; i++) {
            float t = end * (float)i / (float)np;
            for (int sg = -1; sg <= 1; sg += 2) {
                Vector3 p0 = {L->sx + dx * t + px * w * (float)sg, 0.0f, L->sz + dz * t + pz * w * (float)sg};
                g_cyl(p0, (Vector3){p0.x, 0.046f, p0.z}, rs * 0.016f, rs * 0.014f, 4, ColorLerp(timber, BLACK, 0.25f));
            }
        }
        /* a boat moored alongside the end, and a little warehouse at the landward end */
        float side = (L->seed & 1) ? 1.0f : -1.0f;
        Vector3 bp = {L->sx + dx * (end - rs * 0.18f) + px * side * rs * 0.24f, 0.004f,
                      L->sz + dz * (end - rs * 0.18f) + pz * side * rs * 0.24f};
        draw_boat_3d(bp, atan2f(dz, dx), ss, look_tone(gf ? (Color){128, 88, 56, 255} : (Color){70, 48, 32, 255}, vis),
                     sail, sub_edge);
        Vector3 hp = {L->sx - px * side * rs * 0.34f + dx * rs * 0.10f, 0.0f,
                      L->sz - pz * side * rs * 0.34f + dz * rs * 0.10f};
        if (look_room(r, hp.x, hp.z) > rs * 0.10f && look_water_gap(hp.x, hp.z) > rs * 0.1f)
            draw_house_3d(hp, rs * 0.13f, rs * 0.09f, rs * 0.15f, fabsf(dz) > fabsf(dx), whitewash, roof_c, sub_edge);
        break;
    }
    case LOOK_CRAG: {
        Color slope = look_tone(gf ? (Color){138, 150, 132, 255} : (Color){66, 57, 43, 255}, vis);
        Color edge = gf ? Fade((Color){68, 76, 68, 255}, 0.55f) : Fade((Color){206, 168, 96, 255}, 0.55f);
        draw_crag_3d(s, rs * 0.62f, 0.46f + hrnd(&x) * 0.14f, L->seed, slope, g.sw_renderer ? (Color){0} : edge);
        draw_pine_tree_3d((Vector3){s.x + rs * 0.48f, 0.01f, s.z + rs * 0.30f}, ss * 0.85f, vis);
        break;
    }
    case LOOK_VILLAGE: {
        int n = 3 + (int)(hrnd(&x) * 2.0f);
        for (int i = 0; i < n; i++) {
            float a = (float)i * 6.2831853f / (float)n + hrnd(&x) * 0.6f, d = rs * (0.22f + hrnd(&x) * 0.18f);
            Vector3 hp = {s.x + cosf(a) * d, 0.0f, s.z + sinf(a) * d * 0.8f};
            float w = rs * (0.08f + hrnd(&x) * 0.04f);
            draw_house_3d(hp, w * 1.35f, w, rs * (0.11f + hrnd(&x) * 0.04f), hrnd(&x) < 0.5f, whitewash,
                          hrnd(&x) < 0.55f ? roof_c : thatch, sub_edge);
        }
        if (!g.sw_renderer)
            draw_pine_tree_3d((Vector3){s.x, 0.01f, s.z}, ss * 0.55f, vis);
        break;
    }
    case LOOK_GROVE: {
        int n = 3 + (int)(hrnd(&x) * 3.0f);
        for (int i = 0; i < n; i++) {
            float a = hrnd(&x) * 6.2831853f, d = rs * hrnd(&x) * 0.40f;
            draw_pine_tree_3d((Vector3){s.x + cosf(a) * d, 0.01f, s.z + sinf(a) * d}, ss * (0.65f + hrnd(&x) * 0.45f),
                              vis);
        }
        break;
    }
    case LOOK_PAGODA: {
        Color wall = look_tone(gf ? (Color){226, 214, 190, 255} : (Color){86, 74, 58, 255}, vis);
        Color tile = look_tone(look_tile_base((L->tile + 1) & 3, gf), vis);
        Color ridge = vis ? (gf ? (Color){188, 126, 38, 255} : C_GOLD) : C_EDGE;
        draw_pagoda_3d(s, ss * 1.05f, 5 + (int)(hrnd(&x) * 3.0f), wall, tile, ridge, sub_edge);
        draw_pine_tree_3d((Vector3){s.x - rs * 0.30f, 0.01f, s.z + rs * 0.18f}, ss * 0.70f, vis);
        break;
    }
    case LOOK_FIELDS: {
        draw_fields_3d(s, rs * 0.30f, 3, 2, L->seed, vis, gf);
        draw_house_3d((Vector3){s.x + rs * 0.55f, 0.0f, s.z - rs * 0.12f}, rs * 0.10f, rs * 0.07f, rs * 0.12f,
                      true, whitewash, thatch, sub_edge);
        break;
    }
    case LOOK_BEACON: {
        Color earth = look_tone(gf ? (Color){196, 168, 124, 255} : (Color){78, 62, 42, 255}, vis);
        Color top = ColorLerp(earth, gf ? WHITE : (Color){120, 100, 70, 255}, 0.25f);
        float b = rs * 0.20f, h = 0.30f;
        draw_frustum_box_3d(s.x, s.z, 0.0f, b, b, h, b * 0.62f, b * 0.62f, earth, top, sub_edge);
        if (!g.sw_renderer)
            draw_masonry_courses_3d(s.x, s.z, 0.0f, b, b, h, b * 0.62f, b * 0.62f, 4, Fade(ink_edge, 0.45f));
        for (int sx = -1; sx <= 1; sx += 2)
            for (int sz = -1; sz <= 1; sz += 2)
                draw_frustum_box_3d(s.x + (float)sx * b * 0.52f, s.z + (float)sz * b * 0.52f, h, b * 0.10f, b * 0.10f,
                                    h + 0.035f, b * 0.09f, b * 0.09f, earth, top, sub_edge);
        /* the brazier on top (drawn cold: its smoke would say nothing about the rules) */
        g_cyl((Vector3){s.x, h, s.z}, (Vector3){s.x, h + 0.03f, s.z}, b * 0.22f, b * 0.30f, 6,
              look_tone(gf ? (Color){70, 60, 52, 255} : (Color){30, 26, 22, 255}, vis));
        draw_pine_tree_3d((Vector3){s.x + rs * 0.38f, 0.01f, s.z + rs * 0.12f}, ss * 0.70f, vis);
        break;
    }
    default:
        break;
    }
}

/* The other towers an ordinary castle, pass or great city may carry on its bastion (look.tower 1..3; 0 is the
 * double-eave arrow tower drawn inline in emit_castle_static_3d). */
static void draw_alt_tower_3d(int style, Vector3 c, float rad, float tz, float tw, float td, Color base_stone,
                              Color deck_c, Color timber, Color frieze_c, Color tile_c, Color ridge_c, Color gold_trim,
                              Color gate_void, Color gate_door, Color ink_edge, bool roof_det)
{
    if (style == 1) { /* 三重樓閣: a tall square tower of three storeys under pyramid roofs */
        float s0 = tw * 0.80f;
        draw_frustum_box_3d(c.x, tz, 0.36f, s0 * 1.14f, s0 * 1.14f, 0.395f, s0 * 1.10f, s0 * 1.10f, base_stone, deck_c,
                            ink_edge);
        draw_frustum_box_3d(c.x, tz, 0.395f, s0, s0, 0.53f, s0 * 0.97f, s0 * 0.97f, timber, timber, ink_edge);
        for (int sx = -1; sx <= 1; sx += 2)
            for (int sz = -1; sz <= 1; sz += 2) {
                Vector3 p0 = {c.x + (float)sx * s0 * 1.0f, 0.395f, tz + (float)sz * s0 * 1.0f};
                g_cyl(p0, (Vector3){p0.x, 0.535f, p0.z}, rad * 0.034f, rad * 0.032f, 5, gold_trim);
            }
        draw_frustum_box_3d(c.x, tz + s0 * 0.99f, 0.395f, s0 * 0.24f, 0.014f, 0.505f, s0 * 0.24f, 0.014f, gate_door,
                            gate_door, gold_trim);
        for (int sx = -1; sx <= 1; sx += 2)
            draw_lattice_window_3d((Vector3){c.x + (float)sx * s0 * 0.98f, 0.465f, tz}, s0 * 0.36f, 0.042f, true,
                                   gate_void, gold_trim);
        draw_dougong_frieze_3d(c.x, tz, 0.527f, s0 * 0.98f, s0 * 0.98f, 0.024f, frieze_c, gold_trim, 3);
        draw_pavilion_cap_3d(c.x, tz, 0.55f, s0 * 1.40f, 0.10f, tile_c, ridge_c, ink_edge);
        float s1 = s0 * 0.68f;
        draw_frustum_box_3d(c.x, tz, 0.59f, s1, s1, 0.70f, s1 * 0.97f, s1 * 0.97f, timber, timber, ink_edge);
        draw_lattice_window_3d((Vector3){c.x, 0.65f, tz + s1 * 0.98f}, s1 * 0.42f, 0.036f, false, gate_void, gold_trim);
        draw_lattice_window_3d((Vector3){c.x, 0.65f, tz - s1 * 0.98f}, s1 * 0.42f, 0.036f, false, gate_void, gold_trim);
        draw_pavilion_cap_3d(c.x, tz, 0.715f, s1 * 1.48f, 0.10f, tile_c, ridge_c, ink_edge);
        float s2 = s0 * 0.45f;
        draw_frustum_box_3d(c.x, tz, 0.755f, s2, s2, 0.85f, s2 * 0.97f, s2 * 0.97f, timber, timber, ink_edge);
        draw_lattice_window_3d((Vector3){c.x, 0.80f, tz + s2 * 0.98f}, s2 * 0.45f, 0.030f, false, gate_void, gold_trim);
        draw_pavilion_cap_3d(c.x, tz, 0.86f, s2 * 1.80f, 0.19f, tile_c, ridge_c, ink_edge);
    } else if (style == 2) { /* 雙鼓樓: twin drum towers joined by a gallery over the gate */
        float q = tw * 0.36f;
        for (int sx = -1; sx <= 1; sx += 2) {
            float bx = c.x + (float)sx * tw * 0.62f;
            draw_frustum_box_3d(bx, tz, 0.36f, q * 1.16f, q * 1.16f, 0.40f, q * 1.10f, q * 1.10f, base_stone, deck_c,
                                ink_edge);
            draw_frustum_box_3d(bx, tz, 0.40f, q, q, 0.71f, q * 0.95f, q * 0.95f, timber, timber, ink_edge);
            draw_lattice_window_3d((Vector3){bx, 0.62f, tz + q * 0.96f}, q * 0.42f, 0.040f, false, gate_void,
                                   gold_trim);
            draw_lattice_window_3d((Vector3){bx + (float)sx * q * 0.96f, 0.62f, tz}, q * 0.42f, 0.040f, true, gate_void,
                                   gold_trim);
            draw_dougong_frieze_3d(bx, tz, 0.705f, q * 0.97f, q * 0.97f, 0.022f, frieze_c, gold_trim, 2);
            draw_pavilion_cap_3d(bx, tz, 0.73f, q * 1.62f, 0.20f, tile_c, ridge_c, ink_edge);
        }
        float gw2 = tw * 0.30f, gd2 = td * 0.62f;
        draw_frustum_box_3d(c.x, tz, 0.36f, gw2, gd2, 0.55f, gw2 * 0.97f, gd2 * 0.97f, timber, timber, ink_edge);
        draw_frustum_box_3d(c.x, tz + gd2 * 0.99f, 0.36f, gw2 * 0.45f, 0.014f, 0.50f, gw2 * 0.45f, 0.014f, gate_door,
                            gate_door, gold_trim);
        draw_swept_roof_3d(c.x, tz, 0.545f, gw2 * 1.55f, gd2 * 1.55f, 0.665f, gw2 * 0.55f, 0.02f, 0.030f, tile_c,
                           ridge_c, ink_edge, 2, false, roof_det, true);
    } else { /* 單簷大殿: a broad hall with a colonnade under one hipped roof */
        float hw3 = tw * 1.10f, hd3 = td * 0.95f;
        draw_frustum_box_3d(c.x, tz, 0.36f, hw3 * 1.06f, hd3 * 1.10f, 0.40f, hw3 * 1.03f, hd3 * 1.07f, base_stone,
                            deck_c, ink_edge);
        float wiw = hw3 * 0.90f, wid = hd3 * 0.84f;
        draw_frustum_box_3d(c.x, tz, 0.40f, wiw, wid, 0.60f, wiw * 0.98f, wid * 0.98f, timber, timber, ink_edge);
        draw_wall_eave_shade_3d(c.x, tz, 0.40f, wiw, wid, 0.60f, wiw * 0.98f, wid * 0.98f, 0.50f, timber, 0.45f);
        for (int i = 0; i < 6; i++) {
            float t = (float)i / 5.0f * 2.0f - 1.0f;
            for (int sz = -1; sz <= 1; sz += 2) {
                Vector3 p0 = {c.x + t * hw3 * 0.98f, 0.40f, tz + (float)sz * hd3 * 1.0f};
                g_cyl(p0, (Vector3){p0.x, 0.605f, p0.z}, rad * 0.030f, rad * 0.028f, 5, gold_trim);
            }
        }
        draw_frustum_box_3d(c.x, tz + wid * 0.99f, 0.40f, wiw * 0.20f, 0.014f, 0.56f, wiw * 0.20f, 0.014f, gate_door,
                            gate_door, gold_trim);
        for (int sx = -1; sx <= 1; sx += 2)
            draw_lattice_window_3d((Vector3){c.x + (float)sx * wiw * 0.58f, 0.50f, tz + wid * 0.98f}, wiw * 0.18f,
                                   0.050f, false, gate_void, gold_trim);
        draw_dougong_frieze_3d(c.x, tz, 0.595f, hw3 * 1.0f, hd3 * 1.02f, 0.030f, frieze_c, gold_trim, 5);
        draw_swept_roof_3d(c.x, tz, 0.60f, hw3 * 1.34f, hd3 * 1.48f, 0.84f, hw3 * 0.60f, 0.02f, 0.060f, tile_c,
                           ridge_c, ink_edge, 5, false, roof_det, true);
    }
}

static void emit_castle_static_3d(int r)
{
    bool gf = theme_is_gufeng();
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    Vector3 c = castle_pos_3d(r, 0.0f);
    float rad = castle_rad_3d(r);
    bool vis = region_visible(r);
    bool is_hq = m->type[r] == REGION_HQ;
    CastleLook look = *castle_look_cached(r);

    Color owner_c = gr->owner >= 0 ? player_color(gr->owner) : C_NEUTRAL;
    Color ink_edge = gf ? Fade((Color){48, 40, 32, 255}, vis ? 0.52f : 0.28f)
                        : Fade(C_BRONZE, vis ? 0.34f : 0.16f);

    draw_castle_setting_3d(r, &look, c, rad, vis, owner_c, ink_edge);

    /* ground contact shadow */
    g_cyl((Vector3){c.x + 0.08f, 0.014f, c.z + 0.10f}, (Vector3){c.x + 0.08f, 0.016f, c.z + 0.10f},
          rad * 1.20f, rad * 1.20f, 16, Fade(gf ? C_TEXT : BLACK, gf ? 0.22f : 0.48f));

    if (!is_hq) {
        /* ---------- Fortress Pass: barbican walls + voussoir stone arch gate + double-eave Xieshan arrow tower ---------- */
        Color base_stone = gf ? (vis ? (Color){150, 140, 122, 255} : (Color){166, 160, 148, 255})
                              : (vis ? (Color){64, 54, 44, 255} : (Color){34, 30, 25, 255});
        /* grey brick, or warm rammed earth (look.earth) */
        Color wall_lit = gf ? (look.earth ? (Color){204, 176, 132, 255} : (Color){186, 176, 156, 255})
                            : (look.earth ? (Color){74, 58, 40, 255} : (Color){54, 46, 38, 255});
        Color wall_dim = gf ? (look.earth ? (Color){176, 164, 142, 255} : (Color){168, 160, 146, 255})
                            : (look.earth ? (Color){34, 28, 22, 255} : (Color){28, 24, 20, 255});
        Color wall_c = gf ? ColorLerp(vis ? wall_lit : wall_dim, owner_c,
                                      vis ? (gr->owner >= 0 ? 0.24f : 0.10f) : 0.10f)
                          : ColorLerp(vis ? wall_lit : wall_dim, owner_c,
                                      vis ? (gr->owner >= 0 ? 0.28f : 0.14f) : 0.10f);
        Color deck_c = ColorLerp(wall_c, gf ? (Color){240, 232, 214, 255} : (Color){112, 98, 80, 255}, 0.26f);
        Color gold_trim = vis ? (gf ? (Color){188, 126, 38, 255} : C_GOLD) : C_EDGE;
        Color mortar_c = Fade(ink_edge, 0.56f);

        float hw = rad * 0.85f;
        /* 1. stepped stone plinth + battered brick bastion + masonry courses + corner quoins */
        draw_frustum_box_3d(c.x, c.z, 0.0f, hw * 1.12f, hw * 1.12f, 0.09f, hw * 1.03f, hw * 1.03f, base_stone,
                            base_stone, ink_edge);
        draw_masonry_courses_3d(c.x, c.z, 0.0f, hw * 1.12f, hw * 1.12f, 0.09f, hw * 1.03f, hw * 1.03f, 1, mortar_c);
        draw_frustum_box_3d(c.x, c.z, 0.09f, hw * 1.00f, hw * 1.00f, 0.36f, hw * 0.89f, hw * 0.89f, wall_c, deck_c,
                            ink_edge);
        draw_masonry_courses_3d(c.x, c.z, 0.09f, hw * 1.00f, hw * 1.00f, 0.36f, hw * 0.89f, hw * 0.89f, 4, mortar_c);

        /* staggered ashlar corner quoins along all 4 battered wall edges (capped below parapet) */
        Color sub_edge = g.sw_renderer ? (Color){0, 0, 0, 0} : ink_edge;
        if (!g.sw_renderer && !look.drums) { /* drum towers stand on the corners instead */
            for (int q = 0; q < 3; q++) {
                float qt0 = (float)q / 3.0f;
                float qt1 = (float)(q + 1) / 3.0f;
                float qy0 = 0.092f + (0.340f - 0.092f) * qt0;
                float qy1 = 0.092f + (0.340f - 0.092f) * qt1;
                float qhw_m = hw * (1.00f - 0.11f * ((qt0 + qt1) * 0.5f));
                float qsz = hw * (q % 2 == 0 ? 0.095f : 0.075f);
                Color qc = (q % 2 == 0) ? base_stone : deck_c;
                for (int sx = -1; sx <= 1; sx += 2) {
                    for (int sz = -1; sz <= 1; sz += 2) {
                        float qx = c.x + (float)sx * qhw_m * 0.955f;
                        float qz = c.z + (float)sz * qhw_m * 0.955f;
                        draw_frustum_box_3d(qx, qz, qy0, qsz, qsz, qy1, qsz * 0.90f, qsz * 0.90f, qc, deck_c, ink_edge);
                    }
                }
            }
        }

        /* flanking Ma-mian buttress piers on left & right walls + rear defensive pier */
        for (int sx = -1; sx <= 1; sx += 2) {
            float mx = c.x + (float)sx * hw * 0.96f;
            draw_frustum_box_3d(mx, c.z, 0.0f, hw * 0.17f, hw * 0.30f, 0.35f, hw * 0.13f, hw * 0.25f, base_stone,
                                deck_c, ink_edge);
            draw_masonry_courses_3d(mx, c.z, 0.0f, hw * 0.17f, hw * 0.30f, 0.35f, hw * 0.13f, hw * 0.25f, 3, mortar_c);
            draw_frustum_box_3d(mx, c.z, 0.35f, hw * 0.13f, hw * 0.25f, 0.415f, hw * 0.12f, hw * 0.23f,
                                vis ? ColorLerp(wall_c, owner_c, 0.58f) : C_EDGE, vis ? owner_c : C_EDGE, ink_edge);
        }

        /* front low barbican wing walls (Weng-cheng) framing the stone gate plaza */
        float gw = hw * 0.28f;
        float gz = c.z + hw * 0.95f;
        for (int sx = -1; sx <= 1; sx += 2) {
            float wx = c.x + (float)sx * (gw * 1.72f);
            draw_frustum_box_3d(wx, c.z + hw * 1.06f, 0.0f, hw * 0.16f, hw * 0.17f, 0.21f, hw * 0.14f, hw * 0.15f,
                                base_stone, deck_c, ink_edge);
            draw_frustum_box_3d(wx, c.z + hw * 1.06f, 0.21f, hw * 0.14f, hw * 0.15f, 0.25f, hw * 0.13f, hw * 0.14f,
                                vis ? ColorLerp(wall_c, owner_c, 0.52f) : C_EDGE, vis ? owner_c : C_EDGE, ink_edge);
        }

        /* 2. true multi-voussoir semicircular stone arch gate + studded vermilion doors + plaque & steps */
        Color gate_void = gf ? (Color){36, 26, 20, 255} : (Color){10, 9, 8, 255};
        Color gate_door = vis ? ColorLerp(C_SEAL, (Color){92, 28, 22, 255}, 0.40f) : (Color){72, 64, 58, 255};
        Color plaque_bg = gf ? (Color){36, 54, 62, 255} : (Color){22, 28, 34, 255};
        draw_stone_arch_gate_3d(c.x, gz, 0.055f, gw, 0.25f, gate_void, deck_c, gate_door, gold_trim, ink_edge, vis);
        /* framed pass name plaque above the stone arch + decorative gilded inscription strokes */
        draw_frustum_box_3d(c.x, gz + 0.025f, 0.295f, gw * 1.25f, 0.036f, 0.350f, gw * 1.25f, 0.036f, gold_trim,
                            gold_trim, ink_edge);
        draw_frustum_box_3d(c.x, gz + 0.042f, 0.302f, gw * 1.06f, 0.024f, 0.342f, gw * 1.06f, 0.024f, plaque_bg,
                            plaque_bg, (Color){0, 0, 0, 0});
        if (vis) {
            for (int px = -1; px <= 1; px++) {
                g_line((Vector3){c.x + (float)px * gw * 0.42f, 0.312f, gz + 0.068f},
                       (Vector3){c.x + (float)px * gw * 0.42f, 0.332f, gz + 0.068f}, gold_trim);
            }
        }
        /* stone ramp steps with cheek rails & tread lines */
        draw_frustum_box_3d(c.x, c.z + hw * 1.11f, 0.0f, gw * 1.26f, 0.12f, 0.055f, gw * 1.18f, 0.095f, base_stone,
                            deck_c, ink_edge);
        draw_frustum_box_3d(c.x, c.z + hw * 1.04f, 0.055f, gw * 1.06f, 0.065f, 0.095f, gw * 1.00f, 0.052f, base_stone,
                            deck_c, ink_edge);
        for (int sx = -1; sx <= 1; sx += 2) {
            float rx = c.x + (float)sx * gw * 1.32f;
            g_cyl((Vector3){rx, 0.025f, c.z + hw * 1.21f},
                  (Vector3){rx - (float)sx * gw * 0.12f, 0.105f, c.z + hw * 1.00f}, rad * 0.022f,
                  rad * 0.020f, 4, deck_c);
        }

        /* 3. crenellated parapet (16 merlons with stone capstones + raised corner watch piers) */
        Color batt_c = vis ? ColorLerp(wall_c, owner_c, 0.58f) : ColorLerp(wall_c, C_EDGE, 0.45f);
        float pw = hw * 0.87f;
        float bsz = rad * 0.125f;
        for (int side = 0; side < 4; side++) {
            for (int k = 0; k < 4; k++) {
                float u = ((float)k / 3.0f * 2.0f - 1.0f) * pw * 0.70f;
                float bx = c.x + (side == 0 ? u : side == 1 ? pw : side == 2 ? -u : -pw);
                float bz = c.z + (side == 0 ? pw : side == 1 ? -u : side == 2 ? -pw : u);
                draw_frustum_box_3d(bx, bz, 0.36f, bsz * 0.50f, bsz * 0.50f, 0.425f, bsz * 0.46f, bsz * 0.46f, batt_c,
                                    deck_c, sub_edge);
                if (!g.sw_renderer)
                    draw_frustum_box_3d(bx, bz, 0.425f, bsz * 0.54f, bsz * 0.54f, 0.440f, bsz * 0.48f, bsz * 0.48f,
                                        vis ? owner_c : batt_c, vis ? owner_c : batt_c, sub_edge);
            }
        }
        /* roof glaze from the castle's look (青灰, 黛黑, 琉璃綠, 赭紅) */
        Color tile_base = look_tile_base(look.tile, gf);
        Color corner_ridge = vis ? (gr->owner >= 0 ? ColorLerp(owner_c, gold_trim, 0.55f) : C_BRONZE) : C_EDGE;
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sz = -1; sz <= 1; sz += 2) {
                float cxp = c.x + (float)sx * pw;
                float czp = c.z + (float)sz * pw;
                if (look.drums) {
                    /* round drum tower rising from the ground at the corner, with a small pyramid roof */
                    float dxp = c.x + (float)sx * hw * 0.97f, dzp = c.z + (float)sz * hw * 0.97f;
                    float dr = bsz * 1.05f;
                    g_cyl((Vector3){dxp, 0.0f, dzp}, (Vector3){dxp, 0.47f, dzp}, dr * 1.08f, dr * 0.94f, 10, wall_c);
                    g_cyl((Vector3){dxp, 0.47f, dzp}, (Vector3){dxp, 0.495f, dzp}, dr * 1.00f, dr * 1.00f, 10,
                          vis ? owner_c : batt_c);
                    draw_pavilion_cap_3d(dxp, dzp, 0.51f, dr * 1.05f, 0.11f,
                                         vis ? ColorLerp(tile_base, owner_c, 0.30f) : C_EDGE, corner_ridge, sub_edge);
                    continue;
                }
                draw_frustum_box_3d(cxp, czp, 0.36f, bsz * 0.65f, bsz * 0.65f, 0.450f, bsz * 0.58f, bsz * 0.58f,
                                    base_stone, deck_c, sub_edge);
                draw_frustum_box_3d(cxp, czp, 0.450f, bsz * 0.64f, bsz * 0.64f, 0.468f, bsz * 0.52f, bsz * 0.52f,
                                    vis ? owner_c : batt_c, vis ? owner_c : batt_c, sub_edge);
            }
        }

        /* 4. double-eave Chinese Xieshan gatehouse / arrow tower */
        float tz = c.z - rad * 0.05f;
        float tw = rad * 0.52f;
        float td = rad * 0.39f;
        Color timber = gf ? (vis ? ColorLerp((Color){142, 54, 40, 255}, owner_c, 0.24f) : (Color){126, 118, 110, 255})
                          : (vis ? ColorLerp((Color){78, 42, 32, 255}, owner_c, 0.32f) : (Color){38, 32, 28, 255});
        Color frieze_c = gf ? (vis ? (Color){44, 108, 92, 255} : (Color){114, 118, 112, 255})
                            : (vis ? ColorLerp(C_CYAN, C_BRONZE, 0.48f) : (Color){42, 40, 36, 255});
        Color tile_c = gf ? (vis ? ColorLerp(tile_base, owner_c, 0.36f) : (Color){124, 126, 122, 255})
                          : (vis ? ColorLerp(tile_base, owner_c, 0.45f) : (Color){34, 32, 30, 255});
        Color ridge_c = vis ? (gr->owner >= 0 ? ColorLerp(owner_c, gold_trim, 0.55f) : C_BRONZE) : C_EDGE;

        if (look.tower != 0) {
            draw_alt_tower_3d(look.tower, c, rad, tz, tw, td, base_stone, deck_c, timber, frieze_c, tile_c, ridge_c,
                              gold_trim, gate_void, gate_door, ink_edge, vis && !g.sw_renderer);
        } else {
            /* stone sill + lower timber hall */
            draw_frustum_box_3d(c.x, tz, 0.36f, tw * 1.08f, td * 1.08f, 0.395f, tw * 1.04f, td * 1.04f, base_stone,
                                deck_c, ink_edge);
            draw_frustum_box_3d(c.x, tz, 0.395f, tw, td, 0.555f, tw * 0.97f, td * 0.97f, timber, timber, ink_edge);
            /* 6 timber pillars with stone column plinths */
            for (int sx = -1; sx <= 1; sx += 2) {
                for (int sz = -1; sz <= 1; sz += 2) {
                    Vector3 p0 = {c.x + (float)sx * tw * 0.96f, 0.395f, tz + (float)sz * td * 0.96f};
                    g_cyl(p0, (Vector3){p0.x, 0.42f, p0.z}, rad * 0.050f, rad * 0.042f, 6, deck_c);
                    g_cyl((Vector3){p0.x, 0.42f, p0.z}, (Vector3){p0.x, 0.56f, p0.z}, rad * 0.036f, rad * 0.034f,
                          5, gold_trim);
                }
            }
            draw_dougong_frieze_3d(c.x, tz, 0.552f, tw * 0.98f, td * 0.98f, 0.028f, frieze_c, gold_trim, 4);
            /* 4-sided lattice windows + central double doors on lower floor */
            draw_frustum_box_3d(c.x, tz + td * 0.99f, 0.395f, tw * 0.19f, 0.014f, 0.520f, tw * 0.19f, 0.014f, gate_door,
                                gate_door, gold_trim);
            g_line((Vector3){c.x, 0.400f, tz + td * 1.008f}, (Vector3){c.x, 0.518f, tz + td * 1.008f}, gold_trim);
            for (int wx = -1; wx <= 1; wx++) {
                float xw = c.x + (float)wx * tw * 0.54f;
                if (wx != 0) {
                    draw_lattice_window_3d((Vector3){xw, 0.475f, tz + td * 0.98f}, tw * 0.13f, 0.046f, false, gate_void,
                                           gold_trim);
                }
                draw_lattice_window_3d((Vector3){xw, 0.475f, tz - td * 0.98f}, tw * 0.13f, 0.046f, false, gate_void,
                                       gold_trim);
            }
            for (int sx = -1; sx <= 1; sx += 2) {
                draw_lattice_window_3d((Vector3){c.x + (float)sx * tw * 0.98f, 0.475f, tz}, td * 0.25f, 0.046f, true,
                                       gate_void, gold_trim);
            }
            /* lower waist sweeping eave skirt (Yao-yan, tucked cleanly inside upper floor walls) */
            bool roof_det = vis && !g.sw_renderer;
            draw_swept_roof_3d(c.x, tz, 0.555f, tw * 1.40f, td * 1.46f, 0.695f, tw * 0.58f, td * 0.54f, 0.050f, tile_c,
                               ridge_c, ink_edge, 4, false, roof_det, false);

            /* upper watch gallery + Dougong + 4-sided lattice arrow slits */
            float uw = tw * 0.66f;
            float ud = td * 0.62f;
            draw_frustum_box_3d(c.x, tz, 0.68f, uw, ud, 0.80f, uw * 0.96f, ud * 0.96f, timber, timber, ink_edge);
            draw_dougong_frieze_3d(c.x, tz, 0.795f, uw * 0.99f, ud * 0.99f, 0.028f, frieze_c, gold_trim, 3);
            for (int wx = -1; wx <= 1; wx++) {
                float xw = c.x + (float)wx * uw * 0.52f;
                draw_lattice_window_3d((Vector3){xw, 0.74f, tz + ud * 0.98f}, uw * 0.13f, 0.036f, false, gate_void,
                                       gold_trim);
                draw_lattice_window_3d((Vector3){xw, 0.74f, tz - ud * 0.98f}, uw * 0.13f, 0.036f, false, gate_void,
                                       gold_trim);
            }
            for (int sx = -1; sx <= 1; sx += 2) {
                draw_lattice_window_3d((Vector3){c.x + (float)sx * uw * 0.98f, 0.74f, tz}, ud * 0.26f, 0.036f, true,
                                       gate_void, gold_trim);
            }
            /* upper Xieshan (hip-and-gable) sweeping roof with gable bargeboards, Xuan-yu & 3D tiles */
            draw_swept_roof_3d(c.x, tz, 0.795f, uw * 1.54f, ud * 1.58f, 0.965f, uw * 0.68f, 0.02f, 0.056f, tile_c,
                               ridge_c, ink_edge, 4, true, roof_det, true);
        }

        /* 5. gnarled frontier pine beside gate (brazier & fluttering banner are drawn dynamically) */
        if (vis || !g.sw_renderer) {
            float b_sc = rad / 0.45f;
            draw_pine_tree_3d((Vector3){c.x - hw * 1.18f, 0.015f, c.z + hw * 0.92f}, b_sc * 0.85f, vis);
        }
    } else {
        /* ---------- Imperial Forbidden-City Citadel: jade moat + marble bridge + 3-tier Sumeru terrace
         *            + 4 double-eave corner pavilions + 12-pillar grand palace + Xieshan golden roof ---------- */
        Color plinth1 = gf ? (vis ? (Color){212, 202, 182, 255} : (Color){176, 168, 154, 255})
                           : (vis ? (Color){84, 70, 52, 255} : (Color){40, 34, 27, 255});
        Color plinth2 = ColorLerp(plinth1, gf ? (Color){242, 234, 216, 255} : C_GOLD, 0.24f);
        Color marble_top = ColorLerp(plinth2, gf ? WHITE : (Color){182, 158, 120, 255}, 0.30f);
        Color vermilion = gf ? (vis ? ColorLerp(C_SEAL, owner_c, 0.28f) : (Color){142, 134, 124, 255})
                             : (vis ? ColorLerp((Color){128, 38, 30, 255}, owner_c, 0.38f) : (Color){44, 34, 28, 255});
        /* columns in a deeper lacquer than the owner-tinted wall, so the bays read */
        Color pillar_c = gf ? (vis ? ColorLerp(C_SEAL, (Color){66, 14, 12, 255}, 0.38f)
                                   : ColorLerp(vermilion, C_EDGE, 0.55f))
                            : (vis ? C_GOLD : ColorLerp(C_GOLD, C_EDGE, 0.60f));
        Color gold_c = vis ? (gf ? (Color){196, 136, 42, 255} : C_GOLD) : ColorLerp(C_GOLD, C_EDGE, 0.55f);
        Color frieze_c = gf ? (vis ? (Color){38, 108, 92, 255} : (Color){114, 118, 112, 255})
                            : (vis ? ColorLerp(C_CYAN, C_GOLD, 0.35f) : (Color){44, 40, 34, 255});
        Color plaque_bg = gf ? (Color){30, 52, 68, 255} : (Color){20, 26, 36, 255};
        Color mortar_c = Fade(ink_edge, 0.48f);

        float hw = rad * 0.94f;
        float sw = hw * 0.34f;

        /* 0. jade-water palace moat & arched white-marble Golden Water Bridge */
        draw_moat_and_bridge_3d(c.x, c.z, hw, sw, vis, marble_top, gold_c, ink_edge);

        /* 1. three-tiered Sumeru marble terrace with recessed waist bands, balustrades & Chi-shou waterspouts */
        Color waist_c = ColorLerp(plinth1, ink_edge, 0.22f);
        draw_frustum_box_3d(c.x, c.z, 0.018f, hw * 1.12f, hw * 1.12f, 0.045f, hw * 1.09f, hw * 1.09f, plinth1, plinth2,
                            ink_edge);
        draw_frustum_box_3d(c.x, c.z, 0.045f, hw * 1.04f, hw * 1.04f, 0.088f, hw * 1.04f, hw * 1.04f, waist_c, waist_c,
                            (Color){0, 0, 0, 0});
        draw_frustum_box_3d(c.x, c.z, 0.088f, hw * 1.08f, hw * 1.08f, 0.11f, hw * 1.05f, hw * 1.05f, plinth2, marble_top,
                            ink_edge);
        draw_balustrade_3d(c.x, c.z, 0.11f, hw * 1.02f, hw * 1.02f, 5, 0.048f, true, marble_top, plinth2);

        draw_frustum_box_3d(c.x, c.z, 0.11f, hw * 0.96f, hw * 0.96f, 0.135f, hw * 0.93f, hw * 0.93f, plinth1, plinth2,
                            ink_edge);
        draw_frustum_box_3d(c.x, c.z, 0.135f, hw * 0.90f, hw * 0.90f, 0.178f, hw * 0.90f, hw * 0.90f, waist_c, waist_c,
                            (Color){0, 0, 0, 0});
        draw_frustum_box_3d(c.x, c.z, 0.178f, hw * 0.93f, hw * 0.93f, 0.20f, hw * 0.90f, hw * 0.90f, plinth2, marble_top,
                            ink_edge);
        draw_balustrade_3d(c.x, c.z, 0.20f, hw * 0.87f, hw * 0.87f, 4, 0.045f, true, marble_top, plinth2);

        draw_frustum_box_3d(c.x, c.z, 0.20f, hw * 0.82f, hw * 0.82f, 0.28f, hw * 0.78f, hw * 0.78f, plinth1, marble_top,
                            ink_edge);
        draw_masonry_courses_3d(c.x, c.z, 0.20f, hw * 0.82f, hw * 0.82f, 0.28f, hw * 0.78f, hw * 0.78f, 1, mortar_c);
        /* carved white-marble Chi-shou waterspouts projecting from the terrace corners */
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sz = -1; sz <= 1; sz += 2) {
                Vector3 cs0 = {c.x + (float)sx * hw * 1.02f, 0.10f, c.z + (float)sz * hw * 1.02f};
                Vector3 cs1 = {c.x + (float)sx * hw * 1.13f, 0.095f, c.z + (float)sz * hw * 1.13f};
                g_cyl(cs0, cs1, rad * 0.022f, rad * 0.010f, 4, marble_top);
            }
        }

        /* grand front imperial stone staircase (+Z) with side marble rails & central gilded Dan-bi dragon ramp */
        draw_frustum_box_3d(c.x, c.z + hw * 1.04f, 0.018f, sw * 1.16f, 0.14f, 0.105f, sw * 1.08f, 0.11f, plinth2,
                            marble_top, ink_edge);
        draw_frustum_box_3d(c.x, c.z + hw * 0.93f, 0.105f, sw * 0.96f, 0.12f, 0.20f, sw * 0.88f, 0.10f, plinth2,
                            marble_top, ink_edge);
        draw_frustum_box_3d(c.x, c.z + hw * 0.83f, 0.20f, sw * 0.80f, 0.09f, 0.28f, sw * 0.76f, 0.075f, plinth2,
                            marble_top, ink_edge);
        draw_quad_lit((Vector3){c.x - sw * 0.36f, 0.045f, c.z + hw * 1.16f},
                      (Vector3){c.x + sw * 0.36f, 0.045f, c.z + hw * 1.16f},
                      (Vector3){c.x + sw * 0.32f, 0.285f, c.z + hw * 0.79f},
                      (Vector3){c.x - sw * 0.32f, 0.285f, c.z + hw * 0.79f}, gold_c, ink_edge);
        /* carved central dragon ridge & side trims on the Dan-bi imperial ramp */
        g_cyl((Vector3){c.x, 0.052f, c.z + hw * 1.15f}, (Vector3){c.x, 0.290f, c.z + hw * 0.80f}, rad * 0.016f,
              rad * 0.014f, 4, marble_top);
        for (int sx = -1; sx <= 1; sx += 2) {
            Vector3 s0 = {c.x + (float)sx * sw * 1.12f, 0.075f, c.z + hw * 1.16f};
            Vector3 s1 = {c.x + (float)sx * sw * 0.80f, 0.32f, c.z + hw * 0.81f};
            g_cyl(s0, s1, rad * 0.032f, rad * 0.032f, 5, marble_top);
            g_sphere(s0, rad * 0.042f, marble_top);
        }

        /* 2. four double-tiered imperial corner watch-pavilions (Jiao-lou) */
        Color sub_edge = g.sw_renderer ? (Color){0, 0, 0, 0} : ink_edge;
        Color lower_tile = gf ? (vis ? ColorLerp((Color){46, 66, 74, 255}, owner_c, 0.40f) : (Color){118, 120, 116, 255})
                              : (vis ? ColorLerp(owner_c, (Color){38, 28, 20, 255}, 0.34f) : (Color){32, 26, 20, 255});
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sz = -1; sz <= 1; sz += 2) {
                float tx = c.x + (float)sx * hw * 0.84f;
                float tz = c.z + (float)sz * hw * 0.84f;
                float cw = rad * 0.155f;
                /* the pavilion reaches past the middle terrace (top 0.90 hw): a stone corner pier carries it
                 * down to the lowest one (top 1.05 hw at y 0.11), or its outer half hangs in the air */
                draw_frustum_box_3d(tx, tz, 0.11f, cw * 1.20f, cw * 1.20f, 0.20f, cw * 1.14f, cw * 1.14f, plinth1,
                                    plinth2, sub_edge);
                if (!g.sw_renderer)
                    draw_masonry_courses_3d(tx, tz, 0.11f, cw * 1.20f, cw * 1.20f, 0.20f, cw * 1.14f, cw * 1.14f, 1,
                                            mortar_c);
                draw_frustum_box_3d(tx, tz, 0.20f, cw * 1.14f, cw * 1.14f, 0.23f, cw * 1.08f, cw * 1.08f, plinth2,
                                    marble_top, sub_edge);
                draw_frustum_box_3d(tx, tz, 0.23f, cw * 0.88f, cw * 0.88f, 0.37f, cw * 0.84f, cw * 0.84f, vermilion,
                                    vermilion, sub_edge);
                if (!g.sw_renderer) {
                    for (int px = -1; px <= 1; px += 2) {
                        for (int pz = -1; pz <= 1; pz += 2) {
                            Vector3 cp0 = {tx + (float)px * cw * 1.00f, 0.23f, tz + (float)pz * cw * 1.00f};
                            g_cyl(cp0, (Vector3){cp0.x, 0.375f, cp0.z}, rad * 0.018f, rad * 0.017f, 4, pillar_c);
                        }
                    }
                }
                /* double-tiered miniature corner pavilion roof */
                draw_pavilion_cap_3d(tx, tz, 0.365f, cw * 1.62f, 0.11f, lower_tile, gold_c, sub_edge);
                draw_frustum_box_3d(tx, tz, 0.435f, cw * 0.56f, cw * 0.56f, 0.495f, cw * 0.54f, cw * 0.54f, vermilion,
                                    vermilion, sub_edge);
                draw_pavilion_cap_3d(tx, tz, 0.49f, cw * 1.16f, 0.145f, lower_tile, gold_c, sub_edge);
            }
        }

        /* 3. grand 12-pillar main palace hall + marble plinths + Dougong + studded imperial doors & lattice screens */
        float pw = rad * 0.65f;
        float pd = rad * 0.55f;
        /* blue-stone lower dado wainscot + vermilion hall body */
        draw_frustum_box_3d(c.x, c.z, 0.28f, pw * 1.01f, pd * 1.01f, 0.34f, pw * 1.00f, pd * 1.00f, plinth1, plinth2,
                            ink_edge);
        /* the wall stands back behind the colonnade (a shallow veranda), so the columns read as columns */
        float wpw = pw * 0.93f, wpd = pd * 0.91f;
        draw_frustum_box_3d(c.x, c.z, 0.34f, wpw, wpd, 0.64f, wpw * 0.98f, wpd * 0.98f, vermilion, vermilion,
                            ink_edge);
        draw_wall_eave_shade_3d(c.x, c.z, 0.34f, wpw, wpd, 0.64f, wpw * 0.98f, wpd * 0.98f, 0.47f, vermilion, 0.55f);
        /* 12 colonnade pillars (4 front, 4 back, 2 left, 2 right) with white marble bases */
        for (int i = 0; i < 4; i++) {
            float t = (float)i / 3.0f * 2.0f - 1.0f;
            float px = c.x + t * pw * 0.98f;
            for (int sz = -1; sz <= 1; sz += 2) {
                float pz = c.z + (float)sz * pd * 1.03f;
                g_cyl((Vector3){px, 0.28f, pz}, (Vector3){px, 0.318f, pz}, rad * 0.068f, rad * 0.056f, 6,
                      marble_top);
                g_cyl((Vector3){px, 0.318f, pz}, (Vector3){px, 0.642f, pz}, rad * 0.048f, rad * 0.045f, 6,
                      pillar_c);
            }
        }
        for (int sx = -1; sx <= 1; sx += 2) {
            float px = c.x + (float)sx * pw * 1.03f;
            for (int sz = -1; sz <= 1; sz += 2) {
                float pz = c.z + (float)sz * pd * 0.36f;
                g_cyl((Vector3){px, 0.28f, pz}, (Vector3){px, 0.318f, pz}, rad * 0.068f, rad * 0.056f, 6,
                      marble_top);
                g_cyl((Vector3){px, 0.318f, pz}, (Vector3){px, 0.642f, pz}, rad * 0.048f, rad * 0.045f, 6,
                      pillar_c);
            }
        }
        draw_dougong_frieze_3d(c.x, c.z, 0.635f, pw * 1.04f, pd * 1.05f, 0.05f, frieze_c, gold_c, 7);

        /* front imperial triple-bay doorway (in the set-back wall) + framed blue-gold plaque hung in the middle bay */
        Color door_c = gf ? (Color){48, 22, 18, 255} : (Color){18, 12, 10, 255};
        float dz = c.z + wpd * 0.99f;
        draw_frustum_box_3d(c.x, dz, 0.28f, pw * 0.24f, 0.026f, 0.52f, pw * 0.24f, 0.026f, door_c, door_c, ink_edge);
        g_line((Vector3){c.x, 0.285f, dz + pd * 0.032f}, (Vector3){c.x, 0.518f, dz + pd * 0.032f}, gold_c);
        if (vis && !g.sw_renderer) {
            for (int sx = -1; sx <= 1; sx += 2) {
                for (int dy = 0; dy < 3; dy++) {
                    g_sphere((Vector3){c.x + (float)sx * pw * 0.14f, 0.33f + (float)dy * 0.05f, dz + pd * 0.036f},
                             rad * 0.015f, gold_c);
                }
                g_sphere((Vector3){c.x + (float)sx * pw * 0.07f, 0.40f, dz + pd * 0.042f}, rad * 0.024f, gold_c);
            }
        }
        draw_frustum_box_3d(c.x, c.z + pd * 1.04f, 0.524f, pw * 0.23f, 0.026f, 0.580f, pw * 0.23f, 0.026f, gold_c,
                            gold_c, ink_edge);
        draw_frustum_box_3d(c.x, c.z + pd * 1.055f, 0.531f, pw * 0.19f, 0.018f, 0.573f, pw * 0.19f, 0.018f, plaque_bg,
                            plaque_bg, (Color){0, 0, 0, 0});
        if (vis) {
            for (int px = -1; px <= 1; px++) {
                g_line((Vector3){c.x + (float)px * pw * 0.08f, 0.538f, c.z + pd * 1.076f},
                       (Vector3){c.x + (float)px * pw * 0.08f, 0.566f, c.z + pd * 1.076f}, gold_c);
            }
        }

        /* carved lattice screen windows on front, rear & both sides, in the set-back wall */
        for (int sx = -1; sx <= 1; sx += 2) {
            draw_lattice_window_3d((Vector3){c.x + (float)sx * pw * 0.62f, 0.44f, c.z + wpd * 0.99f}, pw * 0.16f,
                                   0.085f, false, door_c, gold_c);
            draw_lattice_window_3d((Vector3){c.x + (float)sx * pw * 0.52f, 0.44f, c.z - wpd * 0.99f}, pw * 0.18f,
                                   0.085f, false, door_c, gold_c);
            draw_lattice_window_3d((Vector3){c.x + (float)sx * wpw * 0.99f, 0.44f, c.z}, pd * 0.30f, 0.085f, true,
                                   door_c, gold_c);
        }

        /* 4. grand lower sweeping eaves with 3D tile ribs & Wa-dang medallions */
        bool roof_det = vis && !g.sw_renderer;
        draw_swept_roof_3d(c.x, c.z, 0.63f, pw * 1.52f, pd * 1.54f, 0.91f, pw * 0.58f, pd * 0.50f, 0.082f, lower_tile,
                           gold_c, ink_edge, 6, false, roof_det, false);

        /* 5. upper imperial Ming-lou + gallery balustrade + 8 upper pillars + Dougong + 4-sided lattice windows */
        float uw = pw * 0.66f;
        float ud = pd * 0.58f;
        draw_balustrade_3d(c.x, c.z, 0.895f, uw * 1.19f, ud * 1.19f, 3, 0.046f, false, gold_c, vermilion);
        float uwi = uw * 0.93f, udi = ud * 0.88f; /* set back behind its columns like the hall below */
        draw_frustum_box_3d(c.x, c.z, 0.89f, uwi, udi, 1.12f, uwi * 0.97f, udi * 0.97f, vermilion, vermilion, ink_edge);
        draw_wall_eave_shade_3d(c.x, c.z, 0.89f, uwi, udi, 1.12f, uwi * 0.97f, udi * 0.97f, 1.02f, vermilion, 0.50f);
        /* 4 corner columns + 2 more on the front and back, one bay per window */
        for (int sz = -1; sz <= 1; sz += 2) {
            for (int i = 0; i < 4; i++) {
                float t = i == 0 ? -0.98f : i == 1 ? -0.26f : i == 2 ? 0.26f : 0.98f;
                Vector3 up0 = {c.x + t * uw, 0.89f, c.z + (float)sz * ud * 0.98f};
                g_cyl(up0, (Vector3){up0.x, 1.12f, up0.z}, rad * 0.036f, rad * 0.034f, 5, pillar_c);
            }
        }
        draw_dougong_frieze_3d(c.x, c.z, 1.115f, uw * 1.00f, ud * 1.00f, 0.04f, frieze_c, gold_c, 5);
        for (int wx = -1; wx <= 1; wx++) {
            float xw = c.x + (float)wx * uw * 0.52f;
            draw_lattice_window_3d((Vector3){xw, 1.005f, c.z + udi * 0.985f}, uw * 0.14f, 0.056f, false, door_c,
                                   gold_c);
            draw_lattice_window_3d((Vector3){xw, 1.005f, c.z - udi * 0.985f}, uw * 0.14f, 0.056f, false, door_c,
                                   gold_c);
        }
        for (int sx = -1; sx <= 1; sx += 2) {
            draw_lattice_window_3d((Vector3){c.x + (float)sx * uwi * 0.985f, 1.005f, c.z}, ud * 0.28f, 0.056f, true,
                                   door_c, gold_c);
        }

        /* 6. upper gilded Xieshan sweeping roof (with gable bargeboards & Xuan-yu) + lotus golden gourd spire */
        /* the palace's top glaze from its look: 金, 琉璃綠, 琉璃藍 or 黛 */
        static const Color hq_glaze[4] = {
            {186, 130, 38, 255}, {58, 124, 80, 255}, {50, 92, 140, 255}, {66, 64, 72, 255}};
        Color glaze = hq_glaze[look.tile & 3];
        Color upper_tile = gf ? (vis ? ColorLerp(glaze, owner_c, 0.26f) : (Color){146, 134, 114, 255})
                         : (look.tile & 3) == 0 ? gold_c
                                                : ColorLerp(gold_c, glaze, vis ? 0.55f : 0.30f);
        draw_swept_roof_3d(c.x, c.z, 1.11f, uw * 1.58f, ud * 1.62f, 1.40f, uw * 0.66f, 0.02f, 0.076f, upper_tile, gold_c,
                           ink_edge, 5, true, roof_det, true);
        /* lotus pedestal + twin gourd spheres + golden spire needle */
        g_cyl((Vector3){c.x, 1.395f, c.z}, (Vector3){c.x, 1.430f, c.z}, rad * 0.115f, rad * 0.072f, 6, gold_c);
        g_sphere((Vector3){c.x, 1.456f, c.z}, rad * 0.068f, gold_c);
        g_sphere((Vector3){c.x, 1.508f, c.z}, rad * 0.046f, gold_c);
        g_cyl((Vector3){c.x, 1.528f, c.z}, (Vector3){c.x, 1.585f, c.z}, rad * 0.022f, 0.003f, 5, gold_c);

        /* 7. imperial courtyard details: gilded cauldrons & bonsai pines (lanterns & banners are dynamic) */
        if (vis || !g.sw_renderer) {
            float sc_d = rad / 0.50f;
            for (int sx = -1; sx <= 1; sx += 2) {
                draw_palace_vessel_3d((Vector3){c.x + (float)sx * pw * 0.64f, 0.28f, c.z + pd * 1.18f}, sc_d, gold_c);
                draw_pine_tree_3d((Vector3){c.x + (float)sx * hw * 1.24f, 0.018f, c.z + hw * 1.08f}, sc_d * 0.92f, vis);
            }
        }
    }
}

static void ensure_static_castles(void)
{
    const Map *m = &g.s.map;
    if (m->n <= 0)
        return;
    uint64_t sig = compute_territory_sig() ^ (g.sw_renderer ? 0x9E3779B97F4A7C15ULL : 0); /* low drops details */
    if (static_castle_valid && static_castle_mesh.vaoId != 0 && sig == static_castle_sig)
        return;

    if (static_castle_mesh.vaoId != 0) {
        UnloadMesh(static_castle_mesh);
        memset(&static_castle_mesh, 0, sizeof static_castle_mesh);
    }
    rec_tri_n = 0;
    static_line_n = 0;

    geom_recording = true;
    for (int r = 0; r < m->n; r++) {
        int tri0 = rec_tri_n;
        int line0 = static_line_n;
        emit_castle_static_3d(r);
        float ys = castle_y_scale(r);
        if (ys < 0.999f) {
            for (int i = tri0; i < rec_tri_n; i++)
                rec_tri_v[i * 3 + 1] = scale_castle_y(rec_tri_v[i * 3 + 1], ys);
            for (int i = line0; i < static_line_n; i++) {
                static_lines[i].a.y = scale_castle_y(static_lines[i].a.y, ys);
                static_lines[i].b.y = scale_castle_y(static_lines[i].b.y, ys);
            }
        }
    }
    geom_recording = false;

    if (rec_tri_n > 0 && rec_tri_v && rec_tri_c) {
        Mesh mesh = {0};
        mesh.vertexCount = rec_tri_n;
        mesh.triangleCount = rec_tri_n / 3;
        mesh.vertices = rec_tri_v;
        mesh.colors = rec_tri_c;
        UploadMesh(&mesh, false);
        /* VBOs now own GPU copies; detach our reusable CPU scratch arrays before storing */
        mesh.vertices = NULL;
        mesh.colors = NULL;
        static_castle_mesh = mesh;
    }
    if (!static_castle_mat_ready) {
        static_castle_mat = LoadMaterialDefault();
        static_castle_mat.maps[MATERIAL_MAP_DIFFUSE].color = WHITE;
        static_castle_mat_ready = true;
    }
    static_castle_sig = sig;
    static_castle_valid = true;
}

static void draw_static_castles_3d(void)
{
    static const Matrix MAT_ID = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    if (static_castle_mesh.vaoId != 0 && static_castle_mat_ready) {
        rlDrawRenderBatchActive();
        rlDisableBackfaceCulling();
        DrawMesh(static_castle_mesh, static_castle_mat, MAT_ID);
        rlEnableBackfaceCulling();
    }
    if (static_line_n > 0 && static_lines) {
        rlSetTexture(0);
        for (int i = 0; i < static_line_n; i += 2048) {
            int chunk = static_line_n - i;
            if (chunk > 2048)
                chunk = 2048;
            rlCheckRenderBatchLimit(chunk * 2);
            rlBegin(RL_LINES);
            for (int k = 0; k < chunk; k++) {
                const StaticLine *ln = &static_lines[i + k];
                rlColor4ub(ln->c.r, ln->c.g, ln->c.b, ln->c.a);
                rlVertex3f(ln->a.x, ln->a.y, ln->a.z);
                rlVertex3f(ln->b.x, ln->b.y, ln->b.z);
            }
            rlEnd();
        }
    }
}

static void draw_castle_dynamic_3d(int r)
{
    bool gf = theme_is_gufeng();
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    Vector3 c = castle_pos_3d(r, 0.0f);
    float rad = castle_rad_3d(r);
    bool vis = region_visible(r);
    bool is_hq = m->type[r] == REGION_HQ;
    Color owner_c = gr->owner >= 0 ? player_color(gr->owner) : C_NEUTRAL;

    float ys = castle_y_scale(r);
    if (!is_hq) {
        float hw = rad * 0.85f;
        float pw = hw * 0.87f;
        float b_sc = rad / 0.45f;
        draw_brazier_3d((Vector3){c.x - pw * 0.78f, scale_castle_y(0.36f, ys), c.z + pw * 0.62f}, b_sc * 0.85f,
                        vis && (gr->owner >= 0 || gr->neutral_units > 0), (float)g.now * 7.5f + (float)r);
        if (vis && gr->owner >= 0) {
            /* front-right corner of the wall walk: in front of the gatehouse's lower eave (which reaches
             * z = +0.52 rad), behind the front merlons and clear of the corner pier; the cloth flies out
             * over the wall, where nothing stands as high */
            Vector3 fb = {c.x + pw * 0.82f, scale_castle_y(0.36f, ys), c.z + pw * 0.81f};
            /* with round drum towers on the corners the cloth flies inwards, clear of the drum's roof */
            float fdir = castle_look_cached(r)->drums ? -1.0f : 1.0f;
            draw_castle_banner_3d(fb, 0.46f * ys, rad * 0.50f, fdir, owner_c, (float)g.now * 5.2f + (float)r * 1.3f);
        }
    } else {
        float hw = rad * 0.94f;
        float pw = rad * 0.65f;
        float pd = rad * 0.55f;
        draw_moat_shimmer_3d(c.x, c.z, hw, vis);
        if (vis) {
            Color gold_c = gf ? (Color){196, 136, 42, 255} : C_GOLD;
            float lan_glow = 0.85f + 0.15f * sinf((float)g.now * 4.0f + (float)r);
            Color lan_c = gf ? ColorLerp(C_SEAL, (Color){248, 152, 54, 255}, 0.30f * lan_glow)
                             : ColorLerp(C_GOLD, C_RED, 0.32f);
            float cw = rad * 0.155f;
            for (int sx = -1; sx <= 1; sx += 2) {
                float tx = c.x + (float)sx * hw * 0.84f;
                float tz = c.z + hw * 0.84f;
                draw_lantern_3d((Vector3){tx, scale_castle_y(0.36f, ys), tz + cw * 1.24f}, rad * 0.95f, lan_c, gold_c);
                draw_lantern_3d((Vector3){c.x + (float)sx * pw * 0.44f, scale_castle_y(0.61f, ys), c.z + pd * 1.09f},
                                rad * 1.15f, lan_c, gold_c);
                for (int sz = -1; sz <= 1; sz += 2) {
                    draw_lantern_3d((Vector3){c.x + (float)sx * pw * 1.40f, scale_castle_y(0.675f, ys),
                                              c.z + (float)sz * pd * 1.42f},
                                    rad * 0.98f, lan_c, gold_c);
                }
            }
            if (gr->owner >= 0) {
                /* a pair flanking the grand stair on the lowest terrace, in front of the hall's lower eave
                 * (z = 0.85 rad, y 0.63) and short enough to stay under it; the cloths fly inwards towards
                 * the stair, because outwards they would run into the front corner pavilions */
                for (int sx = -1; sx <= 1; sx += 2) {
                    Vector3 fb = {c.x + (float)sx * rad * 0.42f, scale_castle_y(0.11f, ys), c.z + hw * 0.99f};
                    draw_castle_banner_3d(fb, 0.44f * ys, rad * 0.32f, -(float)sx, owner_c,
                                          (float)g.now * 4.6f + (float)r + (float)sx * 0.7f);
                }
            }
        }
    }

    /* 關隘 / 重鎮 walls: drawn each frame (their bars are transformed cubes, which the mesh recorder can't take) */
    if (!is_hq) {
        Color ink_edge = gf ? Fade((Color){48, 40, 32, 255}, vis ? 0.52f : 0.28f) : Fade(C_BRONZE, vis ? 0.34f : 0.16f);
        draw_terrain_extras_3d(r, c, rad, vis, owner_c, ink_edge);
    }

    float ring_base = is_hq ? rad * 1.30f : rad * 1.06f;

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
                    draw_ring_3d((Vector3){c.x, 0.032f, c.z}, ring_base * 1.04f, ring_base * 1.16f, ang + 2.0f,
                                 ang + span - 2.0f, 10, player_color(k));
                }
                ang += span;
            }
        }
    } else {
        /* fog clouds are rendered in a dedicated soft-blended pass in draw_fog_3d() */
    }

    /* FX pulse ring on the ground */
    Color pc_fx;
    float p_fx = fx_cell_pulse(r, &pc_fx);
    if (p_fx > 0) {
        draw_ring_3d((Vector3){c.x, 0.04f, c.z}, ring_base, ring_base + rad * (0.22f + (1.0f - p_fx) * 0.65f), 0.0f,
                     360.0f, 24, Fade(pc_fx, p_fx * 0.7f));
    }

    /* ground completion pulse when a new unit spawns */
    Color sp_c = C_GOLD;
    bool sp_mine = false;
    float sp_t = fx_spawn_fx(r, &sp_c, &sp_mine);
    if (sp_t > 0.0f) {
        float u = 1.0f - sp_t;
        float ease = 1.0f - (1.0f - u) * (1.0f - u);
        Color hi = sp_mine ? ColorLerp(sp_c, C_GOLD, 0.45f) : ColorLerp(sp_c, WHITE, 0.25f);
        float max_mul = sp_mine ? 0.60f : 0.42f;
        float r_out = ring_base + rad * (0.06f + ease * max_mul);
        float ring_w = rad * (sp_mine ? 0.20f : 0.14f) * (1.0f - u * 0.55f);
        draw_ring_3d((Vector3){c.x, 0.046f, c.z}, fmaxf(ring_base * 0.92f, r_out - ring_w), r_out, 0.0f, 360.0f, 28,
                     Fade(hi, sp_t * (sp_mine ? 0.85f : 0.55f)));
    }

    /* watched rotating gilded compass arcs */
    if (g.s.watched[r]) {
        float rot = (float)g.now * 42.0f;
        float wy = is_hq ? 0.72f : 0.56f;
        draw_ring_3d((Vector3){c.x, wy, c.z}, ring_base, ring_base + rad * 0.14f, rot, rot + 75.0f, 12, C_GOLD);
        draw_ring_3d((Vector3){c.x, wy, c.z}, ring_base, ring_base + rad * 0.14f, rot + 180.0f, rot + 255.0f, 12,
                     C_GOLD);
    }

    /* defect-exposed crimson warning rings */
    if (gr->owner >= 0 && g.s.world.tick < g.s.world.exposed_until[gr->owner]) {
        float pulse = 0.55f + 0.45f * sinf((float)g.now * 8.0f);
        draw_ring_3d((Vector3){c.x, 0.045f, c.z}, ring_base + rad * 0.12f, ring_base + rad * 0.28f, 0.0f, 360.0f, 24,
                     Fade(C_RED, pulse));
    }

    /* opening protection (R2.10): a cyan ring around the home castle while it lasts */
    if (is_hq && engine_hq_protected(&g.s.world, m, &g.s.params, r) != NO_PLAYER)
        draw_ring_3d((Vector3){c.x, 0.044f, c.z}, rad * 1.16f, rad * 1.24f, 0.0f, 360.0f, 32, Fade(C_CYAN, 0.8f));
}

/* Marches whose destination we do not know, merged per castle and player: one squad and one tag "N ?" for
 * all of a player's men who left that castle. grp_count[i] is the merged count on the first march of each
 * group (0 on the others), grp_slot[i] its place at the gate. Known marches keep their own entries. */
static int grp_count[MAX_MARCH], grp_slot[MAX_MARCH];

static void group_marches(void)
{
    const World *w = &g.s.world;
    int first[MAX_R][MAX_P], slots[MAX_R] = {0};
    for (int r = 0; r < MAX_R; r++)
        for (int k = 0; k < MAX_P; k++)
            first[r][k] = -1;
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        grp_count[i] = 0;
        grp_slot[i] = 0;
        if (!mv->used || mv->from >= g.s.map.n || !march_shown(mv))
            continue;
        int dest = g.s.march_dest[i];
        if (dest >= 0 && dest < g.s.map.n) {
            grp_count[i] = mv->count;
            continue;
        }
        int *f = &first[mv->from][mv->player];
        if (*f < 0) {
            *f = i;
            grp_count[i] = mv->count;
            grp_slot[i] = slots[mv->from]++;
        } else {
            grp_count[*f] += mv->count;
        }
    }
}

static void ensure_fog_shader(void)
{
    if (fog_shader_tried)
        return;
    fog_shader_tried = true;

    static const char *vs =
        "#version 330\n"
        "in vec3 vertexPosition;\n"
        "in vec2 vertexTexCoord;\n"
        "in vec4 vertexColor;\n"
        "uniform mat4 mvp;\n"
        "out vec3 vWorldPos;\n"
        "void main() {\n"
        "    vWorldPos = vertexPosition;\n"
        "    gl_Position = mvp * vec4(vertexPosition, 1.0);\n"
        "}\n";

    static const char *fs =
        "#version 330\n"
        "in vec3 vWorldPos;\n"
        "uniform sampler2D texture0;\n"
        "uniform float uTime;\n"
        "uniform float uStepLen;\n"
        "uniform float uGufeng;\n"
        "uniform vec3 uFwd;\n"
        "out vec4 finalColor;\n"
        "float hash3(vec3 p) {\n"
        "    p = fract(p * 0.3183099 + 0.1);\n"
        "    p *= 17.0;\n"
        "    return fract(p.x * p.y * p.z * (p.x + p.y + p.z));\n"
        "}\n"
        "float vnoise3(vec3 x) {\n"
        "    vec3 i = floor(x);\n"
        "    vec3 f = fract(x);\n"
        "    f = f * f * (3.0 - 2.0 * f);\n"
        "    float n000 = hash3(i + vec3(0.0, 0.0, 0.0));\n"
        "    float n100 = hash3(i + vec3(1.0, 0.0, 0.0));\n"
        "    float n010 = hash3(i + vec3(0.0, 1.0, 0.0));\n"
        "    float n110 = hash3(i + vec3(1.0, 1.0, 0.0));\n"
        "    float n001 = hash3(i + vec3(0.0, 0.0, 1.0));\n"
        "    float n101 = hash3(i + vec3(1.0, 0.0, 1.0));\n"
        "    float n011 = hash3(i + vec3(0.0, 1.0, 1.0));\n"
        "    float n111 = hash3(i + vec3(1.0, 1.0, 1.0));\n"
        "    float nx00 = mix(n000, n100, f.x);\n"
        "    float nx10 = mix(n010, n110, f.x);\n"
        "    float nx01 = mix(n001, n101, f.x);\n"
        "    float nx11 = mix(n011, n111, f.x);\n"
        "    return mix(mix(nx00, nx10, f.y), mix(nx01, nx11, f.y), f.z);\n"
        "}\n"
        "float vfbm3(vec3 p) {\n"
        "    float v = 0.0;\n"
        "    float a = 0.54;\n"
        "    v += a * vnoise3(p); p = p * 2.04 + vec3(13.1, 7.7, 19.3); a *= 0.50;\n"
        "    v += a * vnoise3(p); p = p * 2.03 + vec3(5.3, 17.1, 11.7); a *= 0.50;\n"
        "    v += a * vnoise3(p);\n"
        "    return v;\n"
        "}\n"
        "float vfbm3_2(vec3 p) {\n"
        "    float v = 0.65 * vnoise3(p);\n"
        "    p = p * 2.04 + vec3(13.1, 7.7, 19.3);\n"
        "    v += 0.35 * vnoise3(p);\n"
        "    return v;\n"
        "}\n"
        "void main() {\n"
        "    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));\n"
        "    vec3 p = vWorldPos + uFwd * ((ign - 0.5) * uStepLen);\n"
        "    if (p.x < -5.0 || p.x > 5.0 || p.z < -5.0 || p.z > 5.0 || p.y < 0.0 || p.y > 1.82)\n"
        "        discard;\n"
        "    vec2 uv = p.xz * 0.1 + 0.5;\n"
        "    float mask = texture(texture0, uv).a;\n"
        "    if (mask < 0.01)\n"
        "        discard;\n"
        "    float maskScale = 0.34 + 0.66 * mask;\n"
        "    if (p.y > 1.76 * maskScale)\n"
        "        discard;\n"
        "    vec3 drift = vec3(uTime * 0.085, -uTime * 0.014, uTime * 0.052);\n"
        "    float b1 = vfbm3(p * vec3(0.52, 0.88, 0.52) + drift);\n"
        "    float domeH = (0.58 + 1.18 * b1) * maskScale;\n"
        "    float topFade = 1.0 - smoothstep(domeH * 0.32, domeH, p.y);\n"
        "    if (topFade < 0.005)\n"
        "        discard;\n"
        "    float b2 = vfbm3_2(p * vec3(1.22, 1.55, 1.22) - drift * 1.35 + vec3(b1 * 0.82));\n"
        "    float n3 = b1 * 0.65 + b2 * 0.35;\n"
        "    float hRatio = clamp(p.y / max(domeH, 0.12), 0.0, 1.0);\n"
        "    float dens = topFade * mask * smoothstep(0.18, 0.72, n3 + (1.0 - hRatio) * 0.42);\n"
        "    if (dens < 0.004)\n"
        "        discard;\n"
        "    float nUp = vfbm3_2((p + vec3(0.14, 0.28, 0.10)) * vec3(0.52, 0.88, 0.52) + drift);\n"
        "    float lit = clamp(0.18 + hRatio * 0.62 + (n3 - nUp) * 0.85, 0.0, 1.0);\n"
        "    vec3 col;\n"
        "    if (uGufeng > 0.5) {\n"
        "        vec3 cShad = vec3(0.58, 0.65, 0.64);\n"
        "        vec3 cMid  = vec3(0.84, 0.86, 0.83);\n"
        "        vec3 cHi   = vec3(0.98, 0.97, 0.93);\n"
        "        col = lit < 0.5 ? mix(cShad, cMid, lit * 2.0) : mix(cMid, cHi, (lit - 0.5) * 2.0);\n"
        "    } else {\n"
        "        vec3 cShad = vec3(0.05, 0.07, 0.10);\n"
        "        vec3 cMid  = vec3(0.14, 0.18, 0.24);\n"
        "        vec3 cHi   = vec3(0.30, 0.36, 0.44);\n"
        "        col = lit < 0.5 ? mix(cShad, cMid, lit * 2.0) : mix(cMid, cHi, (lit - 0.5) * 2.0);\n"
        "    }\n"
        "    float sigma = uGufeng > 0.5 ? 2.30 : 2.50;\n"
        "    float alpha = 1.0 - exp(-dens * sigma * uStepLen);\n"
        "    finalColor = vec4(col, alpha);\n"
        "}\n";

    static const char *fs_sw =
        "#version 330\n"
        "in vec3 vWorldPos;\n"
        "uniform sampler2D texture0;\n"
        "uniform float uTime;\n"
        "uniform float uStepLen;\n"
        "uniform float uGufeng;\n"
        "uniform vec3 uFwd;\n"
        "out vec4 finalColor;\n"
        "float hash3(vec3 p) {\n"
        "    p = fract(p * 0.3183099 + 0.1);\n"
        "    p *= 17.0;\n"
        "    return fract(p.x * p.y * p.z * (p.x + p.y + p.z));\n"
        "}\n"
        "float vnoise3(vec3 x) {\n"
        "    vec3 i = floor(x);\n"
        "    vec3 f = fract(x);\n"
        "    f = f * f * (3.0 - 2.0 * f);\n"
        "    float n000 = hash3(i + vec3(0.0, 0.0, 0.0));\n"
        "    float n100 = hash3(i + vec3(1.0, 0.0, 0.0));\n"
        "    float n010 = hash3(i + vec3(0.0, 1.0, 0.0));\n"
        "    float n110 = hash3(i + vec3(1.0, 1.0, 0.0));\n"
        "    float n001 = hash3(i + vec3(0.0, 0.0, 1.0));\n"
        "    float n101 = hash3(i + vec3(1.0, 0.0, 1.0));\n"
        "    float n011 = hash3(i + vec3(0.0, 1.0, 1.0));\n"
        "    float n111 = hash3(i + vec3(1.0, 1.0, 1.0));\n"
        "    float nx00 = mix(n000, n100, f.x);\n"
        "    float nx10 = mix(n010, n110, f.x);\n"
        "    float nx01 = mix(n001, n101, f.x);\n"
        "    float nx11 = mix(n011, n111, f.x);\n"
        "    return mix(mix(nx00, nx10, f.y), mix(nx01, nx11, f.y), f.z);\n"
        "}\n"
        "void main() {\n"
        "    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));\n"
        "    vec3 p = vWorldPos + uFwd * ((ign - 0.5) * uStepLen);\n"
        "    if (p.x < -5.0 || p.x > 5.0 || p.z < -5.0 || p.z > 5.0 || p.y < 0.0 || p.y > 1.82)\n"
        "        discard;\n"
        "    vec2 uv = p.xz * 0.1 + 0.5;\n"
        "    float mask = texture(texture0, uv).a;\n"
        "    if (mask < 0.01)\n"
        "        discard;\n"
        "    float maskScale = 0.34 + 0.66 * mask;\n"
        "    if (p.y > 1.76 * maskScale)\n"
        "        discard;\n"
        "    vec3 drift = vec3(uTime * 0.085, -uTime * 0.014, uTime * 0.052);\n"
        "    vec3 q = p * vec3(0.52, 0.88, 0.52) + drift;\n"
        "    float b1 = 0.66 * vnoise3(q) + 0.34 * vnoise3(q * 2.04 + vec3(13.1, 7.7, 19.3));\n"
        "    float domeH = (0.58 + 1.18 * b1) * maskScale;\n"
        "    float topFade = 1.0 - smoothstep(domeH * 0.32, domeH, p.y);\n"
        "    if (topFade < 0.005)\n"
        "        discard;\n"
        "    float b2 = vnoise3(p * vec3(1.22, 1.55, 1.22) - drift * 1.35 + vec3(b1 * 0.82));\n"
        "    float n3 = b1 * 0.68 + b2 * 0.32;\n"
        "    float hRatio = clamp(p.y / max(domeH, 0.12), 0.0, 1.0);\n"
        "    float dens = topFade * mask * smoothstep(0.18, 0.72, n3 + (1.0 - hRatio) * 0.42);\n"
        "    if (dens < 0.004)\n"
        "        discard;\n"
        "    float nUp = vnoise3((p + vec3(0.14, 0.28, 0.10)) * vec3(0.52, 0.88, 0.52) + drift);\n"
        "    float lit = clamp(0.18 + hRatio * 0.62 + (n3 - nUp) * 0.85, 0.0, 1.0);\n"
        "    vec3 col;\n"
        "    if (uGufeng > 0.5) {\n"
        "        vec3 cShad = vec3(0.58, 0.65, 0.64);\n"
        "        vec3 cMid  = vec3(0.84, 0.86, 0.83);\n"
        "        vec3 cHi   = vec3(0.98, 0.97, 0.93);\n"
        "        col = lit < 0.5 ? mix(cShad, cMid, lit * 2.0) : mix(cMid, cHi, (lit - 0.5) * 2.0);\n"
        "    } else {\n"
        "        vec3 cShad = vec3(0.05, 0.07, 0.10);\n"
        "        vec3 cMid  = vec3(0.14, 0.18, 0.24);\n"
        "        vec3 cHi   = vec3(0.30, 0.36, 0.44);\n"
        "        col = lit < 0.5 ? mix(cShad, cMid, lit * 2.0) : mix(cMid, cHi, (lit - 0.5) * 2.0);\n"
        "    }\n"
        "    float sigma = uGufeng > 0.5 ? 2.30 : 2.50;\n"
        "    float alpha = 1.0 - exp(-dens * sigma * uStepLen);\n"
        "    finalColor = vec4(col, alpha);\n"
        "}\n";

    fog_shader = LoadShaderFromMemory(vs, g.sw_renderer ? fs_sw : fs);
    if (fog_shader.id != 0) {
        fog_loc_time = GetShaderLocation(fog_shader, "uTime");
        fog_loc_step = GetShaderLocation(fog_shader, "uStepLen");
        fog_loc_gufeng = GetShaderLocation(fog_shader, "uGufeng");
        fog_loc_fwd = GetShaderLocation(fog_shader, "uFwd");
    }
}

static void ensure_fog_tables(void)
{
    if (fog_warp_x && fog_warp_z && fog_wisp && fog_pixels)
        return;
    const int S = FOG_TEX_SZ;
    size_t n = (size_t)S * (size_t)S;
    fog_warp_x = malloc(n * sizeof *fog_warp_x);
    fog_warp_z = malloc(n * sizeof *fog_warp_z);
    fog_wisp = malloc(n * sizeof *fog_wisp);
    fog_pixels = calloc(n, sizeof *fog_pixels);
    if (!fog_warp_x || !fog_warp_z || !fog_wisp || !fog_pixels)
        return;

    for (int py = 0; py < S; py++) {
        float wz = (((float)py + 0.5f) / (float)S - 0.5f) * 10.0f;
        for (int px = 0; px < S; px++) {
            float wx = (((float)px + 0.5f) / (float)S - 0.5f) * 10.0f;
            size_t o = (size_t)py * (size_t)S + (size_t)px;
            float dwx = map_fbm(wx * 0.42f + 1.9f, wz * 0.42f - 2.7f, 3, 7103u) - 0.5f;
            float dwz = map_fbm(wx * 0.42f - 4.3f, wz * 0.42f + 3.1f, 3, 7211u) - 0.5f;
            fog_warp_x[o] = dwx * 0.72f;
            fog_warp_z[o] = dwz * 0.72f;
            float b = map_fbm(wx * 0.65f + dwx * 1.15f, wz * 0.65f + dwz * 1.15f, 3, 7309u);
            fog_wisp[o] = (b - 0.5f) * 1.15f;
        }
    }
}

static uint64_t compute_fog_sig(void)
{
    const Map *m = &g.s.map;
    uint64_t h = 1469598103934665603ULL;
    h ^= (uint64_t)m->n;
    h *= 1099511628211ULL;
    for (int r = 0; r < m->n; r++) {
        uint64_t vis = (uint64_t)(region_visible(r) ? 1 : 0);
        uint64_t hq = (uint64_t)(m->type[r] == REGION_HQ ? 1 : 0);
        uint64_t qx = (uint64_t)(int)floorf(m->x[r] * 1000.0f + 0.5f);
        uint64_t qy = (uint64_t)(int)floorf(m->y[r] * 1000.0f + 0.5f);
        h ^= (vis << 20) ^ (hq << 18) ^ (qx << 9) ^ qy;
        h *= 1099511628211ULL;
    }
    return h;
}

static void update_fog_mask_tex(void)
{
    const Map *m = &g.s.map;
    if (m->n <= 0) {
        fog_has_hidden = false;
        return;
    }
    ensure_fog_tables();
    if (!fog_warp_x || !fog_warp_z || !fog_wisp || !fog_pixels)
        return;

    uint64_t sig = compute_fog_sig();
    if (fog_cache_valid && sig == fog_cache_sig && (!fog_has_hidden || fog_mask_tex.id != 0))
        return;

    float cx[MAX_R], cz[MAX_R];
    bool vis[MAX_R];
    bool any_vis = false, any_hid = false;
    for (int r = 0; r < m->n; r++) {
        Vector3 p = castle_pos_3d(r, 0.0f);
        cx[r] = p.x;
        cz[r] = p.z;
        vis[r] = region_visible(r);
        if (vis[r])
            any_vis = true;
        else
            any_hid = true;
    }

    fog_has_hidden = any_hid;
    if (!any_hid) {
        fog_cache_sig = sig;
        fog_cache_valid = true;
        return;
    }

    const int S = FOG_TEX_SZ;
    float b_rad = base_rad_3d();

    for (int py = 0; py < S; py++) {
        float wz = (((float)py + 0.5f) / (float)S - 0.5f) * 10.0f;
        float az = fabsf(wz);
        for (int px = 0; px < S; px++) {
            float wx = (((float)px + 0.5f) / (float)S - 0.5f) * 10.0f;
            size_t o = (size_t)py * (size_t)S + (size_t)px;

            float frame_fade = 1.0f - smoothstepf(4.62f, 4.92f, fmaxf(fabsf(wx), az));
            if (frame_fade <= 0.001f) {
                fog_pixels[o] = (Color){255, 255, 255, 0};
                continue;
            }

            float qx = wx + fog_warp_x[o];
            float qz = wz + fog_warp_z[o];
            float d_vis2 = 1e9f, d_vis_raw2 = 1e9f, d_inv2 = 1e9f;
            for (int r = 0; r < m->n; r++) {
                float dx = qx - cx[r], dz = qz - cz[r];
                float d2 = dx * dx + dz * dz;
                if (vis[r]) {
                    if (d2 < d_vis2)
                        d_vis2 = d2;
                    float rdx = wx - cx[r], rdz = wz - cz[r];
                    float rd2 = rdx * rdx + rdz * rdz;
                    if (rd2 < d_vis_raw2)
                        d_vis_raw2 = rd2;
                } else {
                    if (d2 < d_inv2)
                        d_inv2 = d2;
                }
            }

            float m_fog = 1.0f;
            if (any_vis) {
                float diff = sqrtf(d_vis2) - sqrtf(d_inv2);
                m_fog = smoothstepf(-0.42f, 0.58f, diff + fog_wisp[o] * 0.55f);
                /* Keep visible castles and their immediate perimeter crisp and clear */
                float clear_pocket = smoothstepf(b_rad * 1.10f, b_rad * 1.85f, sqrtf(d_vis_raw2));
                m_fog *= clear_pocket;
            }

            float alpha = m_fog * frame_fade;
            fog_pixels[o] = (Color){
                255,
                255,
                255,
                (unsigned char)fmaxf(0.0f, fminf(255.0f, alpha * 255.0f)),
            };
        }
    }

    if (fog_mask_tex.id == 0) {
        Image img = {
            .data = fog_pixels,
            .width = S,
            .height = S,
            .mipmaps = 1,
            .format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8,
        };
        fog_mask_tex = LoadTextureFromImage(img);
        if (fog_mask_tex.id != 0) {
            SetTextureFilter(fog_mask_tex, TEXTURE_FILTER_BILINEAR);
            SetTextureWrap(fog_mask_tex, TEXTURE_WRAP_CLAMP);
        }
    } else {
        UpdateTexture(fog_mask_tex, fog_pixels);
    }

    fog_cache_sig = sig;
    fog_cache_valid = true;
}

/* True 3D volumetric fog rendered via back-to-front view-aligned slices through the
 * board volume [-5,5] x [0,1.82] x [-5,5]. Hardware depth testing clips slices cleanly
 * around castles, while the 3D FBM fragment shader evaluates true volumetric cloud domes
 * and top-lit shading from every camera angle (top-down to eye-level side views). */
static void draw_fog_3d(Camera3D cam)
{
    if (!fog_has_hidden || fog_mask_tex.id == 0 || fog_shader.id == 0)
        return;

    Vector3 fwd = {cam.target.x - cam.position.x, cam.target.y - cam.position.y, cam.target.z - cam.position.z};
    float flen = sqrtf(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
    if (flen < 1e-4f)
        return;
    fwd.x /= flen;
    fwd.y /= flen;
    fwd.z /= flen;

    Vector3 right = {-fwd.z, 0.0f, fwd.x};
    float rlen = sqrtf(right.x * right.x + right.z * right.z);
    if (rlen < 1e-4f) {
        right = (Vector3){cosf(cam_yaw), 0.0f, -sinf(cam_yaw)};
    } else {
        right.x /= rlen;
        right.z /= rlen;
    }
    Vector3 cup = {
        right.y * fwd.z - right.z * fwd.y,
        right.z * fwd.x - right.x * fwd.z,
        right.x * fwd.y - right.y * fwd.x,
    };

    /* Project the 8 corners of the 3D fog volume onto the camera basis */
    float d_min = 1e9f, d_max = -1e9f;
    float rx_min = 1e9f, rx_max = -1e9f;
    float ry_min = 1e9f, ry_max = -1e9f;
    const float bx[2] = {-5.0f, 5.0f};
    const float by[2] = {0.0f, 1.82f};
    const float bz[2] = {-5.0f, 5.0f};
    for (int ix = 0; ix < 2; ix++) {
        for (int iy = 0; iy < 2; iy++) {
            for (int iz = 0; iz < 2; iz++) {
                float dx = bx[ix] - cam.position.x;
                float dy = by[iy] - cam.position.y;
                float dz = bz[iz] - cam.position.z;
                float d = dx * fwd.x + dy * fwd.y + dz * fwd.z;
                float rx = dx * right.x + dy * right.y + dz * right.z;
                float ry = dx * cup.x + dy * cup.y + dz * cup.z;
                if (d < d_min)
                    d_min = d;
                if (d > d_max)
                    d_max = d;
                if (rx < rx_min)
                    rx_min = rx;
                if (rx > rx_max)
                    rx_max = rx;
                if (ry < ry_min)
                    ry_min = ry;
                if (ry > ry_max)
                    ry_max = ry;
            }
        }
    }

    if (d_min < 0.25f)
        d_min = 0.25f;
    if (d_max <= d_min + 0.01f)
        return;

    const int N_SLICES = g.sw_renderer ? 10 : 32;
    float step_len = (d_max - d_min) / (float)N_SLICES;
    float now = (float)g.now;
    float gf_f = theme_is_gufeng() ? 1.0f : 0.0f;

    /* Flush opaque geometry before disabling depth writes so volumetric slices blend cleanly */
    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    rlDisableBackfaceCulling();

    BeginShaderMode(fog_shader);
    if (fog_loc_time >= 0)
        SetShaderValue(fog_shader, fog_loc_time, &now, SHADER_UNIFORM_FLOAT);
    if (fog_loc_step >= 0)
        SetShaderValue(fog_shader, fog_loc_step, &step_len, SHADER_UNIFORM_FLOAT);
    if (fog_loc_gufeng >= 0)
        SetShaderValue(fog_shader, fog_loc_gufeng, &gf_f, SHADER_UNIFORM_FLOAT);
    if (fog_loc_fwd >= 0) {
        float fwd_v[3] = {fwd.x, fwd.y, fwd.z};
        SetShaderValue(fog_shader, fog_loc_fwd, fwd_v, SHADER_UNIFORM_VEC3);
    }

    rlCheckRenderBatchLimit(N_SLICES * 4);
    rlSetTexture(fog_mask_tex.id);
    rlBegin(RL_QUADS);
    rlColor4ub(255, 255, 255, 255);
    for (int s = N_SLICES - 1; s >= 0; s--) {
        float d = d_min + ((float)s + 0.5f) * step_len;
        float cx0 = cam.position.x + fwd.x * d;
        float cy0 = cam.position.y + fwd.y * d;
        float cz0 = cam.position.z + fwd.z * d;

        Vector3 v0 = {cx0 + right.x * rx_min + cup.x * ry_min, cy0 + right.y * rx_min + cup.y * ry_min,
                      cz0 + right.z * rx_min + cup.z * ry_min};
        Vector3 v1 = {cx0 + right.x * rx_min + cup.x * ry_max, cy0 + right.y * rx_min + cup.y * ry_max,
                      cz0 + right.z * rx_min + cup.z * ry_max};
        Vector3 v2 = {cx0 + right.x * rx_max + cup.x * ry_max, cy0 + right.y * rx_max + cup.y * ry_max,
                      cz0 + right.z * rx_max + cup.z * ry_max};
        Vector3 v3 = {cx0 + right.x * rx_max + cup.x * ry_min, cy0 + right.y * rx_max + cup.y * ry_min,
                      cz0 + right.z * rx_max + cup.z * ry_min};

        rlTexCoord2f(0.0f, 0.0f);
        rlVertex3f(v0.x, v0.y, v0.z);
        rlTexCoord2f(0.0f, 1.0f);
        rlVertex3f(v1.x, v1.y, v1.z);
        rlTexCoord2f(1.0f, 1.0f);
        rlVertex3f(v2.x, v2.y, v2.z);
        rlTexCoord2f(1.0f, 0.0f);
        rlVertex3f(v3.x, v3.y, v3.z);
    }
    rlEnd();
    rlSetTexture(0);
    EndShaderMode();

    rlDrawRenderBatchActive();
    rlEnableBackfaceCulling();
    rlEnableDepthMask();
}

/* Where a march is drawn. Its destination is secret to everyone but its owner until revealed: a known one
 * walks its road from rim to rim; an unknown one stands outside the gate of the castle it left, facing out, so
 * it reads as "left from here, headed somewhere" and not as part of the garrison. */
static Vector3 march_pos_3d(const March *mv, int dest, float p, int k, float *yaw_deg)
{
    Vector3 a = castle_pos_3d(mv->from, 0.0f);
    float m_rad = base_rad_3d() * 0.34f;
    if (dest >= 0 && dest < g.s.map.n) {
        Vector3 b = castle_pos_3d(dest, 0.0f);
        float dx = b.x - a.x, dz = b.z - a.z;
        float dlen = sqrtf(dx * dx + dz * dz);
        /* start at the castle's rim, stop at the target's: the squad is on the road the whole way */
        float r0 = castle_rad_3d(mv->from) * 1.1f, r1 = castle_rad_3d(dest) * 1.1f;
        float ux = dlen > 0.01f ? dx / dlen : 0.0f, uz = dlen > 0.01f ? dz / dlen : 1.0f;
        float run = fmaxf(0.0f, dlen - r0 - r1);
        float off = (float)((k % 3) - (k % 3 == 2 ? 3 : 0)) * m_rad * 0.9f;
        float s = r0 + run * p;
        if (yaw_deg)
            *yaw_deg = atan2f(dx, dz) * RAD2DEG;
        return (Vector3){a.x + ux * s - uz * off, 0.04f, a.z + uz * s + ux * off};
    }
    /* behind the castle's left shoulder (the name plaque is in front, its unit count on the right),
     * several stacked side by side */
    float rad = castle_rad_3d(mv->from);
    if (yaw_deg)
        *yaw_deg = 90.0f;
    return (Vector3){a.x - rad * 1.5f - (float)k * m_rad * 2.4f, 0.04f, a.z - rad * 0.9f};
}

static void draw_marches_3d(void)
{
    const World *w = &g.s.world;
    int mt = g.s.params.march_ticks > 0 ? g.s.params.march_ticks : 1;
    float s_sc = base_rad_3d() * 0.96f;
    group_marches();
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (grp_count[i] <= 0)
            continue;
        int dest = g.s.march_dest[i];
        bool known = dest >= 0 && dest < g.s.map.n;
        float left = (float)(mv->arrive_tick - w->tick) - g.frac;
        float p = fminf(1.0f, fmaxf(0.0f, 1.0f - left / (float)mt));
        Color pc = player_color(mv->player);
        int k = grp_slot[i];
        float yaw_deg = 0.0f;
        Vector3 pos = march_pos_3d(mv, dest, p, k, &yaw_deg);

        if (known) {
            /* the road ahead, in the marcher's colour */
            Vector3 b = castle_pos_3d(dest, 0.0f);
            draw_flat_bar_3d((Vector3){pos.x, 0.045f, pos.z}, (Vector3){b.x, 0.045f, b.z}, 0.05f, 0.01f,
                             Fade(pc, mv->player == g.s.me ? 0.75f : 0.45f));
        }
        /* one squad: 1, 3 or 5 figures */
        static const Vector2 form_1[1] = {{0.0f, 0.0f}};
        static const Vector2 form_3[3] = {{0.0f, 0.24f}, {-0.22f, -0.18f}, {0.22f, -0.18f}};
        static const Vector2 form_5[5] = {
            {0.0f, 0.30f}, {-0.24f, 0.02f}, {0.24f, 0.02f}, {-0.38f, -0.26f}, {0.38f, -0.26f},
        };
        int n_soldiers = grp_count[i] >= 4 ? 5 : grp_count[i] >= 2 ? 3 : 1;
        const Vector2 *form = n_soldiers == 5 ? form_5 : n_soldiers == 3 ? form_3 : form_1;
        float yr = yaw_deg * DEG2RAD;
        float sy_f = sinf(yr), cy_f = cosf(yr);
        for (int u = 0; u < n_soldiers; u++) {
            float lx = form[u].x * s_sc, lz = form[u].y * s_sc;
            Vector3 sp = {pos.x + lx * cy_f + lz * sy_f, pos.y, pos.z - lx * sy_f + lz * cy_f};
            float phase = known ? (float)g.now * 9.0f + (float)i * 1.7f + (float)u * 1.1f : 0.0f;
            draw_soldier_3d(sp, yaw_deg, s_sc, pc, phase, u == 0);
        }
    }
}

/* Rings around the selected, cursor and hovered castles: they follow the mouse. */
static void draw_board_rings(int active_src, Color me_c)
{
    const Map *m = &g.s.map;
    /* 3D selection / cursor / hover ground rings */
    if (active_src >= 0 && !g.s.replay) {
        Vector3 sc = castle_pos_3d(active_src, 0.036f);
        float sr = castle_rad_3d(active_src) * (m->type[active_src] == REGION_HQ ? 1.18f : 1.0f);
        draw_ring_3d(sc, sr * 1.18f, sr * 1.36f, 0.0f, 360.0f, 24, me_c);
        for (int o = 0; o < m->n; o++) {
            if (!can_send_to(active_src, o))
                continue;
            Vector3 oc = castle_pos_3d(o, 0.036f);
            float orad = castle_rad_3d(o) * (m->type[o] == REGION_HQ ? 1.18f : 1.0f);
            bool hot = o == g.hover;
            draw_ring_3d(oc, orad * 1.16f, orad * 1.30f, 0.0f, 360.0f, 24,
                         Fade(me_c, hot ? 0.95f : 0.45f + 0.15f * sinf((float)g.now * 4.0f)));
        }
    }
    if (g.cur >= 0 && g.cur < m->n) {
        float cr = castle_rad_3d(g.cur) * (m->type[g.cur] == REGION_HQ ? 1.18f : 1.0f);
        draw_ring_3d(castle_pos_3d(g.cur, 0.038f), cr * 1.15f, cr * 1.26f, 0.0f, 360.0f, 24,
                     Fade(C_TEXT, 0.55f + 0.30f * sinf((float)g.now * 5.0f)));
    }
    if (g.hover >= 0 && g.hover != g.cur && ui_live()) {
        float hr = castle_rad_3d(g.hover) * (m->type[g.hover] == REGION_HQ ? 1.18f : 1.0f);
        draw_ring_3d(castle_pos_3d(g.hover, 0.038f), hr * 1.15f, hr * 1.25f, 0.0f, 360.0f, 24, Fade(C_TEXT, 0.38f));
    }
}

/* The board's still layer: table, territory, roads and castles; with_rings puts the rings in their
 * place under the castles (high quality draws everything in one pass). */
/* Where the wall of pass r ends on side sgn (see draw_terrain_extras_3d). */
static Vector3 pass_wall_end(int r, int sgn)
{
    Vector3 c = castle_pos_3d(r, 0.0f);
    float rad = castle_rad_3d(r);
    float dx = -c.x, dz = -c.z, dl = sqrtf(dx * dx + dz * dz);
    if (dl < 0.001f) {
        dx = 0.0f;
        dz = 1.0f;
    } else {
        dx /= dl;
        dz /= dl;
    }
    float px = -dz, pz = dx;
    return (Vector3){c.x + px * rad * 2.30f * (float)sgn + dx * rad * 0.18f, 0.0f,
                     c.z + pz * rad * 2.30f * (float)sgn + dz * rad * 0.18f};
}

/* A ring of ink mountains from one pass's wall to the next, all the way round: the middle of the map is
 * walled in by ranges and the passes are the gates. Hills are left out wherever a road or castle would be. */
/* One ink hill every so often along polyline pts (world coordinates), skipping roads and castles. */
static bool hill_spot_clear(Vector3 pt, float rad)
{
    const Map *m = &g.s.map;
    for (int q = 0; q < m->n; q++) {
        Vector3 cq = castle_pos_3d(q, 0.0f);
        float dxq = pt.x - cq.x, dzq = pt.z - cq.z;
        if (dxq * dxq + dzq * dzq < (castle_rad_3d(q) * 1.5f) * (castle_rad_3d(q) * 1.5f))
            return false;
        for (int e = 0; e < m->nadj[q]; e++) {
            int o = m->adj[q][e];
            if (o <= q)
                continue;
            Vector3 co = castle_pos_3d(o, 0.0f);
            if (dist_to_seg2d(pt.x, pt.z, cq.x, cq.z, co.x, co.z) < rad * 0.62f)
                return false;
        }
    }
    return true;
}

/* Mountain ranges written in the map file ("range" lines): a chain of ink hills along each one. */
static bool draw_map_ranges_3d(void)
{
    const Map *m = &g.s.map;
    bool any = false;
    float rad = base_rad_3d();
    for (int k = 0; k < m->ntlines; k++) {
        if (m->tline_kind[k] != TLINE_RANGE)
            continue;
        any = true;
        for (int i = 0; i + 1 < m->tline_n[k]; i++) {
            float ax = (m->tline_x[k][i] - 0.5f) * map_span(), az = (m->tline_y[k][i] - 0.5f) * map_span();
            float bx = (m->tline_x[k][i + 1] - 0.5f) * map_span(), bz = (m->tline_y[k][i + 1] - 0.5f) * map_span();
            float len = sqrtf((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
            /* clumps every ~2.6 castle radii with jitter along and across the line, alternately near and far */
            int steps = (int)(len / (rad * 2.6f));
            if (steps < 1)
                steps = 1;
            for (int s2 = 0; s2 < steps; s2++) {
                uint32_t hsh = (uint32_t)(k * 977 + i * 131 + s2 * 31 + 7) * 2654435761u;
                float jr = (float)((hsh >> 8) & 255) / 255.0f, jh = (float)((hsh >> 16) & 255) / 255.0f;
                float jo = ((float)((hsh >> 24) & 255) / 255.0f - 0.5f) * rad * 0.9f;
                float t = ((float)s2 + 0.3f + 0.4f * jr) / (float)steps;
                float nx = -(bz - az) / len, nz = (bx - ax) / len;
                Vector3 pt = {ax + (bx - ax) * t + nx * jo, 0.0f, az + (bz - az) * t + nz * jo};
                if (hill_spot_clear(pt, rad))
                    draw_hill_cluster_3d(pt, rad * (0.70f + 0.30f * jh), 0.26f + 0.10f * jh, hsh, (s2 % 2) ? 0.40f : 0.05f);
            }
        }
    }
    return any;
}

static void draw_pass_ranges_3d(void)
{
    const Map *m = &g.s.map;
    if (draw_map_ranges_3d())
        return; /* the map draws its own mountains */
    int ps[MAX_R], np = 0;
    for (int r = 0; r < m->n; r++)
        if (m->kind[r] == KIND_PASS)
            ps[np++] = r;
    if (np < 2)
        return;
    float ang[MAX_R];
    for (int i = 0; i < np; i++) {
        Vector3 c = castle_pos_3d(ps[i], 0.0f);
        ang[i] = atan2f(c.z, c.x);
    }
    for (int i = 0; i < np; i++) /* sort by angle round the centre */
        for (int j = i + 1; j < np; j++)
            if (ang[j] < ang[i]) {
                float ta = ang[i];
                ang[i] = ang[j];
                ang[j] = ta;
                int tr = ps[i];
                ps[i] = ps[j];
                ps[j] = tr;
            }
    float rad = castle_rad_3d(ps[0]);
    for (int i = 0; i < np; i++) {
        int a = ps[i], b = ps[(i + 1) % np];
        /* the wall end of a that faces b, and of b that faces a */
        Vector3 cb = castle_pos_3d(b, 0.0f), ca = castle_pos_3d(a, 0.0f);
        Vector3 ea0 = pass_wall_end(a, -1), ea1 = pass_wall_end(a, 1);
        Vector3 eb0 = pass_wall_end(b, -1), eb1 = pass_wall_end(b, 1);
        float da0 = (ea0.x - cb.x) * (ea0.x - cb.x) + (ea0.z - cb.z) * (ea0.z - cb.z);
        float da1 = (ea1.x - cb.x) * (ea1.x - cb.x) + (ea1.z - cb.z) * (ea1.z - cb.z);
        float db0 = (eb0.x - ca.x) * (eb0.x - ca.x) + (eb0.z - ca.z) * (eb0.z - ca.z);
        float db1 = (eb1.x - ca.x) * (eb1.x - ca.x) + (eb1.z - ca.z) * (eb1.z - ca.z);
        Vector3 s0 = da0 < da1 ? ea0 : ea1, s1 = db0 < db1 ? eb0 : eb1;
        /* halfway round the centre between the two walls: one far, pale clump. The gap between the clumps is
         * left empty on purpose (留白): the eye joins them into a range without a fence of identical cones. */
        float a0 = atan2f(s0.z, s0.x), a1 = atan2f(s1.z, s1.x);
        while (a1 <= a0)
            a1 += 6.283185f;
        float r0 = sqrtf(s0.x * s0.x + s0.z * s0.z), r1 = sqrtf(s1.x * s1.x + s1.z * s1.z);
        float an = (a0 + a1) * 0.5f, rr = (r0 + r1) * 0.5f;
        Vector3 pt = {cosf(an) * rr, 0.0f, sinf(an) * rr};
        if (hill_spot_clear(pt, rad))
            draw_hill_cluster_3d(pt, rad * 0.75f, 0.24f, (uint32_t)(a * 31 + b * 7 + 3), 0.45f);
    }
}

static void draw_board_still(int active_src, Color me_c, bool with_rings)
{
    const Map *m = &g.s.map;
    draw_table_3d();

    /* 3D contiguous Voronoi territory domain & frontier borders (depth-write off so ground/moats stay clean) */
    if (terr_tex.id != 0) {
        rlDrawRenderBatchActive();
        rlDisableDepthMask();
        draw_ground_quad_3d(terr_tex, 0.004f, 5.0f, WHITE);
        rlDrawRenderBatchActive();
        rlEnableDepthMask();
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
    if (with_rings)
        draw_board_rings(active_src, me_c);

    draw_pass_ranges_3d();

    /* 3D castles: cached static mesh (1 GPU draw call) + batched ink outlines + dynamic animations */
    draw_static_castles_3d();
    for (int r = 0; r < m->n; r++)
        draw_castle_dynamic_3d(r);
}

/* Low quality's fog of war: the same mask as the volumetric clouds, laid flat as two washes of ink. */
static void draw_fog_flat(void)
{
    if (!fog_has_hidden || fog_mask_tex.id == 0)
        return;
    Color wash = theme_is_gufeng() ? (Color){214, 216, 208, 255} : (Color){20, 24, 32, 255};
    rlDrawRenderBatchActive();
    rlDisableDepthMask();
    draw_ground_quad_3d(fog_mask_tex, 0.30f, 5.0f, Fade(wash, 0.62f));
    draw_ground_quad_3d(fog_mask_tex, 0.62f, 5.0f, Fade(wash, 0.55f));
    rlDrawRenderBatchActive();
    rlEnableDepthMask();
}

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* Everything draw_board_still shows, so its picture is redrawn only when this changes. */
static uint64_t still_sig(int active_src)
{
    const Map *m = &g.s.map;
    uint64_t h = 1469598103934665603ULL;
    float cam[5] = {cam_yaw, cam_pitch, cam_dist, cam_pan_x, cam_pan_z};
    int misc[6] = {rt_w, rt_h, g.theme, active_src, g.s.me, m->n};
    h = fnv(h, cam, sizeof cam);
    h = fnv(h, misc, sizeof misc);
    for (int r = 0; r < m->n; r++) {
        const Region *gr = &g.s.world.region[r];
        bool exposed = gr->owner >= 0 && g.s.world.tick < g.s.world.exposed_until[gr->owner];
        int st[6] = {gr->owner, gr->neutral_units, region_visible(r), g.s.watched[r], exposed,
                     m->type[r] == REGION_HQ ? engine_hq_protected(&g.s.world, m, &g.s.params, r) : -2};
        h = fnv(h, st, sizeof st);
        h = fnv(h, gr->units, sizeof gr->units);
    }
    return h;
}

/* Copies static_rt, colour and depth, into map_rt; call inside BeginTextureMode(map_rt). */
static void copy_still(void)
{
    rlDrawRenderBatchActive();
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, static_rt.id);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, map_rt.id);
    rlBlitFramebuffer(0, 0, rt_w, rt_h, 0, 0, rt_w, rt_h, 0x00004000 | 0x00000100); /* GL colour | depth */
    rlEnableFramebuffer(map_rt.id);
}

/* ---------- camera moves for the intro (gui_intro.c) ---------- */

static void cam_unwrap_yaw(void)
{
    float w = fmodf(cam_yaw, 2.0f * CAM_PI); /* the shortest turn back to DEF_YAW */
    if (w > CAM_PI)
        w -= 2.0f * CAM_PI;
    if (w < -CAM_PI)
        w += 2.0f * CAM_PI;
    cam_yaw = w;
}

void map_cam_focus(int r, float dist, float lift)
{
    if (r < 0 || r >= g.s.map.n)
        return;
    Vector3 p = castle_pos_3d(r, 0.0f);
    map_cam_frame(p.x, p.z + dist * lift, dist);
}

void map_cam_frame(float pan_x, float pan_z, float dist)
{
    cam_unwrap_yaw();
    tgt_yaw = DEF_YAW;
    tgt_pitch = DEF_PITCH;
    tgt_dist = fminf(MAX_DIST, fmaxf(MIN_DIST, dist));
    tgt_pan_x = pan_x;
    tgt_pan_z = pan_z;
    clamp_pan();
}

void map_cam_overview(void)
{
    cam_unwrap_yaw();
    tgt_yaw = DEF_YAW;
    tgt_pitch = DEF_PITCH;
    tgt_dist = DEF_DIST;
    tgt_pan_x = 0.0f;
    tgt_pan_z = 0.0f;
}

void map_cam_ease(float per_sec) { cam_ease = per_sec > 0.0f ? per_sec : 12.0f; }

void map_prepare_3d(void)
{
    if (g.map.width < 16.0f || g.map.height < 16.0f)
        return;
    update_camera();
    ensure_rt();
    if (map_rt.id == 0)
        return;

    int active_src = g.dragging && g.drag_src >= 0 ? g.drag_src : g.src;
    Color me_c = player_color(g.s.me);
    Camera3D cam = make_camera();
    Color bg = theme_is_gufeng() ? C_BG : (Color){14, 11, 9, 255};

    /* Build/update procedural textures before entering the offscreen 3D render pass */
    ensure_ground_tex(theme_is_gufeng());
    if (!gfx_low())
        ensure_fog_shader();
    update_territory_tex();
    update_fog_mask_tex();
    ensure_static_castles(); /* the castles' still geometry as one mesh, rebuilt when owners or sight change */

    if (!gfx_low()) {
        BeginTextureMode(map_rt);
        ClearBackground(bg);
        BeginMode3D(cam);
        draw_board_still(active_src, me_c, true);
        draw_marches_3d();
        /* 3D atmospheric ink-wash fog clouds (soft depth-masked pass) */
        draw_fog_3d(cam);
        EndMode3D();
        EndTextureMode();
        static_at = -1.0;
        return;
    }

    if (static_rt.id == 0 || static_rt.texture.width != rt_w || static_rt.texture.height != rt_h) {
        if (static_rt.id != 0)
            UnloadRenderTexture(static_rt);
        static_rt = LoadRenderTexture(rt_w, rt_h);
        static_at = -1.0;
    }
    uint64_t sig = still_sig(active_src);
    /* the animated parts (banners, braziers) hold still at time 0; redraw now and then anyway for anything
     * the signature misses */
    if (static_at < 0.0 || sig != static_sig || g.now - static_at > 2.0) {
        double now = g.now;
        g.now = 0.0;
        BeginTextureMode(static_rt);
        ClearBackground(bg);
        BeginMode3D(cam);
        draw_board_still(active_src, me_c, false);
        EndMode3D();
        EndTextureMode();
        g.now = now;
        static_sig = sig;
        static_at = now;
    }
    BeginTextureMode(map_rt);
    copy_still();
    BeginMode3D(cam);
    draw_board_rings(active_src, me_c);
    draw_marches_3d();
    draw_fog_flat();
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

/* The way our men would march from src to dst (遠征: through our own castles, one leg per road), dashed,
 * arrow on the last leg. Returns the number of legs, 0 if there is no way. */
static int route_arrow(int src, int dst, float thick, Color c)
{
    uint8_t path[MAX_R];
    int n = engine_route(&g.s.world, &g.s.map, g.s.me, src, dst, path, MAX_R);
    if (n < 1 && map_adjacent(&g.s.map, src, dst)) {
        path[0] = (uint8_t)dst;
        n = 1;
    }
    int prev = src;
    for (int i = 0; i < n; i++) {
        if (cell_in_front(prev) && cell_in_front(path[i])) {
            Vector2 a = cell_center(prev), b = cell_center(path[i]);
            if (i == n - 1) {
                arrow_2d(a, b, thick, c);
            } else { /* a leg through our own castle: dashes, no head */
                Vector2 d = {b.x - a.x, b.y - a.y};
                float len = sqrtf(d.x * d.x + d.y * d.y);
                if (len >= 1) {
                    d.x /= len;
                    d.y /= len;
                    float dash = FS(10), off = fmodf((float)g.now * FS(34), dash * 2);
                    for (float t = -dash * 2 + off; t < len; t += dash * 2) {
                        float t0 = fmaxf(0, t), t1 = fminf(len, t + dash);
                        if (t1 > t0)
                            DrawLineEx((Vector2){a.x + d.x * t0, a.y + d.y * t0},
                                       (Vector2){a.x + d.x * t1, a.y + d.y * t1}, thick, c);
                    }
                    DrawCircleV(b, thick * 1.6f, c);
                }
            }
        }
        prev = path[i];
    }
    return n;
}

/* "派 5" for a neighbour, "派 5 · 3 段 27 秒" for a 遠征 */
static void send_label(char *out, size_t cap, int n, int legs)
{
    if (legs > 1)
        snprintf(out, cap, "派 %d · %d 段 %d 秒", n, legs, legs * g.s.params.march_ticks / TICKS_PER_SEC);
    else
        snprintf(out, cap, "派 %d", n);
}

static Color mul_alpha(Color c, float a)
{
    if (a >= 0.999f)
        return c;
    if (a <= 0.0f)
        a = 0.0f;
    c.a = (unsigned char)lroundf((float)c.a * a);
    return c;
}

/* True if the camera-to-point ray hits a nearer castle's 3D volume (used to fade occluded 2D HUD at low angles). */
static bool point_occluded_by_castle(Vector3 pt, int skip_r)
{
    const Map *m = &g.s.map;
    Camera3D cam = make_camera();
    Vector3 o = cam.position;
    Vector3 d = {pt.x - o.x, pt.y - o.y, pt.z - o.z};
    float a = d.x * d.x + d.z * d.z;
    for (int c = 0; c < m->n; c++) {
        if (c == skip_r)
            continue;
        bool hq = m->type[c] == REGION_HQ;
        Vector3 cc = castle_pos_3d(c, 0.0f);
        float R = castle_rad_3d(c) * (hq ? 0.92f : 0.82f);
        float H = scale_castle_y(hq ? 1.48f : 0.90f, castle_y_scale(c));
        float ox = o.x - cc.x, oz = o.z - cc.z;
        if (a < 1e-6f) {
            if (ox * ox + oz * oz < R * R && pt.y < H && o.y > H)
                return true;
            continue;
        }
        float b = ox * d.x + oz * d.z;
        float cv = ox * ox + oz * oz - R * R;
        float disc = b * b - a * cv;
        if (disc <= 0.0f)
            continue;
        float sq = sqrtf(disc);
        float lo = fmaxf(0.04f, (-b - sq) / a);
        float hi = fminf(0.95f, (-b + sq) / a);
        if (lo >= hi)
            continue;
        float ya = o.y + lo * d.y;
        float yb = o.y + hi * d.y;
        if (fminf(ya, yb) <= H && fmaxf(ya, yb) >= 0.0f)
            return true;
    }
    return false;
}

Color gui_castle_kind_color(int r)
{
    const Map *m = &g.s.map;
    if (r < 0 || r >= m->n || m->type[r] == REGION_HQ)
        return (Color){44, 36, 30, 240};
    return m->kind[r] == KIND_PASS        ? (Color){104, 86, 62, 240}
           : m->kind[r] == KIND_CITY      ? (Color){104, 64, 116, 240}
           : m->trait[r] == TRAIT_FORT     ? (Color){66, 84, 104, 240}
           : m->trait[r] == TRAIT_BARRACKS ? (Color){156, 52, 38, 240}
                                           : (Color){178, 128, 34, 240};
}

static void draw_castle_hud(int r, Rectangle clip)
{
    const Map *m = &g.s.map;
    const Region *gr = &g.s.world.region[r];
    bool vis = region_visible(r);
    bool is_hq = m->type[r] == REGION_HQ;
    bool focus = r == g.hover || r == g.cur || r == g.src || (g.dragging && r == g.drag_src);
    float rad3 = castle_rad_3d(r);
    float pr = projected_rad(r);
    Color owner_c = gr->owner >= 0 ? player_color(gr->owner) : C_NEUTRAL;

    /* 2. castle name plaque at front base (always faces the camera around 360 deg yaw) */
    float front_off = rad3 * (is_hq ? 1.38f : 1.18f);
    Vector3 front3 = castle_pos_3d(r, 0.02f);
    front3.x += sinf(cam_yaw) * front_off;
    front3.z += cosf(cam_yaw) * front_off;
    Vector2 front;
    if (!project_3d_vis(front3, &front, NULL))
        return;
    float fa = (!focus && point_occluded_by_castle(front3, r)) ? 0.24f : 1.0f;
    char rn[REGION_NAME_LEN];
    const char *label = rn;
    char hq_lab[40];
    if (is_hq && m->hq_of[r] >= 0 && m->hq_of[r] < g.s.n && g.s.name[m->hq_of[r]][0]) {
        label = g.s.name[m->hq_of[r]];
        if (m->title[0] && (unsigned char)m->label[r][0] >= 0x80) { /* a historical capital: show the state too */
            snprintf(hq_lab, sizeof hq_lab, "%s %s", m->label[r], g.s.name[m->hq_of[r]]);
            label = hq_lab;
        }
    }
    else
        gui_region_name(r, rn);
    float nfsz = fmaxf(FS(12.5f), fminf(FS(16.5f), pr * 0.44f));
    float max_tw = FS(116);
    Vector2 lts = text_size(label, nfsz);
    float ltw = fminf(max_tw, lts.x);
    float pw = fmaxf(FS(26), ltw + FS(10));
    float ph = fmaxf(FS(18), fmaxf(nfsz, lts.y) + FS(4));
    Rectangle plaque = {front.x - pw * 0.5f, front.y - ph * 0.35f, pw, ph};
    if (!CheckCollisionRecs(plaque, clip))
        return;
    Color pbg, pbd, ptx;
    if (theme_is_gufeng()) {
        Color hq = m->hq_of[r] >= 0 ? player_color(m->hq_of[r]) : C_SEAL; /* whose capital, at a glance */
        pbg = is_hq ? (vis ? hq : Fade(hq, 0.72f)) : (Color){56, 44, 34, 232};
        pbd = is_hq ? (Color){244, 224, 184, 255} : C_BRONZE;
        ptx = (Color){248, 242, 228, 255};
    } else {
        pbg = is_hq ? (vis ? C_GOLD : Fade(C_GOLD, 0.75f)) : C_INK;
        pbd = is_hq ? C_DARK_TEXT : C_BRONZE;
        ptx = is_hq ? C_DARK_TEXT : C_TEXT;
    }
    float pround = theme_is_gufeng() ? 0.14f : 0.35f;
    DrawRectangleRounded(plaque, pround, 6, mul_alpha(pbg, fa));
    DrawRectangleRoundedLinesEx(plaque, pround, 6, 1.0f, mul_alpha(Fade(pbd, 0.85f), fa));
    if (lts.x <= max_tw)
        text_center(label, plaque, nfsz, mul_alpha(ptx, fa));
    else
        text_fit(label, plaque.x + FS(7), plaque.y + (plaque.height - lts.y) * 0.5f, nfsz, max_tw, mul_alpha(ptx, fa));

    /* 2b. castle type docked to the left end of the plaque, one character each: 主 (capital), 關 / 鎮 (R2.11,
     * R2.12) or 兵 / 塞 / 富 (R2.13); the click menu spells it out. Map facts, so shown under fog too; each type
     * has its own colour so it reads before the word does. */
    const char *kind = gui_castle_type_short(r);
    if (kind) {
        Color kc = gui_castle_kind_color(r);
        float ksz = fmaxf(FS(11), nfsz * 0.78f);
        float kw = text_size(kind, ksz).x + FS(7);
        Rectangle chip = {plaque.x - kw + FS(1), plaque.y, kw, plaque.height};
        if (CheckCollisionRecs(chip, clip)) {
            float kround = theme_is_gufeng() ? 0.20f : 0.5f;
            DrawRectangleRounded(chip, kround, 6, mul_alpha(kc, fa));
            DrawRectangleRoundedLinesEx(chip, kround, 6, 1.0f, mul_alpha(Fade(pbd, 0.85f), fa));
            text_center(kind, chip, ksz, mul_alpha((Color){252, 246, 232, 255}, fa));
        }
    }

    /* 2c. unit count docked to the right end of the name plaque: one label per castle, nothing floats over the roofs */
    {
        float ta = fa;
        float fsz = nfsz;
        float badge_r = fsz * 0.62f;

        int total_vis = 0, allied_count = 0;
        char ally_tag[48] = "";
        if (vis) {
            if (gr->neutral_units > 0)
                total_vis = gr->neutral_units;
            for (int k = 0; k < g.s.n; k++) {
                if (gr->units[k] > 0) {
                    total_vis += gr->units[k];
                    allied_count++;
                    if (strlen(ally_tag) + 10 < sizeof ally_tag)
                        snprintf(ally_tag + strlen(ally_tag), sizeof ally_tag - strlen(ally_tag), "%s%s%d",
                                 allied_count > 1 ? "+" : "", pinitial(k), gr->units[k]);
                }
            }
            char num[16];
            snprintf(num, sizeof num, "%d", total_vis);
            float bw = fmaxf(badge_r * 1.95f, text_size(num, fsz).x + FS(10));
            Rectangle cap = {plaque.x + plaque.width - FS(1), plaque.y, bw, plaque.height};
            if (CheckCollisionRecs(cap, clip)) {
                float cround = theme_is_gufeng() ? 0.20f : 0.5f;
                DrawRectangleRounded(cap, cround, 8, mul_alpha(C_INK, ta));
                DrawRectangleRoundedLinesEx(cap, cround, 8, FS(1.6f), mul_alpha(owner_c, ta));
                Color num_col = total_vis > 0 ? C_TEXT : C_DIM;
                if (gr->neutral_units > 0 && total_vis == gr->neutral_units)
                    num_col = theme_is_gufeng() ? (Color){92, 82, 68, 255} : (Color){222, 210, 188, 255};
                text_center(num, cap, fsz, mul_alpha(num_col, ta));
            }
            if (allied_count >= 2) {
                float afsz = fmaxf(FS(13), fsz * 0.56f);
                float aw = text_size(ally_tag, afsz).x + FS(10);
                Rectangle acap = {cap.x + cap.width * 0.5f - aw * 0.5f, cap.y + cap.height + FS(2), aw, afsz + FS(4)};
                if (CheckCollisionRecs(acap, clip)) {
                    DrawRectangleRounded(acap, theme_is_gufeng() ? 0.15f : 0.4f, 6, mul_alpha(C_INK, ta));
                    if (theme_is_gufeng())
                        DrawRectangleRoundedLinesEx(acap, 0.15f, 6, 1.0f, mul_alpha(Fade(C_BRONZE, 0.6f), ta));
                    text_center(ally_tag, acap, afsz, mul_alpha(C_GOLD, ta));
                }
            }
        } else {
            /* fogged: show a count only for units we can see anyway (spotlit); no "?" box */
            int spot = 0;
            for (int k = 0; k < g.s.n; k++)
                if (gr->units[k] > 0 && g.v.spotlit[k])
                    spot += gr->units[k];
            if (spot > 0) {
                char num[16];
                snprintf(num, sizeof num, "%d", spot);
                float bw = badge_r * 2.0f;
                Rectangle cap = {plaque.x + plaque.width - FS(1), plaque.y, bw, plaque.height};
                if (CheckCollisionRecs(cap, clip)) {
                    float cround = theme_is_gufeng() ? 0.20f : 0.5f;
                    DrawRectangleRounded(cap, cround, 8, mul_alpha(Fade(C_INK, 0.90f), ta));
                    DrawRectangleRoundedLinesEx(cap, cround, 8, 1.0f, mul_alpha(C_GOLD, ta));
                    text_center(num, cap, fsz * 0.92f, mul_alpha(C_GOLD, ta));
                }
            }
        }
    }

    /* 3. opening protection (R2.10): seconds left under the name plaque */
    if (engine_hq_protected(&g.s.world, m, &g.s.params, r) != NO_PLAYER) {
        int left = (g.s.params.hq_protect_ticks - g.s.world.tick + TICKS_PER_SEC - 1) / TICKS_PER_SEC;
        char tag[32];
        snprintf(tag, sizeof tag, "保護 %d 秒", left);
        Vector2 ts = text_size(tag, nfsz);
        float tw = ts.x + FS(10), th = ts.y + FS(3);
        Rectangle pill = {front.x - tw * 0.5f, plaque.y + plaque.height + FS(3), tw, th};
        if (CheckCollisionRecs(pill, clip)) {
            float tround = theme_is_gufeng() ? 0.2f : 0.4f;
            DrawRectangleRounded(pill, tround, 6, mul_alpha(Fade(C_INK, theme_is_gufeng() ? 0.88f : 0.80f), fa));
            DrawRectangleRoundedLinesEx(pill, tround, 6, 1.0f, mul_alpha(Fade(C_CYAN, 0.45f), fa));
            text_center(tag, pill, nfsz, mul_alpha(C_CYAN, fa));
        }
    }
}

static void draw_marches_hud(Rectangle clip)
{
    const World *w = &g.s.world;
    int mt = g.s.params.march_ticks > 0 ? g.s.params.march_ticks : 1;
    group_marches();
    for (int i = 0; i < MAX_MARCH; i++) {
        const March *mv = &w->march[i];
        if (grp_count[i] <= 0)
            continue;
        int dest = g.s.march_dest[i];
        bool known = dest >= 0 && dest < g.s.map.n;
        float left = (float)(mv->arrive_tick - w->tick) - g.frac;
        float p = fminf(1.0f, fmaxf(0.0f, 1.0f - left / (float)mt));
        int k = grp_slot[i];
        Vector3 pos = march_pos_3d(mv, dest, p, k, NULL);
        pos.y = 0.62f * base_rad_3d() / 0.56f;
        if (pos.y < 0.48f)
            pos.y = 0.48f;
        Vector2 sp;
        if (!project_3d_vis(pos, &sp, NULL))
            continue;
        Color pc = player_color(mv->player);
        char lab[24];
        snprintf(lab, sizeof lab, known ? "%d" : "%d?", grp_count[i]);
        float brad = FS(11);
        Rectangle mbox = {sp.x - brad - FS(2), sp.y - brad - FS(2), (brad + FS(2)) * 2.0f, (brad + FS(2)) * 2.0f};
        if (!CheckCollisionRecs(mbox, clip))
            continue;
        float ma = point_occluded_by_castle(pos, -1) ? 0.35f : 1.0f;
        DrawCircleV(sp, brad, mul_alpha(C_INK, ma));
        DrawRing(sp, brad - FS(1.2f), brad + FS(1.5f), -90, -90 + 360 * (1 - p), 20, mul_alpha(pc, ma));
        text_center(lab, (Rectangle){sp.x - brad, sp.y - brad, brad * 2, brad * 2}, FS(13), mul_alpha(C_TEXT, ma));

        if (mouse_in(clip) && CheckCollisionPointCircle(GetMousePosition(), sp, brad * 1.3f) && ui_live()) {
            char tipbuf[160], fr[REGION_NAME_LEN], de[REGION_NAME_LEN];
            gui_region_name(mv->from, fr);
            gui_region_name(dest, de);
            float secs = fmaxf(0.0f, left / (float)TICKS_PER_SEC);
            if (known)
                snprintf(tipbuf, sizeof tipbuf, "%s 行軍 %d 人：%s → %s，%.1f 秒後抵達", pname(mv->player),
                         mv->count, fr, de, secs);
            else
                snprintf(tipbuf, sizeof tipbuf,
                         "%s 的 %d 人離開 %s，約 %.1f 秒後抵達某個鄰城（目的地保密，斥候可揭曉）",
                         pname(mv->player), grp_count[i], fr, secs);
            tooltip_in(tipbuf, g.map);
            g.mouse_taken = true;
        }
    }
}

void map_draw(void)
{
    const Map *m = &g.s.map;
    if (m->n == 0)
        return;
    if (cam_drag_mode != 0)
        g.mouse_taken = true;

    /* 1. sand-table backdrop + 3D rendered texture */
    DrawRectangleRounded(g.map, theme_is_gufeng() ? 0.0f : 0.03f, 8,
                         theme_is_gufeng() ? C_BG : (Color){14, 11, 9, 255});
    if (map_rt.id != 0) {
        Rectangle src = {0, 0, (float)map_rt.texture.width, -(float)map_rt.texture.height};
        DrawTexturePro(map_rt.texture, src, g.map, (Vector2){0, 0}, 0.0f, WHITE);
    }
    draw_sand_texture(g.map, theme_is_gufeng() ? 0.22f : 0.12f);

    /* clip all 2D board HUD inside the ornate frame so close-up zoom never bleeds onto panels */
    Rectangle clip = rect_inset(g.map, FS(2.0f));
    BeginScissorMode((int)ceilf(clip.x), (int)ceilf(clip.y), (int)floorf(clip.width), (int)floorf(clip.height));

    /* 1.5. board shockwave rings & burst particles underneath castle HUD badges */
    fx_draw_board_under();

    /* 2. crisp 2D castle HUD badges & name plaques (back-to-front by camera depth) */
    int order[MAX_R];
    float depth[MAX_R];
    int nvis = 0;
    for (int r = 0; r < m->n; r++) {
        float d = 0.0f;
        if (!project_3d_vis(castle_pos_3d(r, 0.35f), NULL, &d))
            continue;
        order[nvis] = r;
        depth[r] = d;
        nvis++;
    }
    for (int i = 1; i < nvis; i++) {
        int key = order[i];
        float kd = depth[key];
        int j = i - 1;
        while (j >= 0 && depth[order[j]] < kd) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
    for (int i = 0; i < nvis; i++)
        draw_castle_hud(order[i], clip);

    /* 3. 2D selection / drag-to-send arrows & labels */
    int active_src = g.dragging && g.drag_src >= 0 ? g.drag_src : g.src;
    Color me_c = player_color(g.s.me);
    if (active_src >= 0 && !g.s.replay && !g.dragging && cell_in_front(active_src)) {
        Vector2 sc = cell_center(active_src);
        for (int o = 0; o < m->n; o++) {
            if (o != g.hover || !can_send_to(active_src, o) || !cell_in_front(o))
                continue;
            Vector2 oc = cell_center(o);
            int n = send_amount(active_src);
            int legs = route_arrow(active_src, o, FS(4), me_c);
            char lab[48];
            send_label(lab, sizeof lab, n, legs);
            float tw = legs > 1 ? FS(150) : FS(60);
            Rectangle t = {oc.x - tw / 2, oc.y - FS(12), tw, FS(24)};
            DrawRectangleRounded(t, 0.5f, 6, C_INK);
            DrawRectangleRoundedLinesEx(t, 0.5f, 6, 1.0f, C_GOLD);
            text_center(lab, t, FS(15), C_TEXT);
        }
    }
    if (g.dragging && g.drag_src >= 0 && !g.s.replay && cell_in_front(g.drag_src)) {
        Vector2 sc = cell_center(g.drag_src);
        Vector2 target = GetMousePosition();
        bool valid_target = g.hover >= 0 && can_send_to(g.drag_src, g.hover) && cell_in_front(g.hover);
        int legs = 1;
        if (valid_target) {
            target = cell_center(g.hover);
            legs = route_arrow(g.drag_src, g.hover, FS(4.5f), me_c);
        } else {
            arrow_2d(sc, target, FS(4.5f), Fade(me_c, 0.55f));
        }
        int n = send_amount(g.drag_src);
        if (n > 0) {
            Vector2 mid = {(sc.x + target.x) * 0.5f, (sc.y + target.y) * 0.5f};
            char lab[48];
            send_label(lab, sizeof lab, n, legs);
            float tw = legs > 1 ? FS(150) : FS(60);
            Rectangle t = {mid.x - tw / 2, mid.y - FS(12), tw, FS(24)};
            DrawRectangleRounded(t, 0.5f, 6, C_INK);
            DrawRectangleRoundedLinesEx(t, 0.5f, 6, 1.0f, C_GOLD);
            text_center(lab, t, FS(15), C_TEXT);
        }
    }

    /* 4. 2D march counters, and the rest of the way of our 遠征 orders */
    for (int i = 0; i < g.s.nroute && !g.s.replay; i++)
        route_arrow(g.s.route[i].at, g.s.route[i].dest, FS(2.5f), Fade(me_c, 0.6f));
    draw_marches_hud(clip);

    /* 5. subtle camera control hint in bottom-right corner */
    text_right("滾輪縮放 · 拖曳/中鍵轉角 · Shift+拖曳平移 · R 復位", g.map.x + g.map.width - FS(16),
               g.map.y + g.map.height - FS(26), FS(14), Fade(C_DIM, 0.7f));

    EndScissorMode();
    draw_ornate_frame(g.map, Fade(C_EDGE, 0.85f), Fade(C_GOLD, 0.28f));
}

void map_draw_hover_card(void)
{
    int r = g.hover;
    if (r < 0 || !ui_live() || g.mouse_taken || g.dragging)
        return;
    const Region *gr = &g.s.world.region[r];
    const Map *m = &g.s.map;
    bool vis = region_visible(r);
    char buf[512], rn[REGION_NAME_LEN];
    gui_region_name(r, rn);
    const char *type = m->type[r] == REGION_HQ ? "主城" : "中立城";
    int n = snprintf(buf, sizeof buf, "%s  %s", rn, type);
    if (m->type[r] == REGION_HQ && m->hq_of[r] >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "（%s 的主城）", pname(m->hq_of[r]));
    if (gr->owner >= 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n城主：%s", pname(gr->owner));
    else
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n城主：無（中立）");
    if (vis && gr->neutral_units > 0)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n中立守軍：%d 人", gr->neutral_units);
    bool any = false;
    for (int k = 0; k < g.s.n && n < (int)sizeof buf - 40; k++)
        if (gr->units[k] && (vis || g.v.spotlit[k])) {
            n += snprintf(buf + n, sizeof buf - (size_t)n, "%s%s ×%d", any ? "  " : "\n", pname(k),
                          gr->units[k]);
            any = true;
        }
    if (!vis)
        n += snprintf(buf + n, sizeof buf - (size_t)n, "\n（迷霧中：派兵靠近或派斥候查看）");
    (void)n;
    tooltip_in(buf, g.map);
}

/* Desk Buddy: an expressive neon-vector companion on pure-black AMOLED with
 * spring-physics facial animation, procedural ES8311 synth SFX, multi-sensor
 * touch/IMU/mic reactivity, and gamified 45m Focus / 5m Break reminders
 * (including Eye-Yoga orb tracker and Hydration Cheers mini-games). */
#include "app.h"
#include "assets/assets.h"
#include "port.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define W               466
#define H               466
#define CX              233
#define CY              233
#define RIM_R_IN        227
#define RIM_R_OUT       231
#define INTERIOR_R      222
#define TICK_MS         16      /* ~60 FPS target */

#define FOCUS_DEFAULT_S (45 * 60)
#define BREAK_DEFAULT_S (5 * 60)
#define OVERDUE_S2_S    60      /* 1 min overdue -> impatient + glass press */
#define OVERDUE_S3_S    180     /* 3 min overdue -> dramatic faint / protest */
#define EYE_YOGA_S      30.0f

#define MAX_PARTICLES   28
#define MAX_TRAIL       18

/* ── 2nd-order damped spring for organic facial motion ───────── */
typedef struct {
    float p;        /* current value */
    float v;        /* velocity */
    float t;        /* target */
    float k;        /* stiffness */
    float d;        /* damping */
} spring_t;

static void spr_init(spring_t *sp, float val, float k, float d)
{
    sp->p = val; sp->v = 0.0f; sp->t = val; sp->k = k; sp->d = d;
}

static void spr_step(spring_t *sp, float dt)
{
    float a = (sp->t - sp->p) * sp->k - sp->v * sp->d;
    sp->v += a * dt;
    sp->p += sp->v * dt;
}

typedef enum {
    MODE_FOCUS = 0,
    MODE_OVERDUE,
    MODE_BREAK,
    MODE_GAME_YOGA,
    MODE_GAME_HYDRATE,
} buddy_mode_t;

typedef enum {
    MOOD_IDLE = 0,
    MOOD_POKE,          /* tapped cheek -> annoyed squint */
    MOOD_PET,           /* slow swipe -> happy purr + hearts */
    MOOD_STARTLE,       /* clap or desk knock -> startled jump */
    MOOD_DIZZY,         /* shaken -> spiral dizzy eyes */
    MOOD_PANIC,         /* upside-down -> panicked flailing */
    MOOD_PERK,          /* gentle talking/humming -> attentive perk-up */
    MOOD_FLY,           /* chasing buzzing pixel-fly */
    MOOD_YAWN,          /* sleepy big yawn */
    MOOD_SLEEP,         /* nodding off with floating Zzzs */
    MOOD_CELEBRATE,     /* mini-game victory */
} buddy_mood_t;

typedef enum {
    PT_NONE = 0,
    PT_HEART,
    PT_ZZZ,
    PT_SWEAT,
    PT_SPARK,
    PT_BUBBLE,
    PT_CONFETTI,
} ptype_t;

typedef struct {
    ptype_t  type;
    float    x, y, vx, vy;
    float    life, max_life;
    float    size;
    uint8_t  r, g, b;
} particle_t;

typedef struct {
    int x0, y0, x1, y1;
    bool valid;
} rect_i_t;

/* All app runtime state lives in PSRAM (allocated on enter, freed on leave)
 * so permanent internal RAM (.bss) stays near zero. */
typedef struct {
    buddy_mode_t mode;
    buddy_mood_t mood;
    float        mood_t;        /* remaining seconds in current reactive mood */
    float        idle_quiet_t;  /* seconds since last interaction */
    float        t_total;       /* monotonic animation time (s) */
    uint32_t     last_tick_ms;
    uint32_t     rng;
    int          off_skip;      /* tick divider while screen is off */

    /* Smart break timer */
    float        timer_elapsed; /* seconds in FOCUS / OVERDUE / BREAK */
    bool         timer_paused;
    int          overdue_stage; /* 0=none, 1=0..1m, 2=1..3m, 3=3+m */
    float        overdue_sfx_cd;
    float        banner_pulse;
    int          poke_side;     /* -1 left cheek, +1 right cheek */

    /* Autonomous idle timers */
    float        blink_cd;
    float        blink_phase;   /* >0 while blinking */
    int          blink_doubles; /* remaining double-blinks */
    float        saccade_cd;
    float        saccade_x, saccade_y;
    float        fly_cd;
    float        fly_t;
    float        fly_x, fly_y;
    bool         fly_active;
    float        yawn_cd;
    float        zzz_cd;

    /* Spring-physics facial rig */
    spring_t     head_x, head_y, head_scale;
    spring_t     gaze_x, gaze_y;
    spring_t     open_l, open_r;
    spring_t     squash_l, squash_r;
    spring_t     brow_ly, brow_ry;
    spring_t     brow_la, brow_ra;
    spring_t     mouth_curve;   /* -1 frown .. +1 smile */
    spring_t     mouth_open;    /* 0 closed .. 1 wide open */
    spring_t     mouth_w;       /* half-width in px */
    spring_t     blush;         /* 0..1 */
    spring_t     glasses;       /* 0..1 reading glasses opacity */

    /* Neon color interpolation */
    float        col_r, col_g, col_b;
    float        tgt_r, tgt_g, tgt_b;

    /* Touch tracking (tap poke vs slow pet vs swipe) */
    bool         touch_down;
    int          t_x0, t_y0;
    int          t_lx, t_ly;
    float        t_travel;
    uint32_t     t_down_ms;
    bool         petting;
    float        pet_sfx_cd;
    float        pet_heart_cd;

    /* IMU sensor state */
    bool         imu_have_prev;
    float        prev_ax, prev_ay, prev_az;
    float        shake_energy;
    float        knock_cd;
    float        upside_t;
    float        panic_sfx_cd;
    float        grav_sx, grav_sy; /* smoothed screen-plane gravity */
    float        act_ax, act_ay, act_az;
    bool         act_set;

    /* Eye-Yoga 30s orb tracker */
    float        yoga_rem;
    float        yoga_phase;
    float        orb_x, orb_y;
    float        trail_x[MAX_TRAIL];
    float        trail_y[MAX_TRAIL];
    int          trail_n;

    /* Hydration Cheers mini-game */
    float        water_fill;    /* 0..100 */
    float        water_wave;
    int          last_glug_bucket;
    bool         sip_holding;
    float        hyd_g0x, hyd_g0y, hyd_g0z;
    bool         hyd_g0_set;
    float        celebrate_t;

    /* Particles */
    particle_t   pt[MAX_PARTICLES];

    /* Dirty rectangle tracking & rim cache */
    rect_i_t     prev_dirty;
    rect_i_t     cur_dirty;
    int          rim_last_deg;
    uint32_t     rim_last_col;
    bool         rim_force;

    /* Overlay menu visibility */
    bool         drawer_open;
    float        drawer_t;
    bool         picker_open;

    /* Cached HUD text to avoid redundant LVGL redraws */
    char         hud_prev[36];
    char         sub_prev[40];
} buddy_state_t;

/* Tiny static pointers only (< 64 bytes in .bss) */
static buddy_state_t *s;
static uint16_t      *s_fb_front;
static uint16_t      *s_fb_back;
static lv_obj_t      *s_root;
static lv_obj_t      *s_canvas;
static lv_obj_t      *s_hud_btn;
static lv_obj_t      *s_hud_lbl;
static lv_obj_t      *s_sub_lbl;
static lv_obj_t      *s_drawer;
static lv_obj_t      *s_picker;
static lv_obj_t      *s_back_btn;
static lv_timer_t    *s_timer;

static void close_picker(void);
static void open_picker(void);
static void set_drawer(bool open);
static void start_mode(buddy_mode_t m);
static void back_from_game_cb(void);

/* ── Utilities ───────────────────────────────────────────────── */
static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t rnd_u32(void)
{
    uint32_t x = s->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    s->rng = x;
    return x;
}

static float rnd_f(float lo, float hi)
{
    return lo + (float)(rnd_u32() & 0xFFFFu) * ((hi - lo) / 65535.0f);
}

static inline uint16_t pack565(int r, int g, int b)
{
    if (r > 255) r = 255; else if (r < 0) r = 0;
    if (g > 255) g = 255; else if (g < 0) g = 0;
    if (b > 255) b = 255; else if (b < 0) b = 0;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* Additive RGB565 neon pixel blend on pure-black AMOLED */
static inline void blend_add_px(uint16_t *fb, int x, int y, int r, int g, int b, int alpha)
{
    if ((unsigned)x >= W || (unsigned)y >= H || alpha <= 0) return;
    int idx = y * W + x;
    int ar = (r * alpha) >> 8;
    int ag = (g * alpha) >> 8;
    int ab = (b * alpha) >> 8;
    uint16_t dst = fb[idx];
    if (dst == 0) {
        fb[idx] = pack565(ar, ag, ab);
        return;
    }
    int dr = ((dst >> 11) & 0x1F) * 255 / 31;
    int dg = ((dst >> 5)  & 0x3F) * 255 / 63;
    int db = ( dst        & 0x1F) * 255 / 31;
    fb[idx] = pack565(dr + ar, dg + ag, db + ab);
}

static void dirty_add(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y1 >= H) y1 = H - 1;
    if (x0 > x1 || y0 > y1) return;
    if (!s->cur_dirty.valid) {
        s->cur_dirty.x0 = x0; s->cur_dirty.y0 = y0;
        s->cur_dirty.x1 = x1; s->cur_dirty.y1 = y1;
        s->cur_dirty.valid = true;
    } else {
        if (x0 < s->cur_dirty.x0) s->cur_dirty.x0 = x0;
        if (y0 < s->cur_dirty.y0) s->cur_dirty.y0 = y0;
        if (x1 > s->cur_dirty.x1) s->cur_dirty.x1 = x1;
        if (y1 > s->cur_dirty.y1) s->cur_dirty.y1 = y1;
    }
}

/* ── Procedural Neon Vector Drawing Primitives ───────────────── */

/* Glowing disc with soft halo (fast integer distance-squared approximation) */
static void draw_neon_disc(uint16_t *fb, float cx, float cy, float rad, float glow,
                           uint8_t r, uint8_t g, uint8_t b, float opa)
{
    if (opa <= 0.01f || rad <= 0.2f) return;
    float outer = rad + glow;
    int x0 = (int)floorf(cx - outer) - 1;
    int y0 = (int)floorf(cy - outer) - 1;
    int x1 = (int)ceilf(cx + outer) + 1;
    int y1 = (int)ceilf(cy + outer) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y1 >= H) y1 = H - 1;
    dirty_add(x0, y0, x1, y1);

    float r2_in = rad * rad;
    float r2_out = outer * outer;
    float inv_span = (r2_out > r2_in) ? (1.0f / (r2_out - r2_in)) : 1.0f;
    int max_a = (int)(opa * 255.0f);

    for (int y = y0; y <= y1; y++) {
        float dy = (float)y - cy;
        float dy2 = dy * dy;
        for (int x = x0; x <= x1; x++) {
            float dx = (float)x - cx;
            float d2 = dx * dx + dy2;
            if (d2 >= r2_out) continue;
            if (d2 <= r2_in) {
                blend_add_px(fb, x, y, r, g, b, max_a);
            } else {
                float f = 1.0f - (d2 - r2_in) * inv_span;
                int a = (int)(f * f * 0.55f * (float)max_a);
                if (a > 2) blend_add_px(fb, x, y, r, g, b, a);
            }
        }
    }
}

/* Soft radial cheek blush */
static void draw_radial_blush(uint16_t *fb, float cx, float cy, float rx, float ry,
                              uint8_t r, uint8_t g, uint8_t b, float opa)
{
    if (opa <= 0.02f) return;
    int x0 = (int)(cx - rx) - 1, y0 = (int)(cy - ry) - 1;
    int x1 = (int)(cx + rx) + 1, y1 = (int)(cy + ry) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y1 >= H) y1 = H - 1;
    dirty_add(x0, y0, x1, y1);

    float irx = 1.0f / rx, iry = 1.0f / ry;
    float ma = opa * 150.0f;
    for (int y = y0; y <= y1; y++) {
        float ny = ((float)y - cy) * iry;
        float ny2 = ny * ny;
        if (ny2 >= 1.0f) continue;
        for (int x = x0; x <= x1; x++) {
            float nx = ((float)x - cx) * irx;
            float d2 = nx * nx + ny2;
            if (d2 >= 1.0f) continue;
            float f = 1.0f - d2;
            int a = (int)(f * f * ma);
            if (a > 2) blend_add_px(fb, x, y, r, g, b, a);
        }
    }
}

/* Glowing neon line segment with round caps */
static void draw_neon_seg(uint16_t *fb, float ax, float ay, float bx, float by,
                          float thick, float glow, uint8_t r, uint8_t g, uint8_t b, float opa)
{
    if (opa <= 0.01f) return;
    float pad = thick + glow + 1.0f;
    int x0 = (int)floorf((ax < bx ? ax : bx) - pad);
    int y0 = (int)floorf((ay < by ? ay : by) - pad);
    int x1 = (int)ceilf((ax > bx ? ax : bx) + pad);
    int y1 = (int)ceilf((ay > by ? ay : by) + pad);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y1 >= H) y1 = H - 1;
    dirty_add(x0, y0, x1, y1);

    float vx = bx - ax, vy = by - ay;
    float len2 = vx * vx + vy * vy;
    float inv_len2 = (len2 > 1e-4f) ? (1.0f / len2) : 0.0f;
    float t2 = thick * thick;
    float o2 = (thick + glow) * (thick + glow);
    float inv_g = (o2 > t2) ? (1.0f / (o2 - t2)) : 1.0f;
    int max_a = (int)(opa * 255.0f);

    for (int y = y0; y <= y1; y++) {
        float py = (float)y - ay;
        for (int x = x0; x <= x1; x++) {
            float px = (float)x - ax;
            float h = (px * vx + py * vy) * inv_len2;
            if (h < 0.0f) h = 0.0f; else if (h > 1.0f) h = 1.0f;
            float dx = px - vx * h;
            float dy = py - vy * h;
            float d2 = dx * dx + dy * dy;
            if (d2 >= o2) continue;
            if (d2 <= t2) {
                blend_add_px(fb, x, y, r, g, b, max_a);
            } else {
                float f = 1.0f - (d2 - t2) * inv_g;
                int a = (int)(f * f * 0.55f * (float)max_a);
                if (a > 2) blend_add_px(fb, x, y, r, g, b, a);
            }
        }
    }
}

/* Quadratic Bezier neon stroke */
static void draw_neon_quad(uint16_t *fb, float x0, float y0, float cx, float cy,
                           float x1, float y1, int steps, float thick, float glow,
                           uint8_t r, uint8_t g, uint8_t b, float opa)
{
    float px = x0, py = y0;
    for (int i = 1; i <= steps; i++) {
        float u = (float)i / (float)steps;
        float inv = 1.0f - u;
        float nx = inv * inv * x0 + 2.0f * inv * u * cx + u * u * x1;
        float ny = inv * inv * y0 + 2.0f * inv * u * cy + u * u * y1;
        draw_neon_seg(fb, px, py, nx, ny, thick, glow, r, g, b, opa);
        px = nx; py = ny;
    }
}

/* Glowing rounded-box neon eye with smooth outer bloom + inner pupil & catchlight */
static void draw_neon_eye(uint16_t *fb, float cx, float cy, float hw, float hh,
                          float rad, float pup_x, float pup_y,
                          uint8_t r, uint8_t g, uint8_t b,
                          float lid_top, float lid_bot)
{
    if (hh < 3.0f) {
        /* Closed or squint line */
        draw_neon_seg(fb, cx - hw, cy, cx + hw, cy, 4.0f, 8.0f, r, g, b, 1.0f);
        return;
    }
    if (rad > hw) rad = hw;
    if (rad > hh) rad = hh;

    float glow = 10.0f;
    int x0 = (int)floorf(cx - hw - glow - 1);
    int y0 = (int)floorf(cy - hh - glow - 1);
    int x1 = (int)ceilf(cx + hw + glow + 1);
    int y1 = (int)ceilf(cy + hh + glow + 1);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y1 >= H) y1 = H - 1;
    dirty_add(x0, y0, x1, y1);

    float ihw = hw - rad;
    float ihh = hh - rad;
    float y_clip_top = (cy - hh) + lid_top * (hh * 2.0f);
    float y_clip_bot = (cy + hh) - lid_bot * (hh * 2.0f);

    /* Subtle dark pupil cutout + bright specular catchlight */
    float px_c = cx + pup_x;
    float py_c = cy + pup_y;
    float pup_r = fminf(hw, hh) * 0.34f;
    float pup_r2 = pup_r * pup_r;
    float gl_x = px_c - pup_r * 0.45f;
    float gl_y = py_c - pup_r * 0.45f;
    float gl_r2 = (pup_r * 0.38f) * (pup_r * 0.38f);

    for (int y = y0; y <= y1; y++) {
        float fy = (float)y;
        if (fy < y_clip_top - 4.0f || fy > y_clip_bot + 4.0f) continue;
        float qy = fabsf(fy - cy) - ihh;
        float my = qy > 0.0f ? qy : 0.0f;
        float my2 = my * my;
        for (int x = x0; x <= x1; x++) {
            float fx = (float)x;
            float qx = fabsf(fx - cx) - ihw;
            float mx = qx > 0.0f ? qx : 0.0f;
            float dist;
            if (mx > 0.0f || my > 0.0f) {
                dist = sqrtf(mx * mx + my2) - rad;
            } else {
                dist = (qx > qy ? qx : qy) - rad;
            }
            if (dist > glow) continue;

            float lid_a = 1.0f;
            if (fy < y_clip_top) lid_a = clampf(1.0f - (y_clip_top - fy) * 0.35f, 0.0f, 1.0f);
            if (fy > y_clip_bot) lid_a = fminf(lid_a, clampf(1.0f - (fy - y_clip_bot) * 0.35f, 0.0f, 1.0f));
            if (lid_a <= 0.02f) continue;

            if (dist <= 0.0f) {
                /* Inside eye capsule: bright neon core with subtle pupil depth */
                float pdx = fx - px_c, pdy = fy - py_c;
                float pd2 = pdx * pdx + pdy * pdy;
                float gdx = fx - gl_x, gdy = fy - gl_y;
                float gd2 = gdx * gdx + gdy * gdy;
                int cr = r, cg = g, cb = b;
                if (gd2 < gl_r2) {
                    /* Crisp white sparkle catchlight */
                    cr = 255; cg = 255; cb = 255;
                } else if (pd2 < pup_r2) {
                    /* Deep expressive pupil center */
                    cr = r / 5; cg = g / 5; cb = b / 5;
                } else {
                    /* Inner bright core gradient */
                    float edge = clampf(-dist / (rad * 0.6f + 1.0f), 0.0f, 1.0f);
                    cr = (int)(r + (255 - r) * edge * 0.35f);
                    cg = (int)(g + (255 - g) * edge * 0.35f);
                    cb = (int)(b + (255 - b) * edge * 0.35f);
                }
                blend_add_px(fb, x, y, cr, cg, cb, (int)(255.0f * lid_a));
            } else {
                float f = 1.0f - dist / glow;
                int a = (int)(f * f * 115.0f * lid_a);
                if (a > 2) blend_add_px(fb, x, y, r, g, b, a);
            }
        }
    }
}

/* Dizzy animated spiral eye */
static void draw_spiral_eye(uint16_t *fb, float cx, float cy, float max_r, float spin,
                            uint8_t r, uint8_t g, uint8_t b)
{
    float px = cx, py = cy;
    const int STEPS = 32;
    for (int i = 1; i <= STEPS; i++) {
        float u = (float)i / (float)STEPS;
        float ang = spin + u * 3.0f * (float)(2.0 * M_PI);
        float rr = u * max_r;
        float nx = cx + cosf(ang) * rr;
        float ny = cy + sinf(ang) * rr;
        draw_neon_seg(fb, px, py, nx, ny, 3.2f, 5.0f, r, g, b, 1.0f);
        px = nx; py = ny;
    }
}

/* Starry celebration eye */
static void draw_star_eye(uint16_t *fb, float cx, float cy, float rad, float rot,
                          uint8_t r, uint8_t g, uint8_t b)
{
    for (int k = 0; k < 4; k++) {
        float a = rot + (float)k * (float)(M_PI * 0.5);
        float dx = cosf(a) * rad, dy = sinf(a) * rad;
        draw_neon_seg(fb, cx - dx, cy - dy, cx + dx, cy + dy, 4.0f, 8.0f, r, g, b, 1.0f);
    }
    draw_neon_disc(fb, cx, cy, rad * 0.32f, 8.0f, 255, 255, 255, 1.0f);
}

/* Pixel reading glasses worn in Focus Mode */
static void draw_pixel_glasses(uint16_t *fb, float lx, float ly, float rx, float ry,
                               float opa, float glint_t)
{
    if (opa <= 0.04f) return;
    uint8_t gr = 175, gg = 245, gb = 255;
    float gw = 54.0f, gh = 42.0f;
    float centers[2][2] = { {lx, ly}, {rx, ry} };

    for (int i = 0; i < 2; i++) {
        float ex = centers[i][0], ey = centers[i][1];
        /* Crisp pixel-art notched rectangular frame */
        draw_neon_seg(fb, ex - gw + 6, ey - gh, ex + gw - 6, ey - gh, 3.2f, 5.0f, gr, gg, gb, opa);
        draw_neon_seg(fb, ex - gw + 6, ey + gh, ex + gw - 6, ey + gh, 3.2f, 5.0f, gr, gg, gb, opa);
        draw_neon_seg(fb, ex - gw, ey - gh + 6, ex - gw, ey + gh - 6, 3.2f, 5.0f, gr, gg, gb, opa);
        draw_neon_seg(fb, ex + gw, ey - gh + 6, ex + gw, ey + gh - 6, 3.2f, 5.0f, gr, gg, gb, opa);
        /* Pixel corner dots */
        draw_neon_disc(fb, ex - gw + 3, ey - gh + 3, 2.5f, 3.0f, gr, gg, gb, opa);
        draw_neon_disc(fb, ex + gw - 3, ey - gh + 3, 2.5f, 3.0f, gr, gg, gb, opa);
        draw_neon_disc(fb, ex - gw + 3, ey + gh - 3, 2.5f, 3.0f, gr, gg, gb, opa);
        draw_neon_disc(fb, ex + gw - 3, ey + gh - 3, 2.5f, 3.0f, gr, gg, gb, opa);

        /* Subtle periodic lens glint */
        float gl = fmodf(glint_t, 5.5f);
        if (gl < 0.7f) {
            float u = gl / 0.7f;
            float gx0 = ex - gw + 14.0f + u * (gw * 1.1f);
            float gy0 = ey - gh + 10.0f;
            draw_neon_seg(fb, gx0, gy0, gx0 - 16.0f, gy0 + 22.0f, 2.0f, 4.0f,
                          255, 255, 255, opa * 0.55f * sinf((float)M_PI * u));
        }
    }
    /* Nose bridge & temples */
    draw_neon_seg(fb, lx + gw, ly - 6.0f, rx - gw, ry - 6.0f, 3.2f, 5.0f, gr, gg, gb, opa);
    draw_neon_seg(fb, lx - gw, ly - 10.0f, lx - gw - 20.0f, ly - 16.0f, 2.6f, 4.0f, gr, gg, gb, opa * 0.75f);
    draw_neon_seg(fb, rx + gw, ry - 10.0f, rx + gw + 20.0f, ry - 16.0f, 2.6f, 4.0f, gr, gg, gb, opa * 0.75f);
}

/* Floating neon heart particle */
static void draw_heart(uint16_t *fb, float cx, float cy, float sz,
                       uint8_t r, uint8_t g, uint8_t b, float opa)
{
    float l = sz * 0.45f;
    draw_neon_disc(fb, cx - l, cy - l * 0.4f, l * 0.95f, 4.0f, r, g, b, opa);
    draw_neon_disc(fb, cx + l, cy - l * 0.4f, l * 0.95f, 4.0f, r, g, b, opa);
    draw_neon_seg(fb, cx - sz * 0.78f, cy, cx, cy + sz * 0.95f, l * 0.65f, 4.0f, r, g, b, opa);
    draw_neon_seg(fb, cx + sz * 0.78f, cy, cx, cy + sz * 0.95f, l * 0.65f, 4.0f, r, g, b, opa);
}

/* Floating neon Z glyph for sleepy nodding off */
static void draw_glyph_z(uint16_t *fb, float cx, float cy, float sz,
                         uint8_t r, uint8_t g, uint8_t b, float opa)
{
    float h = sz * 0.55f;
    draw_neon_seg(fb, cx - h, cy - h, cx + h, cy - h, 2.2f, 4.0f, r, g, b, opa);
    draw_neon_seg(fb, cx + h, cy - h, cx - h, cy + h, 2.2f, 4.0f, r, g, b, opa);
    draw_neon_seg(fb, cx - h, cy + h, cx + h, cy + h, 2.2f, 4.0f, r, g, b, opa);
}

/* Subtle thin circular progress arc along the 466x466 rim.
 * Drawn into BOTH front and back buffers only when its degree/color changes
 * so steady frames keep their dirty rect compact around the interior face. */
static void update_rim_arc(float frac, uint8_t r, uint8_t g, uint8_t b)
{
    int deg = (int)(clampf(frac, 0.0f, 1.0f) * 360.0f + 0.5f);
    uint32_t col_key = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (!s->rim_force && deg == s->rim_last_deg && col_key == s->rim_last_col) return;
    s->rim_last_deg = deg;
    s->rim_last_col = col_key;
    s->rim_force = false;

    /* Clear old rim ring [r=224..233] in both buffers and redraw thin arc */
    const int r_lo2 = 224 * 224;
    const int r_hi2 = 233 * 233;
    const int a_in2 = RIM_R_IN * RIM_R_IN;
    const int a_out2 = RIM_R_OUT * RIM_R_OUT;
    float max_rad = (float)deg * (float)(M_PI / 180.0);

    uint16_t track_c = pack565(r / 9, g / 9, b / 9);
    uint16_t fill_c  = pack565(r, g, b);
    uint16_t halo_c  = pack565(r / 3, g / 3, b / 3);

    for (int y = 0; y < H; y++) {
        int dy = y - CY;
        int dy2 = dy * dy;
        if (dy2 > r_hi2) continue;
        /* Only walk pixels near the circular rim */
        int x_outer = (int)sqrtf((float)(r_hi2 - dy2)) + 1;
        int x_inner = (dy2 < r_lo2) ? (int)sqrtf((float)(r_lo2 - dy2)) : 0;

        for (int side = -1; side <= 1; side += 2) {
            int xa = (side < 0) ? (CX - x_outer) : (CX + x_inner);
            int xb = (side < 0) ? (CX - x_inner) : (CX + x_outer);
            if (xa < 0) xa = 0;
            if (xb >= W) xb = W - 1;
            for (int x = xa; x <= xb; x++) {
                int dx = x - CX;
                int d2 = dx * dx + dy2;
                if (d2 < r_lo2 || d2 > r_hi2) continue;
                uint16_t px = 0;
                if (d2 >= a_in2 && d2 <= a_out2) {
                    /* Clockwise from 12 o'clock */
                    float ang = atan2f((float)dx, (float)(-dy));
                    if (ang < 0.0f) ang += (float)(2.0 * M_PI);
                    px = (ang <= max_rad && deg > 0) ? fill_c : track_c;
                } else if (d2 >= (RIM_R_IN - 2) * (RIM_R_IN - 2) && d2 < a_in2 && deg > 0) {
                    float ang = atan2f((float)dx, (float)(-dy));
                    if (ang < 0.0f) ang += (float)(2.0 * M_PI);
                    if (ang <= max_rad) px = halo_c;
                }
                int idx = y * W + x;
                s_fb_back[idx] = px;
                s_fb_front[idx] = px;
            }
        }
    }
    if (s_canvas && lv_obj_is_valid(s_canvas)) lv_obj_invalidate(s_canvas);
}

/* ── Particle System ─────────────────────────────────────────── */
static void spawn_particle(ptype_t type, float x, float y, float vx, float vy,
                           float life, float sz, uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (s->pt[i].type == PT_NONE) {
            s->pt[i] = (particle_t){
                .type = type, .x = x, .y = y, .vx = vx, .vy = vy,
                .life = life, .max_life = life, .size = sz,
                .r = r, .g = g, .b = b,
            };
            return;
        }
    }
}

static void step_and_draw_particles(uint16_t *fb, float dt)
{
    for (int i = 0; i < MAX_PARTICLES; i++) {
        particle_t *p = &s->pt[i];
        if (p->type == PT_NONE) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->type = PT_NONE; continue; }

        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (p->type == PT_CONFETTI) p->vy += 260.0f * dt;
        else if (p->type == PT_SWEAT) p->vy += 320.0f * dt;
        else if (p->type == PT_HEART || p->type == PT_ZZZ) p->x += sinf(s->t_total * 4.0f + (float)i) * 18.0f * dt;

        float u = p->life / p->max_life;
        float opa = u < 0.25f ? (u / 0.25f) : (u > 0.85f ? (1.0f - u) / 0.15f : 1.0f);

        /* Keep particles cleanly inside the interior circle so they never erase the rim arc */
        float dx = p->x - CX, dy = p->y - CY;
        if (dx * dx + dy * dy > (INTERIOR_R - 14) * (INTERIOR_R - 14)) continue;

        switch (p->type) {
            case PT_HEART:
                draw_heart(fb, p->x, p->y, p->size, p->r, p->g, p->b, opa);
                break;
            case PT_ZZZ:
                draw_glyph_z(fb, p->x, p->y, p->size * (1.25f - 0.35f * u), p->r, p->g, p->b, opa);
                break;
            case PT_SWEAT:
                draw_neon_disc(fb, p->x, p->y, p->size, 4.0f, p->r, p->g, p->b, opa);
                draw_neon_seg(fb, p->x, p->y - p->size * 1.4f, p->x, p->y, 1.5f, 3.0f, p->r, p->g, p->b, opa);
                break;
            case PT_SPARK:
            case PT_CONFETTI:
                draw_neon_disc(fb, p->x, p->y, p->size, 4.0f, p->r, p->g, p->b, opa);
                break;
            case PT_BUBBLE:
                draw_neon_disc(fb, p->x, p->y, p->size, 3.0f, p->r, p->g, p->b, opa * 0.7f);
                break;
            case PT_NONE:
                break;
        }
    }
}

/* ── Mood Transitions & Multi-Sensor Reactions ───────────────── */
static void set_mood(buddy_mood_t m, float dur_s, badge_sfx_t sfx)
{
    s->mood = m;
    s->mood_t = dur_s;
    if (m != MOOD_SLEEP && m != MOOD_YAWN && m != MOOD_IDLE) {
        s->idle_quiet_t = 0.0f;
    }
    if (sfx != SFX_NONE) port_sfx_play(sfx, 0);
}

static void trigger_startle(void)
{
    set_mood(MOOD_STARTLE, 1.35f, SFX_STARTLE);
    s->head_y.v -= 780.0f;      /* sudden upward startled jump impulse */
    s->head_scale.v += 2.2f;
    s->fly_active = false;
    for (int i = 0; i < 4; i++) {
        float ang = -0.6f - (float)i * 0.65f;
        spawn_particle(PT_SWEAT, CX + cosf(ang) * 90.0f, CY - 55.0f,
                       cosf(ang) * 95.0f, sinf(ang) * 110.0f - 40.0f,
                       0.65f, 4.5f, 110, 225, 255);
    }
}

static void trigger_poke(int tx)
{
    s->poke_side = (tx < CX) ? -1 : 1;
    set_mood(MOOD_POKE, 1.45f, SFX_CHIRP_ANNOYED);
    s->head_x.v += (float)(-s->poke_side) * 420.0f;
    s->head_scale.v -= 1.4f;
    s->fly_active = false;
}

static void trigger_perk(void)
{
    if (s->mood == MOOD_PANIC || s->mood == MOOD_DIZZY || s->mood == MOOD_PET) return;
    set_mood(MOOD_PERK, 1.8f, SFX_PERK);
    s->head_y.v -= 220.0f;
    s->saccade_x = 0.0f;
    s->saccade_y = -10.0f;
}

static void trigger_celebrate(void)
{
    set_mood(MOOD_CELEBRATE, 2.8f, SFX_CELEBRATE);
    s->celebrate_t = 2.8f;
    static const uint8_t COLS[5][3] = {
        {0, 245, 255}, {56, 255, 179}, {255, 215, 64},
        {255, 92, 168}, {175, 130, 255}
    };
    for (int i = 0; i < 18; i++) {
        float a = rnd_f(0.0f, (float)(2.0 * M_PI));
        float spd = rnd_f(80.0f, 210.0f);
        const uint8_t *c = COLS[i % 5];
        spawn_particle(PT_CONFETTI, CX + cosf(a) * 20.0f, CY - 10.0f,
                       cosf(a) * spd, sinf(a) * spd - 90.0f,
                       rnd_f(1.2f, 2.1f), rnd_f(3.5f, 5.5f), c[0], c[1], c[2]);
    }
}

/* ── Sensor Polling (IMU + ES7210 Mic) ───────────────────────── */
static void poll_sensors(float dt)
{
    /* 1) QMI8658 IMU: exact 1.75C screen mapping (screen_right=-ay, screen_down=-ax) */
    float ax = 0.0f, ay = 0.0f, az = 1000.0f;
    bool have = port_imu_accel3(&ax, &ay, &az);
    if (have) {
        /* Wake display on deliberate physical interaction */
        if (!s->act_set) {
            s->act_ax = ax; s->act_ay = ay; s->act_az = az; s->act_set = true;
        } else if (fabsf(ax - s->act_ax) + fabsf(ay - s->act_ay) + fabsf(az - s->act_az) > 120.0f) {
            s->act_ax = ax; s->act_ay = ay; s->act_az = az;
            lv_display_trigger_activity(NULL);
        }

        float sx = -ay;   /* +right on screen (mg) */
        float sy = -ax;   /* +down on screen (mg)  */
        s->grav_sx += (sx - s->grav_sx) * fminf(1.0f, dt * 10.0f);
        s->grav_sy += (sy - s->grav_sy) * fminf(1.0f, dt * 10.0f);

        if (s->imu_have_prev) {
            float dax = ax - s->prev_ax;
            float day = ay - s->prev_ay;
            float daz = az - s->prev_az;
            float jerk = sqrtf(dax * dax + day * day + daz * daz);

            /* Sustained shake accumulation -> Spiral Dizzy Eyes */
            if (jerk > 680.0f) {
                s->shake_energy += (jerk - 500.0f) * dt * 0.0045f;
            } else {
                s->shake_energy = fmaxf(0.0f, s->shake_energy - dt * 1.15f);
            }

            if (s->mode != MODE_GAME_YOGA && s->mode != MODE_GAME_HYDRATE) {
                if (s->shake_energy > 1.25f) {
                    s->shake_energy = 0.0f;
                    set_mood(MOOD_DIZZY, 3.6f, SFX_DIZZY);
                } else if (s->knock_cd <= 0.0f && fabsf(daz) > 520.0f &&
                           fabsf(dax) + fabsf(day) < 420.0f && s->shake_energy < 0.45f) {
                    /* Sharp isolated desk knock impulse -> Startled Jump */
                    s->knock_cd = 1.4f;
                    trigger_startle();
                }
            }
        }
        s->prev_ax = ax; s->prev_ay = ay; s->prev_az = az;
        s->imu_have_prev = true;

        /* Upside-down detection (screen_down < -650 mg) -> Panicked flailing */
        if (s->mode != MODE_GAME_YOGA && s->mode != MODE_GAME_HYDRATE) {
            if (sy < -650.0f) {
                s->upside_t += dt;
                if (s->upside_t > 0.28f) {
                    if (s->mood != MOOD_PANIC) {
                        set_mood(MOOD_PANIC, 0.5f, SFX_PANIC);
                        s->panic_sfx_cd = 0.85f;
                    } else {
                        s->mood_t = 0.45f;
                        s->panic_sfx_cd -= dt;
                        if (s->panic_sfx_cd <= 0.0f) {
                            port_sfx_play(SFX_PANIC, 0);
                            s->panic_sfx_cd = 0.95f;
                        }
                    }
                }
            } else {
                s->upside_t = 0.0f;
                if (s->mood == MOOD_PANIC) set_mood(MOOD_IDLE, 0.0f, SFX_CHIRP_HAPPY);
            }
        }

        /* Hydration Cheers sip-tilt detection */
        if (s->mode == MODE_GAME_HYDRATE && s->water_fill < 100.0f) {
            if (!s->hyd_g0_set) {
                s->hyd_g0x = ax; s->hyd_g0y = ay; s->hyd_g0z = az;
                s->hyd_g0_set = true;
            }
            float mag0 = sqrtf(s->hyd_g0x * s->hyd_g0x + s->hyd_g0y * s->hyd_g0y + s->hyd_g0z * s->hyd_g0z);
            float mag1 = sqrtf(ax * ax + ay * ay + az * az);
            float cos_a = 1.0f;
            if (mag0 > 200.0f && mag1 > 200.0f) {
                cos_a = (ax * s->hyd_g0x + ay * s->hyd_g0y + az * s->hyd_g0z) / (mag0 * mag1);
            }
            /* Tilting sideways >25 deg, tipping face down/back like a mug, or >32 deg from start */
            bool sipping = (fabsf(sx) > 420.0f) || (az < -320.0f) || (cos_a < 0.84f);
            if (sipping) s->sip_holding = true;
            else if (!s->touch_down) s->sip_holding = false;
        }
    }

    if (s->knock_cd > 0.0f) s->knock_cd -= dt;

    /* 2) ES7210 Ambient Mic: clap startle & gentle talking/humming perk-up */
    port_mic_info_t mic;
    if (port_mic_poll(&mic) && s->mode != MODE_GAME_YOGA && s->mode != MODE_GAME_HYDRATE) {
        if (mic.clap) {
            lv_display_trigger_activity(NULL);
            trigger_startle();
        } else if (mic.voice) {
            lv_display_trigger_activity(NULL);
            trigger_perk();
        }
    }
}

/* ── Smart Break Timer & Escalating Alerts ───────────────────── */
static void step_break_timer(float dt)
{
    if (s->mode == MODE_GAME_YOGA) {
        s->yoga_rem -= dt;
        s->yoga_phase += dt;
        /* Smooth multi-pattern Eye-Yoga trajectory: figure-8 -> rim circle -> diagonals */
        float u = s->yoga_phase;
        float tx, ty;
        if (s->yoga_rem > 20.0f) {
            /* Horizontal figure-8 (lemniscate) */
            float a = u * 1.15f;
            tx = CX + sinf(a) * 160.0f;
            ty = CY + sinf(a * 2.0f) * 85.0f;
        } else if (s->yoga_rem > 10.0f) {
            /* Wide circular rim orbit */
            float a = u * 1.35f;
            tx = CX + cosf(a) * 158.0f;
            ty = CY + sinf(a) * 158.0f;
        } else {
            /* Slow soothing diagonal figure-8 */
            float a = u * 1.25f;
            tx = CX + cosf(a) * 145.0f;
            ty = CY + sinf(a * 2.0f + 0.7f) * 125.0f;
        }
        s->orb_x = tx; s->orb_y = ty;

        /* Push into comet trail */
        for (int i = MAX_TRAIL - 1; i > 0; i--) {
            s->trail_x[i] = s->trail_x[i - 1];
            s->trail_y[i] = s->trail_y[i - 1];
        }
        s->trail_x[0] = tx; s->trail_y[0] = ty;
        if (s->trail_n < MAX_TRAIL) s->trail_n++;

        if (s->yoga_rem <= 0.0f) {
            start_mode(MODE_BREAK);
            trigger_celebrate();
        }
        return;
    }

    if (s->mode == MODE_GAME_HYDRATE) {
        s->water_wave += dt * 4.2f;
        if (s->water_fill < 100.0f && s->sip_holding) {
            s->water_fill = fminf(100.0f, s->water_fill + dt * 29.0f);
            int bucket = (int)(s->water_fill / 14.0f);
            if (bucket != s->last_glug_bucket) {
                s->last_glug_bucket = bucket;
                port_sfx_play(SFX_SIP_GLUG, (int)s->water_fill);
            }
            if (rnd_f(0.0f, 1.0f) < dt * 16.0f) {
                float wy = (float)H - (s->water_fill * 0.01f) * 350.0f - 45.0f;
                spawn_particle(PT_BUBBLE, CX + rnd_f(-110.0f, 110.0f), wy + rnd_f(10.0f, 55.0f),
                               rnd_f(-15.0f, 15.0f), rnd_f(-95.0f, -45.0f),
                               rnd_f(0.5f, 1.1f), rnd_f(3.0f, 6.0f), 140, 245, 255);
            }
            if (s->water_fill >= 100.0f) {
                trigger_celebrate();
            }
        } else if (s->water_fill >= 100.0f) {
            s->celebrate_t -= dt;
            if (s->celebrate_t <= 0.0f) {
                start_mode(MODE_BREAK);
            }
        }
        return;
    }

    if (s->timer_paused) return;
    s->timer_elapsed += dt;

    if (s->mode == MODE_FOCUS) {
        if (s->timer_elapsed >= (float)FOCUS_DEFAULT_S) {
            s->mode = MODE_OVERDUE;
            s->timer_elapsed = 0.0f;
            s->overdue_stage = 1;
            s->overdue_sfx_cd = 0.0f;
            s->idle_quiet_t = 0.0f;
            if (s->mood == MOOD_SLEEP) s->mood = MOOD_IDLE;
            launcher_screen_on();
            port_sfx_play(SFX_CHIME_BREAK, 0);
            s->head_y.v -= 420.0f;
        }
    } else if (s->mode == MODE_OVERDUE) {
        int prev_stage = s->overdue_stage;
        if (s->timer_elapsed >= (float)OVERDUE_S3_S) s->overdue_stage = 3;
        else if (s->timer_elapsed >= (float)OVERDUE_S2_S) s->overdue_stage = 2;
        else s->overdue_stage = 1;

        s->banner_pulse += dt;
        s->overdue_sfx_cd -= dt;
        if (s->overdue_stage != prev_stage) {
            s->overdue_sfx_cd = 0.0f;
            if (s->overdue_stage == 2) port_sfx_play(SFX_SIGH, 0);
            else if (s->overdue_stage == 3) port_sfx_play(SFX_FAINT, 0);
        } else if (s->overdue_sfx_cd <= 0.0f) {
            if (s->overdue_stage == 1) {
                port_sfx_play(SFX_CHIME_BREAK, 0);
                s->head_y.v -= 350.0f;
                s->overdue_sfx_cd = 12.0f;
            } else if (s->overdue_stage == 2) {
                port_sfx_play((rnd_u32() & 1) ? SFX_SIGH : SFX_GRUMPY, 0);
                s->overdue_sfx_cd = 9.0f;
            } else {
                port_sfx_play((rnd_u32() & 1) ? SFX_FAINT : SFX_GRUMPY, 0);
                s->overdue_sfx_cd = 11.0f;
            }
        }
    } else if (s->mode == MODE_BREAK) {
        if (s->timer_elapsed >= (float)BREAK_DEFAULT_S) {
            start_mode(MODE_FOCUS);
            port_sfx_play(SFX_CHIRP_HAPPY, 0);
        }
    }
}

/* ── Autonomous Organic Idle Life & Spring Targets ───────────── */
static void step_face_physics(float dt)
{
    s->t_total += dt;

    /* Decay active reactive mood */
    if (s->mood != MOOD_IDLE && s->mood != MOOD_SLEEP && s->mood != MOOD_PANIC && !s->petting) {
        s->mood_t -= dt;
        if (s->mood_t <= 0.0f) s->mood = MOOD_IDLE;
    }

    /* Petting sustains happy purr + floating hearts */
    if (s->petting) {
        s->mood = MOOD_PET;
        s->mood_t = 0.45f;
        s->idle_quiet_t = 0.0f;
        s->pet_sfx_cd -= dt;
        if (s->pet_sfx_cd <= 0.0f) {
            port_sfx_play(SFX_PURR, 0);
            s->pet_sfx_cd = 0.62f;
        }
        s->pet_heart_cd -= dt;
        if (s->pet_heart_cd <= 0.0f) {
            spawn_particle(PT_HEART, (float)s->t_lx + rnd_f(-22.0f, 22.0f),
                           (float)s->t_ly - 14.0f, rnd_f(-18.0f, 18.0f), rnd_f(-85.0f, -52.0f),
                           1.15f, rnd_f(9.0f, 14.0f), 255, 95, 175);
            s->pet_heart_cd = 0.22f;
        }
    }

    /* Organic idle life when calm (Focus or Break, not overdue/mini-game) */
    bool calm_idle = (s->mode == MODE_FOCUS || s->mode == MODE_BREAK) &&
                     (s->mood == MOOD_IDLE || s->mood == MOOD_FLY ||
                      s->mood == MOOD_YAWN || s->mood == MOOD_SLEEP);
    if (calm_idle) {
        s->idle_quiet_t += dt;

        /* Randomized blinks & occasional double-blinks */
        if (s->blink_phase > 0.0f) {
            s->blink_phase -= dt;
            if (s->blink_phase <= 0.0f && s->blink_doubles > 0) {
                s->blink_doubles--;
                s->blink_phase = 0.14f;
            }
        } else {
            s->blink_cd -= dt;
            if (s->blink_cd <= 0.0f) {
                s->blink_phase = 0.14f;
                s->blink_doubles = (rnd_f(0.0f, 1.0f) < 0.24f) ? 1 : 0;
                s->blink_cd = rnd_f(2.2f, 5.8f);
            }
        }

        /* Eye darting saccades */
        s->saccade_cd -= dt;
        if (s->saccade_cd <= 0.0f) {
            if (rnd_f(0.0f, 1.0f) < 0.45f) {
                s->saccade_x = 0.0f; s->saccade_y = 0.0f;
            } else {
                s->saccade_x = rnd_f(-24.0f, 24.0f);
                s->saccade_y = rnd_f(-14.0f, 14.0f);
            }
            s->saccade_cd = rnd_f(1.4f, 4.2f);
        }

        /* Pixel-fly chase event */
        if (s->fly_active) {
            s->fly_t += dt;
            float u = s->fly_t;
            s->fly_x = CX + sinf(u * 2.1f) * 145.0f + cosf(u * 5.3f) * 18.0f;
            s->fly_y = CY - 35.0f + sinf(u * 3.4f) * 78.0f;
            if (s->fly_t > 5.8f) {
                s->fly_active = false;
                if (s->mood == MOOD_FLY) s->mood = MOOD_IDLE;
            }
        } else if (s->mood == MOOD_IDLE && s->idle_quiet_t < 28.0f) {
            s->fly_cd -= dt;
            if (s->fly_cd <= 0.0f) {
                s->fly_active = true;
                s->fly_t = 0.0f;
                s->mood = MOOD_FLY;
                s->mood_t = 6.0f;
                s->fly_cd = rnd_f(16.0f, 30.0f);
                port_sfx_play(SFX_PERK, 0);
            }
        }

        /* Periodic yawning */
        if (s->mood == MOOD_IDLE) {
            s->yawn_cd -= dt;
            if (s->yawn_cd <= 0.0f) {
                set_mood(MOOD_YAWN, 2.3f, SFX_YAWN);
                s->yawn_cd = rnd_f(22.0f, 42.0f);
            }
        }

        /* Nodding off with floating Zzzs after quiet idle */
        if (s->mood == MOOD_IDLE && s->idle_quiet_t > 38.0f) {
            s->mood = MOOD_SLEEP;
            s->zzz_cd = 0.3f;
        }
        if (s->mood == MOOD_SLEEP) {
            s->zzz_cd -= dt;
            if (s->zzz_cd <= 0.0f) {
                spawn_particle(PT_ZZZ, CX + 72.0f + rnd_f(-10.0f, 10.0f), CY - 58.0f,
                               rnd_f(14.0f, 26.0f), rnd_f(-48.0f, -34.0f),
                               2.2f, rnd_f(14.0f, 20.0f), 155, 130, 255);
                s->zzz_cd = 1.05f;
            }
        }
    }

    /* ── Compute spring targets from mode + mood ──────────────── */
    float breath = sinf(s->t_total * 2.2f) * 5.0f;
    s->head_x.t = 0.0f;
    s->head_y.t = breath;
    s->head_scale.t = 1.0f;

    /* Pupils roll with gravity when tilted + saccades */
    float gx_off = clampf(s->grav_sx * 0.022f, -22.0f, 22.0f);
    float gy_off = clampf((s->grav_sy - 900.0f) * 0.015f, -14.0f, 14.0f);
    s->gaze_x.t = s->saccade_x + gx_off;
    s->gaze_y.t = s->saccade_y + gy_off;

    s->open_l.t = 1.0f;
    s->open_r.t = 1.0f;
    s->squash_l.t = 1.0f;
    s->squash_r.t = 1.0f;
    s->brow_ly.t = 0.0f;
    s->brow_ry.t = 0.0f;
    s->brow_la.t = 0.0f;
    s->brow_ra.t = 0.0f;
    s->mouth_curve.t = 0.65f;
    s->mouth_open.t = 0.0f;
    s->mouth_w.t = 32.0f;
    s->blush.t = 0.25f;
    s->glasses.t = (s->mode == MODE_FOCUS) ? 1.0f : 0.0f;

    /* Default neon palette: electric cyan in Focus, mint green in Break */
    if (s->mode == MODE_BREAK) {
        s->tgt_r = 56.0f; s->tgt_g = 255.0f; s->tgt_b = 185.0f;
    } else {
        s->tgt_r = 0.0f; s->tgt_g = 242.0f; s->tgt_b = 255.0f;
    }

    /* Blink closure */
    if (s->blink_phase > 0.0f && s->mood != MOOD_SLEEP && s->mood != MOOD_DIZZY && s->mood != MOOD_PANIC) {
        s->open_l.t = 0.04f;
        s->open_r.t = 0.04f;
    }

    /* Overdue escalation overrides */
    if (s->mode == MODE_OVERDUE) {
        s->glasses.t = 0.0f;
        if (s->overdue_stage == 1) {
            /* 0-1 min: Happy bounce + warm amber glow */
            s->tgt_r = 255.0f; s->tgt_g = 200.0f; s->tgt_b = 55.0f;
            s->head_y.t = -fabsf(sinf(s->t_total * 5.2f)) * 22.0f;
            s->mouth_curve.t = 1.0f;
            s->mouth_open.t = 0.35f;
            s->blush.t = 0.55f;
        } else if (s->overdue_stage == 2) {
            /* 1-3 min: Pressing face against the glass + grumpy brows + foot tap */
            s->tgt_r = 255.0f; s->tgt_g = 115.0f; s->tgt_b = 45.0f;
            bool press = fmodf(s->t_total, 5.0f) < 2.8f;
            s->head_scale.t = press ? 1.24f : 1.04f;
            s->head_y.t = press ? 8.0f : (sinf(s->t_total * 8.0f) * 3.0f);
            s->open_l.t = 0.62f; s->open_r.t = 0.62f;
            s->brow_la.t = 0.36f; s->brow_ra.t = -0.36f;
            s->brow_ly.t = 10.0f; s->brow_ry.t = 10.0f;
            s->mouth_curve.t = -0.75f;
            s->mouth_w.t = 38.0f;
            s->blush.t = 0.45f;
        } else {
            /* 3+ min: Dramatic faint alternating with protest sign */
            s->tgt_r = 255.0f; s->tgt_g = 52.0f; s->tgt_b = 102.0f;
            bool protest = fmodf(s->t_total, 7.0f) > 3.5f;
            if (protest) {
                s->head_y.t = -32.0f + sinf(s->t_total * 6.0f) * 4.0f;
                s->brow_la.t = 0.42f; s->brow_ra.t = -0.42f;
                s->mouth_curve.t = -0.85f;
                s->mouth_open.t = 0.25f;
            } else {
                /* Dramatic faint slumped down */
                s->head_y.t = 42.0f;
                s->head_x.t = 14.0f;
                s->mouth_curve.t = -0.4f;
                s->mouth_open.t = 0.45f;
                s->blush.t = 0.1f;
            }
        }
    }

    /* Mini-game overrides */
    if (s->mode == MODE_GAME_YOGA) {
        s->glasses.t = 0.0f;
        s->tgt_r = 75.0f; s->tgt_g = 245.0f; s->tgt_b = 225.0f;
        s->gaze_x.t = clampf((s->orb_x - CX) * 0.22f, -34.0f, 34.0f);
        s->gaze_y.t = clampf((s->orb_y - CY) * 0.22f, -24.0f, 24.0f);
        s->head_x.t = clampf((s->orb_x - CX) * 0.08f, -14.0f, 14.0f);
        s->head_y.t = clampf((s->orb_y - CY) * 0.08f, -12.0f, 12.0f);
        s->mouth_curve.t = 0.45f;
    } else if (s->mode == MODE_GAME_HYDRATE) {
        s->glasses.t = 0.0f;
        s->tgt_r = 45.0f; s->tgt_g = 225.0f; s->tgt_b = 255.0f;
        s->head_y.t = -54.0f + sinf(s->t_total * 3.5f) * 5.0f;
        s->head_scale.t = 0.78f;
        s->mouth_curve.t = s->sip_holding ? 0.95f : 0.6f;
        s->mouth_open.t = s->sip_holding ? 0.55f : 0.1f;
        s->blush.t = 0.5f;
    }

    /* Reactive mood overrides (highest priority for instant feedback!) */
    switch (s->mood) {
        case MOOD_POKE:
            s->tgt_r = 255.0f; s->tgt_g = 82.0f; s->tgt_b = 128.0f;
            s->open_l.t = (s->poke_side < 0) ? 0.16f : 0.48f;
            s->open_r.t = (s->poke_side > 0) ? 0.16f : 0.48f;
            s->brow_la.t = 0.42f; s->brow_ra.t = -0.42f;
            s->brow_ly.t = 10.0f; s->brow_ry.t = 10.0f;
            s->mouth_curve.t = -0.8f;
            s->mouth_w.t = 26.0f;
            s->blush.t = 0.95f;
            break;
        case MOOD_PET:
            s->tgt_r = 80.0f; s->tgt_g = 255.0f; s->tgt_b = 195.0f;
            s->head_y.t = sinf(s->t_total * 6.0f) * 4.0f;
            s->brow_ly.t = -8.0f; s->brow_ry.t = -8.0f;
            s->mouth_curve.t = 1.0f;
            s->mouth_w.t = 38.0f;
            s->blush.t = 1.0f;
            break;
        case MOOD_STARTLE:
            s->tgt_r = 255.0f; s->tgt_g = 235.0f; s->tgt_b = 90.0f;
            s->squash_l.t = 1.22f; s->squash_r.t = 1.22f;
            s->brow_ly.t = -20.0f; s->brow_ry.t = -20.0f;
            s->brow_la.t = -0.25f; s->brow_ra.t = 0.25f;
            s->mouth_open.t = 0.85f;
            s->mouth_curve.t = -0.2f;
            s->mouth_w.t = 22.0f;
            break;
        case MOOD_DIZZY:
            s->tgt_r = 190.0f; s->tgt_g = 120.0f; s->tgt_b = 255.0f;
            s->head_x.t = sinf(s->t_total * 7.5f) * 18.0f;
            s->head_y.t = cosf(s->t_total * 6.0f) * 10.0f;
            s->mouth_curve.t = -0.35f;
            s->mouth_open.t = 0.35f;
            break;
        case MOOD_PANIC:
            s->tgt_r = 255.0f; s->tgt_g = 68.0f; s->tgt_b = 92.0f;
            s->head_x.t = sinf(s->t_total * 24.0f) * 16.0f;
            s->head_y.t = cosf(s->t_total * 19.0f) * 12.0f;
            s->gaze_x.t = sinf(s->t_total * 14.0f) * 20.0f;
            s->gaze_y.t = -14.0f;
            s->squash_l.t = 1.18f; s->squash_r.t = 1.18f;
            s->brow_ly.t = -18.0f; s->brow_ry.t = -18.0f;
            s->brow_la.t = -0.38f; s->brow_ra.t = 0.38f;
            s->mouth_open.t = 0.92f;
            s->mouth_w.t = 34.0f;
            if (rnd_f(0.0f, 1.0f) < dt * 10.0f) {
                spawn_particle(PT_SWEAT, CX + rnd_f(-110.0f, 110.0f), CY + rnd_f(-60.0f, 20.0f),
                               rnd_f(-90.0f, 90.0f), rnd_f(-120.0f, -40.0f),
                               0.55f, 4.0f, 120, 220, 255);
            }
            break;
        case MOOD_PERK:
            s->tgt_r = 70.0f; s->tgt_g = 255.0f; s->tgt_b = 240.0f;
            s->squash_l.t = 1.14f; s->squash_r.t = 1.14f;
            s->brow_ly.t = -12.0f; s->brow_ry.t = -12.0f;
            s->mouth_curve.t = 0.9f;
            s->mouth_open.t = 0.2f;
            s->blush.t = 0.6f;
            break;
        case MOOD_FLY:
            if (s->fly_active) {
                s->gaze_x.t = clampf((s->fly_x - CX) * 0.24f, -32.0f, 32.0f);
                s->gaze_y.t = clampf((s->fly_y - CY) * 0.24f, -22.0f, 22.0f);
                s->brow_ly.t = -8.0f; s->brow_ry.t = -4.0f;
                s->mouth_curve.t = 0.3f;
                s->mouth_open.t = 0.15f;
            }
            break;
        case MOOD_YAWN: {
            float hump = sinf(clampf((2.3f - s->mood_t) / 2.3f, 0.0f, 1.0f) * (float)M_PI);
            s->open_l.t = 1.0f - 0.78f * hump;
            s->open_r.t = 1.0f - 0.78f * hump;
            s->head_y.t = -12.0f * hump;
            s->mouth_open.t = 0.95f * hump;
            s->mouth_w.t = 22.0f;
            s->blush.t = 0.55f * hump;
            break;
        }
        case MOOD_SLEEP:
            s->tgt_r = 145.0f; s->tgt_g = 125.0f; s->tgt_b = 255.0f;
            s->open_l.t = 0.05f; s->open_r.t = 0.05f;
            s->head_y.t = 18.0f + sinf(s->t_total * 1.1f) * 9.0f;
            s->brow_ly.t = 6.0f; s->brow_ry.t = 6.0f;
            s->mouth_curve.t = 0.15f;
            s->mouth_open.t = 0.12f + 0.08f * sinf(s->t_total * 1.1f);
            s->mouth_w.t = 16.0f;
            s->blush.t = 0.35f;
            break;
        case MOOD_CELEBRATE:
            s->tgt_r = 64.0f; s->tgt_g = 255.0f; s->tgt_b = 190.0f;
            s->head_y.t = -fabsf(sinf(s->t_total * 7.0f)) * 20.0f;
            s->mouth_curve.t = 1.0f;
            s->mouth_open.t = 0.55f;
            s->blush.t = 0.9f;
            break;
        case MOOD_IDLE:
            break;
    }

    /* Step all springs */
    spr_step(&s->head_x, dt);
    spr_step(&s->head_y, dt);
    spr_step(&s->head_scale, dt);
    spr_step(&s->gaze_x, dt);
    spr_step(&s->gaze_y, dt);
    spr_step(&s->open_l, dt);
    spr_step(&s->open_r, dt);
    spr_step(&s->squash_l, dt);
    spr_step(&s->squash_r, dt);
    spr_step(&s->brow_ly, dt);
    spr_step(&s->brow_ry, dt);
    spr_step(&s->brow_la, dt);
    spr_step(&s->brow_ra, dt);
    spr_step(&s->mouth_curve, dt);
    spr_step(&s->mouth_open, dt);
    spr_step(&s->mouth_w, dt);
    spr_step(&s->blush, dt);
    spr_step(&s->glasses, dt);

    /* Smooth neon color interpolation */
    float cf = fminf(1.0f, dt * 6.0f);
    s->col_r += (s->tgt_r - s->col_r) * cf;
    s->col_g += (s->tgt_g - s->col_g) * cf;
    s->col_b += (s->tgt_b - s->col_b) * cf;
}

/* ── Frame Renderer (PSRAM Backbuffer -> Dirty Blit to Front) ── */
static void clear_interior_rect(uint16_t *fb, const rect_i_t *rc)
{
    if (!rc->valid) return;
    const int lim2 = INTERIOR_R * INTERIOR_R;
    for (int y = rc->y0; y <= rc->y1; y++) {
        int dy = y - CY;
        int dy2 = dy * dy;
        if (dy2 >= lim2) continue;
        int span = (int)sqrtf((float)(lim2 - dy2));
        int xa = rc->x0 < (CX - span) ? (CX - span) : rc->x0;
        int xb = rc->x1 > (CX + span) ? (CX + span) : rc->x1;
        if (xa <= xb) {
            memset(fb + y * W + xa, 0, (size_t)(xb - xa + 1) * sizeof(uint16_t));
        }
    }
}

static void render_frame(float dt)
{
    if (!s_fb_back || !s_fb_front || !s_canvas) return;

    /* 1) Update subtle circular rim progress arc when quantized angle/color changed */
    float rim_frac = 0.0f;
    uint8_t nr = (uint8_t)clampf(s->col_r, 0.0f, 255.0f);
    uint8_t ng = (uint8_t)clampf(s->col_g, 0.0f, 255.0f);
    uint8_t nb = (uint8_t)clampf(s->col_b, 0.0f, 255.0f);

    if (s->mode == MODE_FOCUS) {
        rim_frac = clampf(s->timer_elapsed / (float)FOCUS_DEFAULT_S, 0.0f, 1.0f);
        update_rim_arc(rim_frac, 0, 215, 255);
    } else if (s->mode == MODE_BREAK) {
        rim_frac = 1.0f - clampf(s->timer_elapsed / (float)BREAK_DEFAULT_S, 0.0f, 1.0f);
        update_rim_arc(rim_frac, 56, 255, 175);
    } else if (s->mode == MODE_OVERDUE) {
        update_rim_arc(1.0f, nr, ng, nb);
    } else if (s->mode == MODE_GAME_YOGA) {
        rim_frac = clampf(s->yoga_rem / EYE_YOGA_S, 0.0f, 1.0f);
        update_rim_arc(rim_frac, 80, 255, 225);
    } else if (s->mode == MODE_GAME_HYDRATE) {
        rim_frac = clampf(s->water_fill / 100.0f, 0.0f, 1.0f);
        update_rim_arc(rim_frac, 40, 215, 255);
    }

    /* 2) Clear previous frame's interior dirty rect in PSRAM back buffer */
    clear_interior_rect(s_fb_back, &s->prev_dirty);
    s->cur_dirty.valid = false;

    /* 3) Hydration Cheers water glass layer (behind face) */
    if (s->mode == MODE_GAME_HYDRATE) {
        float fill_h = clampf(s->water_fill / 100.0f, 0.0f, 1.0f) * 330.0f;
        float base_y = (float)(CY + 165) - fill_h;
        float tilt_slope = clampf(s->grav_sx * 0.00035f, -0.35f, 0.35f);
        int wy0 = (int)base_y - 45;
        if (wy0 < 30) wy0 = 30;
        int wy1 = CY + 195;
        if (wy1 >= H - 20) wy1 = H - 20;
        dirty_add(30, wy0, W - 30, wy1);

        const int cup_r2 = 196 * 196;
        for (int x = 36; x < W - 36; x += 2) {
            float dx = (float)(x - CX);
            float wave = sinf(dx * 0.032f + s->water_wave) * 7.0f +
                         cosf(dx * 0.055f - s->water_wave * 1.4f) * 3.5f;
            int surf_y = (int)(base_y + dx * tilt_slope + wave);
            if (surf_y < wy0) surf_y = wy0;
            if (surf_y > wy1) continue;
            for (int y = surf_y; y <= wy1; y++) {
                int dy = y - CY;
                if ((int)(dx * dx) + dy * dy > cup_r2) continue;
                int depth = y - surf_y;
                int r_c = (depth < 5) ? 140 : 12;
                int g_c = (depth < 5) ? 255 : (115 + (depth < 40 ? (40 - depth) * 2 : 0));
                int b_c = (depth < 5) ? 255 : 195;
                uint16_t c = pack565(r_c, g_c, b_c);
                s_fb_back[y * W + x] = c;
                s_fb_back[y * W + x + 1] = c;
            }
        }
    }

    /* 4) Compute face anchor coordinates */
    float sc = clampf(s->head_scale.p, 0.65f, 1.38f);
    float fx = CX + s->head_x.p;
    float fy = CY + s->head_y.p;
    float eye_sep = 72.0f * sc;
    float eye_y   = fy - 18.0f * sc;
    float lx = fx - eye_sep;
    float rx = fx + eye_sep;

    /* 5) Cheek Blush */
    float blush_a = clampf(s->blush.p, 0.0f, 1.0f);
    if (blush_a > 0.03f) {
        draw_radial_blush(s_fb_back, lx - 14.0f * sc, eye_y + 52.0f * sc,
                          32.0f * sc, 18.0f * sc, 255, 82, 155, blush_a);
        draw_radial_blush(s_fb_back, rx + 14.0f * sc, eye_y + 52.0f * sc,
                          32.0f * sc, 18.0f * sc, 255, 82, 155, blush_a);
    }

    /* 6) Eyes */
    bool stage3_faint = (s->mode == MODE_OVERDUE && s->overdue_stage == 3 &&
                         fmodf(s->t_total, 7.0f) <= 3.5f);
    float gx = s->gaze_x.p;
    float gy = s->gaze_y.p;

    if (s->mood == MOOD_DIZZY) {
        float spin = s->t_total * 10.5f;
        draw_spiral_eye(s_fb_back, lx, eye_y, 34.0f * sc, spin, nr, ng, nb);
        draw_spiral_eye(s_fb_back, rx, eye_y, 34.0f * sc, -spin, nr, ng, nb);
    } else if (stage3_faint) {
        /* Dramatic X_X faint eyes + floating halo */
        float xr = 24.0f * sc;
        draw_neon_seg(s_fb_back, lx - xr, eye_y - xr, lx + xr, eye_y + xr, 4.5f, 7.0f, nr, ng, nb, 1.0f);
        draw_neon_seg(s_fb_back, lx - xr, eye_y + xr, lx + xr, eye_y - xr, 4.5f, 7.0f, nr, ng, nb, 1.0f);
        draw_neon_seg(s_fb_back, rx - xr, eye_y - xr, rx + xr, eye_y + xr, 4.5f, 7.0f, nr, ng, nb, 1.0f);
        draw_neon_seg(s_fb_back, rx - xr, eye_y + xr, rx + xr, eye_y - xr, 4.5f, 7.0f, nr, ng, nb, 1.0f);
        /* Tiny golden faint halo bobbing above */
        float hy = fy - 102.0f + sinf(s->t_total * 4.0f) * 5.0f;
        draw_neon_quad(s_fb_back, fx - 44.0f, hy, fx, hy - 14.0f, fx + 44.0f, hy, 8, 3.0f, 6.0f, 255, 220, 80, 0.9f);
        draw_neon_quad(s_fb_back, fx - 44.0f, hy, fx, hy + 14.0f, fx + 44.0f, hy, 8, 3.0f, 6.0f, 255, 220, 80, 0.9f);
    } else if (s->mood == MOOD_CELEBRATE) {
        float rot = s->t_total * 2.5f;
        draw_star_eye(s_fb_back, lx, eye_y, 34.0f * sc, rot, 255, 230, 85);
        draw_star_eye(s_fb_back, rx, eye_y, 34.0f * sc, -rot, 255, 230, 85);
    } else if (s->mood == MOOD_PET) {
        /* Happy curved closed crescents ^ ^ */
        draw_neon_quad(s_fb_back, lx - 34.0f * sc, eye_y + 10.0f * sc,
                       lx, eye_y - 34.0f * sc, lx + 34.0f * sc, eye_y + 10.0f * sc,
                       10, 5.2f * sc, 9.0f, nr, ng, nb, 1.0f);
        draw_neon_quad(s_fb_back, rx - 34.0f * sc, eye_y + 10.0f * sc,
                       rx, eye_y - 34.0f * sc, rx + 34.0f * sc, eye_y + 10.0f * sc,
                       10, 5.2f * sc, 9.0f, nr, ng, nb, 1.0f);
    } else {
        float ehw_l = 32.0f * sc * clampf(s->squash_l.p, 0.7f, 1.35f);
        float ehh_l = 40.0f * sc * clampf(s->open_l.p, 0.04f, 1.25f) * clampf(s->squash_l.p, 0.7f, 1.35f);
        float ehw_r = 32.0f * sc * clampf(s->squash_r.p, 0.7f, 1.35f);
        float ehh_r = 40.0f * sc * clampf(s->open_r.p, 0.04f, 1.25f) * clampf(s->squash_r.p, 0.7f, 1.35f);

        float lid_t = (s->mode == MODE_OVERDUE && s->overdue_stage == 2) ? 0.28f : 0.0f;
        float lid_b = (s->mood == MOOD_POKE) ? 0.18f : 0.0f;
        draw_neon_eye(s_fb_back, lx + gx * 0.45f, eye_y + gy * 0.45f, ehw_l, ehh_l,
                      22.0f * sc, gx * 0.45f, gy * 0.45f, nr, ng, nb, lid_t, lid_b);
        draw_neon_eye(s_fb_back, rx + gx * 0.45f, eye_y + gy * 0.45f, ehw_r, ehh_r,
                      22.0f * sc, gx * 0.45f, gy * 0.45f, nr, ng, nb, lid_t, lid_b);
    }

    /* 7) Expressive Neon Eyebrows */
    if (!stage3_faint) {
        float bw = 28.0f * sc;
        float bly = eye_y - 54.0f * sc + s->brow_ly.p;
        float bry = eye_y - 54.0f * sc + s->brow_ry.p;
        float dly = sinf(s->brow_la.p) * bw;
        float dry = sinf(s->brow_ra.p) * bw;
        draw_neon_seg(s_fb_back, lx - bw, bly - dly, lx + bw, bly + dly,
                      3.6f * sc, 7.0f, nr, ng, nb, 0.92f);
        draw_neon_seg(s_fb_back, rx - bw, bry - dry, rx + bw, bry + dry,
                      3.6f * sc, 7.0f, nr, ng, nb, 0.92f);
    }

    /* 8) Pixel Reading Glasses (Focus mode) */
    if (s->glasses.p > 0.05f) {
        draw_pixel_glasses(s_fb_back, lx + gx * 0.25f, eye_y + gy * 0.25f,
                           rx + gx * 0.25f, eye_y + gy * 0.25f, s->glasses.p, s->t_total);
    }

    /* 9) Expressive Procedural Vector Mouth */
    float my = fy + 58.0f * sc;
    float mw = clampf(s->mouth_w.p, 12.0f, 54.0f) * sc;
    float mc = clampf(s->mouth_curve.p, -1.0f, 1.0f);
    float mo = clampf(s->mouth_open.p, 0.0f, 1.0f);

    if (s->mood == MOOD_PANIC) {
        /* Wavy panicked screaming mouth */
        draw_neon_quad(s_fb_back, fx - mw, my, fx - mw * 0.5f, my - 16.0f * sc, fx, my + 4.0f * sc,
                       6, 3.8f, 6.0f, nr, ng, nb, 1.0f);
        draw_neon_quad(s_fb_back, fx, my + 4.0f * sc, fx + mw * 0.5f, my - 16.0f * sc, fx + mw, my,
                       6, 3.8f, 6.0f, nr, ng, nb, 1.0f);
        draw_neon_quad(s_fb_back, fx - mw, my, fx, my + 34.0f * sc, fx + mw, my,
                       8, 3.8f, 6.0f, nr, ng, nb, 1.0f);
    } else if (mo > 0.22f) {
        /* Open oval/D mouth (yawn, startle, laugh, sip) */
        float mh = 26.0f * mo * sc;
        draw_neon_quad(s_fb_back, fx - mw, my - 2.0f, fx, my - mh * (mc < 0.0f ? 0.9f : 0.25f),
                       fx + mw, my - 2.0f, 8, 3.6f * sc, 6.0f, nr, ng, nb, 1.0f);
        draw_neon_quad(s_fb_back, fx - mw, my - 2.0f, fx, my + mh * 1.45f,
                       fx + mw, my - 2.0f, 8, 3.6f * sc, 6.0f, nr, ng, nb, 1.0f);
    } else if (mc > 0.72f && s->mood == MOOD_PET) {
        /* Cute double cat-smile :3 when purring */
        draw_neon_quad(s_fb_back, fx - mw, my - 4.0f, fx - mw * 0.5f, my + 20.0f * sc, fx, my - 2.0f,
                       6, 3.8f * sc, 7.0f, nr, ng, nb, 1.0f);
        draw_neon_quad(s_fb_back, fx, my - 2.0f, fx + mw * 0.5f, my + 20.0f * sc, fx + mw, my - 4.0f,
                       6, 3.8f * sc, 7.0f, nr, ng, nb, 1.0f);
    } else {
        /* Smooth Bezier curve smile or pout */
        draw_neon_quad(s_fb_back, fx - mw, my, fx, my + mc * 28.0f * sc, fx + mw, my,
                       10, 4.0f * sc, 7.0f, nr, ng, nb, 1.0f);
    }

    /* 10) Overdue Stage 2 impatient tapping foot / Stage 3 protest sign */
    if (s->mode == MODE_OVERDUE && s->overdue_stage == 2) {
        float tap = fabsf(sinf(s->t_total * 11.0f)) * 12.0f;
        float foot_y = 368.0f - tap;
        draw_neon_seg(s_fb_back, CX - 26.0f, foot_y, CX + 28.0f, foot_y + tap * 0.35f,
                      5.0f, 7.0f, 255, 130, 50, 0.95f);
        if (tap < 2.5f) {
            /* Little kinetic tap marks */
            draw_neon_seg(s_fb_back, CX - 38.0f, 374.0f, CX - 48.0f, 368.0f, 2.0f, 3.0f, 255, 180, 80, 0.8f);
            draw_neon_seg(s_fb_back, CX + 40.0f, 374.0f, CX + 50.0f, 368.0f, 2.0f, 3.0f, 255, 180, 80, 0.8f);
        }
    } else if (s->mode == MODE_OVERDUE && s->overdue_stage == 3 && !stage3_faint) {
        /* Procedural glowing protest sign held up below face */
        float sy_off = sinf(s->t_total * 7.0f) * 5.0f;
        float sx0 = CX - 96.0f, sx1 = CX + 96.0f;
        float sy0 = 304.0f + sy_off, sy1 = 366.0f + sy_off;
        draw_neon_seg(s_fb_back, CX, sy1, CX, 398.0f, 4.0f, 5.0f, 255, 95, 120, 0.9f);
        draw_neon_seg(s_fb_back, sx0, sy0, sx1, sy0, 3.5f, 6.0f, 255, 65, 110, 1.0f);
        draw_neon_seg(s_fb_back, sx0, sy1, sx1, sy1, 3.5f, 6.0f, 255, 65, 110, 1.0f);
        draw_neon_seg(s_fb_back, sx0, sy0, sx0, sy1, 3.5f, 6.0f, 255, 65, 110, 1.0f);
        draw_neon_seg(s_fb_back, sx1, sy0, sx1, sy1, 3.5f, 6.0f, 255, 65, 110, 1.0f);
    }

    /* 11) Buzzing pixel-fly */
    if (s->fly_active && (s->mode == MODE_FOCUS || s->mode == MODE_BREAK)) {
        float wing = sinf(s->t_total * 55.0f) * 5.0f;
        draw_neon_disc(s_fb_back, s->fly_x, s->fly_y, 3.5f, 6.0f, 255, 240, 80, 1.0f);
        draw_neon_seg(s_fb_back, s->fly_x, s->fly_y, s->fly_x - 8.0f, s->fly_y - 5.0f + wing,
                      1.8f, 3.0f, 200, 250, 255, 0.85f);
        draw_neon_seg(s_fb_back, s->fly_x, s->fly_y, s->fly_x + 8.0f, s->fly_y - 5.0f - wing,
                      1.8f, 3.0f, 200, 250, 255, 0.85f);
    }

    /* 12) Eye-Yoga glowing plasma orb & fading comet trail */
    if (s->mode == MODE_GAME_YOGA) {
        for (int i = s->trail_n - 1; i >= 1; i--) {
            float u = 1.0f - (float)i / (float)MAX_TRAIL;
            draw_neon_disc(s_fb_back, s->trail_x[i], s->trail_y[i],
                           2.5f + 8.0f * u, 6.0f * u, 0, 245, 225, u * 0.55f);
        }
        draw_neon_disc(s_fb_back, s->orb_x, s->orb_y, 13.0f, 16.0f, 110, 255, 240, 1.0f);
        draw_neon_disc(s_fb_back, s->orb_x, s->orb_y, 6.5f, 4.0f, 255, 255, 255, 1.0f);
    }

    /* 13) Floating particles (hearts, Zzzs, sweat drops, water bubbles, confetti) */
    step_and_draw_particles(s_fb_back, dt);

    /* 14) Blit union(prev_dirty, cur_dirty) from PSRAM back buffer -> front buffer
     *     and invalidate ONLY that tight area in LVGL for 60 FPS QSPI throughput! */
    rect_i_t u = s->cur_dirty;
    if (s->prev_dirty.valid) {
        if (!u.valid) {
            u = s->prev_dirty;
        } else {
            if (s->prev_dirty.x0 < u.x0) u.x0 = s->prev_dirty.x0;
            if (s->prev_dirty.y0 < u.y0) u.y0 = s->prev_dirty.y0;
            if (s->prev_dirty.x1 > u.x1) u.x1 = s->prev_dirty.x1;
            if (s->prev_dirty.y1 > u.y1) u.y1 = s->prev_dirty.y1;
        }
    }
    if (u.valid) {
        const int lim2 = INTERIOR_R * INTERIOR_R;
        for (int y = u.y0; y <= u.y1; y++) {
            int dy = y - CY;
            int dy2 = dy * dy;
            if (dy2 >= lim2) continue;
            int span = (int)sqrtf((float)(lim2 - dy2));
            int xa = u.x0 < (CX - span) ? (CX - span) : u.x0;
            int xb = u.x1 > (CX + span) ? (CX + span) : u.x1;
            if (xa <= xb) {
                memcpy(s_fb_front + y * W + xa, s_fb_back + y * W + xa,
                       (size_t)(xb - xa + 1) * sizeof(uint16_t));
            }
        }
        lv_area_t area = { .x1 = u.x0, .y1 = u.y0, .x2 = u.x1, .y2 = u.y1 };
        lv_obj_invalidate_area(s_canvas, &area);
    }
    s->prev_dirty = s->cur_dirty;
}

/* ── Minimal HUD Labels (only updated on text change) ────────── */
static void update_hud(void)
{
    char hud[36] = "";
    char sub[40] = "";
    uint32_t hud_col = 0x5CEEFF;
    uint32_t sub_col = 0x9ADCE8;
    int sub_y = 136;

    if (s->mode == MODE_FOCUS) {
        int rem = FOCUS_DEFAULT_S - (int)s->timer_elapsed;
        if (rem < 0) rem = 0;
        snprintf(hud, sizeof(hud), s->timer_paused ? "PAUSED %02d:%02d" : "FOCUS %02d:%02d",
                 rem / 60, rem % 60);
        if (s->mood == MOOD_PET)        snprintf(sub, sizeof(sub), "Purrr~");
        else if (s->mood == MOOD_POKE)  snprintf(sub, sizeof(sub), "Hey!");
        else if (s->mood == MOOD_DIZZY) snprintf(sub, sizeof(sub), "Whoa... dizzy!");
        else if (s->mood == MOOD_PANIC) snprintf(sub, sizeof(sub), "Put me down!!");
        else if (s->mood == MOOD_SLEEP) snprintf(sub, sizeof(sub), "Zzz...");
    } else if (s->mode == MODE_OVERDUE) {
        int ov = (int)s->timer_elapsed;
        snprintf(hud, sizeof(hud), "BREAK +%02d:%02d", ov / 60, ov % 60);
        if (s->overdue_stage == 1) {
            hud_col = 0xFFD04D; sub_col = 0xFFE58F;
            snprintf(sub, sizeof(sub), "Stretch & hydrate! (Tap)");
        } else if (s->overdue_stage == 2) {
            hud_col = 0xFF8C42; sub_col = 0xFFB07C;
            snprintf(sub, sizeof(sub), "Hmph! Break time! (Tap)");
        } else {
            hud_col = 0xFF4275; sub_col = 0xFF85A6;
            bool protest = fmodf(s->t_total, 7.0f) > 3.5f;
            if (protest) {
                snprintf(sub, sizeof(sub), "BREAK NOW!");
                sub_y = 102;
            } else {
                snprintf(sub, sizeof(sub), "*fainted* Tap to revive");
            }
        }
    } else if (s->mode == MODE_BREAK) {
        int rem = BREAK_DEFAULT_S - (int)s->timer_elapsed;
        if (rem < 0) rem = 0;
        hud_col = 0x4CFFB8; sub_col = 0x8AFFD1;
        snprintf(hud, sizeof(hud), "BREAK %02d:%02d", rem / 60, rem % 60);
        if (s->mood == MOOD_CELEBRATE) snprintf(sub, sizeof(sub), "Nice break!");
        else snprintf(sub, sizeof(sub), "Relax & breathe");
    } else if (s->mode == MODE_GAME_YOGA) {
        hud_col = 0x6EFFEA; sub_col = 0xA8FFF2;
        int rem = (int)ceilf(fmaxf(0.0f, s->yoga_rem));
        snprintf(hud, sizeof(hud), "EYE YOGA %02ds", rem);
        snprintf(sub, sizeof(sub), "Follow the orb");
    } else if (s->mode == MODE_GAME_HYDRATE) {
        hud_col = 0x5CE1FF; sub_col = 0xB8F3FF;
        int pct = (int)(s->water_fill + 0.5f);
        snprintf(hud, sizeof(hud), "HYDRATE %d%%", pct);
        if (pct >= 100) snprintf(sub, sizeof(sub), "CHEERS! +100%%");
        else snprintf(sub, sizeof(sub), "Tilt to sip (or hold)");
    }

    if (s_hud_lbl && strcmp(hud, s->hud_prev) != 0) {
        snprintf(s->hud_prev, sizeof(s->hud_prev), "%s", hud);
        lv_label_set_text(s_hud_lbl, hud);
        lv_obj_set_style_text_color(s_hud_lbl, lv_color_hex(hud_col), 0);
    }
    if (s_sub_lbl) {
        lv_obj_align(s_sub_lbl, LV_ALIGN_CENTER, 0, sub_y);
        if (strcmp(sub, s->sub_prev) != 0) {
            snprintf(s->sub_prev, sizeof(s->sub_prev), "%s", sub);
            lv_label_set_text(s_sub_lbl, sub);
            lv_obj_set_style_text_color(s_sub_lbl, lv_color_hex(sub_col), 0);
        }
    }
}

/* ── Mode Switching & Mini-Game Picker ───────────────────────── */
static void start_mode(buddy_mode_t m)
{
    close_picker();
    set_drawer(false);
    s->mode = m;
    s->timer_elapsed = 0.0f;
    s->overdue_stage = 0;
    s->timer_paused = false;
    s->rim_force = true;
    s->sip_holding = false;
    s->hyd_g0_set = false;
    s->fly_active = false;

    if (m == MODE_GAME_YOGA) {
        s->yoga_rem = EYE_YOGA_S;
        s->yoga_phase = 0.0f;
        s->trail_n = 0;
        s->orb_x = CX; s->orb_y = CY;
        port_sfx_play(SFX_CHIME_BREAK, 0);
    } else if (m == MODE_GAME_HYDRATE) {
        s->water_fill = 0.0f;
        s->last_glug_bucket = -1;
        port_sfx_play(SFX_CHIRP_HAPPY, 0);
    }

    /* Create ui_back_btn ONLY on sub-screens (mini-games), never on root screen */
    if (s_back_btn && lv_obj_is_valid(s_back_btn)) {
        lv_obj_delete(s_back_btn);
        s_back_btn = NULL;
    }
    if ((m == MODE_GAME_YOGA || m == MODE_GAME_HYDRATE) && s_root && lv_obj_is_valid(s_root)) {
        s_back_btn = ui_back_btn(s_root, back_from_game_cb);
    }
}

static void back_from_game_cb(void)
{
    if (!s) return;
    start_mode(MODE_BREAK);
    port_sfx_play(SFX_CHIRP_HAPPY, 0);
}

static void picker_yoga_cb(lv_event_t *e) { (void)e; if (s) start_mode(MODE_GAME_YOGA); }
static void picker_hyd_cb(lv_event_t *e)  { (void)e; if (s) start_mode(MODE_GAME_HYDRATE); }
static void picker_rest_cb(lv_event_t *e)
{
    (void)e;
    if (!s) return;
    start_mode(MODE_BREAK);
    port_sfx_play(SFX_CHIRP_HAPPY, 0);
}

static lv_obj_t *make_pill_btn(lv_obj_t *parent, const char *txt, uint32_t border_hex,
                               int w, int h, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x0B1018), 0);
    lv_obj_set_style_bg_opa(b, 235, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(border_hex), 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(border_hex), 0);
    lv_obj_center(l);
    return b;
}

static void close_picker(void)
{
    if (s) s->picker_open = false;
    if (s_picker && lv_obj_is_valid(s_picker)) lv_obj_delete(s_picker);
    s_picker = NULL;
}

static void picker_cancel_cb(void)
{
    close_picker();
}

static void open_picker(void)
{
    if (!s || !s_root || s->picker_open) return;
    set_drawer(false);
    s->picker_open = true;

    s_picker = lv_obj_create(s_root);
    lv_obj_remove_style_all(s_picker);
    lv_obj_set_size(s_picker, W, H);
    lv_obj_center(s_picker);
    lv_obj_set_style_bg_color(s_picker, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_picker, 225, 0);
    lv_obj_add_flag(s_picker, LV_OBJ_FLAG_CLICKABLE);

    ui_back_btn(s_picker, picker_cancel_cb);

    lv_obj_t *ttl = lv_label_create(s_picker);
    lv_label_set_text(ttl, "Break Time!");
    lv_obj_set_style_text_font(ttl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(ttl, lv_color_hex(0x5CEEFF), 0);
    lv_obj_align(ttl, LV_ALIGN_CENTER, 0, -118);

    lv_obj_t *b1 = make_pill_btn(s_picker, "Eye-Yoga (30s)", 0x56FFE0, 260, 56, picker_yoga_cb);
    lv_obj_align(b1, LV_ALIGN_CENTER, 0, -40);

    lv_obj_t *b2 = make_pill_btn(s_picker, "Hydration Cheers", 0x4CD6FF, 260, 56, picker_hyd_cb);
    lv_obj_align(b2, LV_ALIGN_CENTER, 0, 34);

    lv_obj_t *b3 = make_pill_btn(s_picker, "5m Chill Break", 0xFFD060, 220, 48, picker_rest_cb);
    lv_obj_align(b3, LV_ALIGN_CENTER, 0, 106);
}

/* ── Top Quick-Control Drawer (Break / Demo Escalation / Reset) ─ */
static void set_drawer(bool open)
{
    if (!s) return;
    s->drawer_open = open;
    s->drawer_t = open ? 6.0f : 0.0f;
    if (s_drawer && lv_obj_is_valid(s_drawer)) {
        if (open) lv_obj_clear_flag(s_drawer, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_add_flag(s_drawer, LV_OBJ_FLAG_HIDDEN);
    }
}

static void hud_tap_cb(lv_event_t *e)
{
    (void)e;
    if (!s || s->picker_open) return;
    if (s->mode == MODE_GAME_YOGA || s->mode == MODE_GAME_HYDRATE) return;
    set_drawer(!s->drawer_open);
}

static void drawer_break_cb(lv_event_t *e)
{
    (void)e;
    if (!s) return;
    open_picker();
}

static void drawer_demo_cb(lv_event_t *e)
{
    (void)e;
    if (!s) return;
    set_drawer(false);
    /* Step through Focus -> Overdue S1 -> S2 -> S3 -> Focus for quick preview */
    if (s->mode != MODE_OVERDUE) {
        s->mode = MODE_OVERDUE;
        s->timer_elapsed = 2.0f;
        s->overdue_stage = 1;
        s->overdue_sfx_cd = 8.0f;
        s->rim_force = true;
        port_sfx_play(SFX_CHIME_BREAK, 0);
        s->head_y.v -= 380.0f;
    } else if (s->overdue_stage == 1) {
        s->timer_elapsed = (float)OVERDUE_S2_S + 2.0f;
        s->overdue_stage = 2;
        s->overdue_sfx_cd = 8.0f;
        port_sfx_play(SFX_SIGH, 0);
    } else if (s->overdue_stage == 2) {
        s->timer_elapsed = (float)OVERDUE_S3_S + 2.0f;
        s->overdue_stage = 3;
        s->overdue_sfx_cd = 8.0f;
        port_sfx_play(SFX_FAINT, 0);
    } else {
        start_mode(MODE_FOCUS);
        port_sfx_play(SFX_CHIRP_HAPPY, 0);
    }
}

static void drawer_reset_cb(lv_event_t *e)
{
    (void)e;
    if (!s) return;
    start_mode(MODE_FOCUS);
    port_sfx_play(SFX_CHIRP_HAPPY, 0);
}

/* ── Touch Handler (Poke Cheek vs Slow Pet vs Break Acknowledge) */
static void surface_touch_cb(lv_event_t *e)
{
    if (!s || s->picker_open) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t pt = { CX, CY };
    if (in) lv_indev_get_point(in, &pt);

    if (code == LV_EVENT_PRESSED) {
        s->touch_down = true;
        s->t_x0 = pt.x; s->t_y0 = pt.y;
        s->t_lx = pt.x; s->t_ly = pt.y;
        s->t_travel = 0.0f;
        s->t_down_ms = lv_tick_get();
        s->petting = false;
        if (s->drawer_open) set_drawer(false);
        if (s->mode == MODE_GAME_HYDRATE) s->sip_holding = true;
    } else if (code == LV_EVENT_PRESSING && s->touch_down) {
        float dx = (float)(pt.x - s->t_lx);
        float dy = (float)(pt.y - s->t_ly);
        float step = sqrtf(dx * dx + dy * dy);
        s->t_travel += step;
        s->t_lx = pt.x; s->t_ly = pt.y;

        /* Slow gentle drag across the face -> Petting (happy purr + hearts) */
        if (s->mode != MODE_GAME_YOGA && s->mode != MODE_GAME_HYDRATE &&
            s->mode != MODE_OVERDUE && s->t_travel >= 24.0f) {
            uint32_t held_ms = lv_tick_get() - s->t_down_ms;
            if (held_ms > 90 && step < 48.0f) {
                s->petting = true;
            }
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        bool was_pet = s->petting;
        float net_dx = (float)(pt.x - s->t_x0);
        float net_dy = (float)(pt.y - s->t_y0);
        float net_dist = sqrtf(net_dx * net_dx + net_dy * net_dy);
        s->touch_down = false;
        s->petting = false;
        if (s->mode == MODE_GAME_HYDRATE) s->sip_holding = false;

        /* Ignore drags >= 60 px so swipes never trigger taps */
        if (was_pet || net_dist >= 60.0f || s->t_travel >= 60.0f) return;

        if (s->mode == MODE_OVERDUE) {
            port_sfx_play(SFX_CHIRP_HAPPY, 0);
            open_picker();
        } else if (s->mode == MODE_FOCUS || s->mode == MODE_BREAK) {
            if (s->mood == MOOD_SLEEP) {
                /* Gentle wake-up chirp */
                set_mood(MOOD_PERK, 1.4f, SFX_CHIRP_HAPPY);
            } else {
                trigger_poke(pt.x);
            }
        }
    }
}

/* ── Main 60 FPS Timer Loop ──────────────────────────────────── */
static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (!s || !s_canvas) return;

    uint32_t now_ms = lv_tick_get();
    float dt = (float)(now_ms - s->last_tick_ms) * 0.001f;
    s->last_tick_ms = now_ms;
    if (dt < 0.005f) dt = 0.005f;
    if (dt > 0.060f) dt = 0.060f;

    /* Save power when display is off by skipping render ticks (never change period) */
    if (launcher_screen_is_off()) {
        if (++s->off_skip < 20) return;
        s->off_skip = 0;
        step_break_timer(0.32f);
        return;
    }

    if (s->drawer_open) {
        s->drawer_t -= dt;
        if (s->drawer_t <= 0.0f) set_drawer(false);
    }

    poll_sensors(dt);
    step_break_timer(dt);
    step_face_physics(dt);
    render_frame(dt);
    update_hud();
}

/* ── App Entry / Exit ────────────────────────────────────────── */
static void enter(lv_obj_t *root)
{
    s_root = root;
    s_canvas = NULL;
    s_hud_btn = NULL;
    s_hud_lbl = NULL;
    s_sub_lbl = NULL;
    s_drawer = NULL;
    s_picker = NULL;
    s_back_btn = NULL;
    s_timer = NULL;

    /* Allocate double-buffered 466x466 RGB565 framebuffers + state in PSRAM */
    size_t fb_bytes = (size_t)W * (size_t)H * sizeof(uint16_t);
    s = (buddy_state_t *)port_big_alloc(sizeof(buddy_state_t));
    s_fb_front = (uint16_t *)port_big_alloc(fb_bytes);
    s_fb_back  = (uint16_t *)port_big_alloc(fb_bytes);
    if (!s || !s_fb_front || !s_fb_back) {
        if (s_fb_back)  { port_big_free(s_fb_back);  s_fb_back = NULL; }
        if (s_fb_front) { port_big_free(s_fb_front); s_fb_front = NULL; }
        if (s)          { port_big_free(s);          s = NULL; }
        return;
    }
    memset(s, 0, sizeof(*s));
    memset(s_fb_front, 0, fb_bytes);
    memset(s_fb_back,  0, fb_bytes);

    s->rng = lv_tick_get() ^ 0x9E3779B9u;
    if (s->rng == 0) s->rng = 0x13579BDFu;
    s->last_tick_ms = lv_tick_get();
    s->blink_cd = 2.4f;
    s->saccade_cd = 1.8f;
    s->fly_cd = 12.0f;
    s->yawn_cd = 26.0f;
    s->rim_force = true;
    s->col_r = 0.0f; s->col_g = 242.0f; s->col_b = 255.0f;
    s->tgt_r = 0.0f; s->tgt_g = 242.0f; s->tgt_b = 255.0f;

    /* Initialize spring-physics rig */
    spr_init(&s->head_x,      0.0f, 160.0f, 16.0f);
    spr_init(&s->head_y,      0.0f, 180.0f, 15.0f);
    spr_init(&s->head_scale,  1.0f, 170.0f, 16.0f);
    spr_init(&s->gaze_x,      0.0f, 140.0f, 16.0f);
    spr_init(&s->gaze_y,      0.0f, 140.0f, 16.0f);
    spr_init(&s->open_l,      1.0f, 340.0f, 24.0f);
    spr_init(&s->open_r,      1.0f, 340.0f, 24.0f);
    spr_init(&s->squash_l,    1.0f, 220.0f, 16.0f);
    spr_init(&s->squash_r,    1.0f, 220.0f, 16.0f);
    spr_init(&s->brow_ly,     0.0f, 190.0f, 18.0f);
    spr_init(&s->brow_ry,     0.0f, 190.0f, 18.0f);
    spr_init(&s->brow_la,     0.0f, 190.0f, 18.0f);
    spr_init(&s->brow_ra,     0.0f, 190.0f, 18.0f);
    spr_init(&s->mouth_curve, 0.65f, 180.0f, 16.0f);
    spr_init(&s->mouth_open,  0.0f, 220.0f, 18.0f);
    spr_init(&s->mouth_w,     32.0f, 180.0f, 18.0f);
    spr_init(&s->blush,       0.25f, 90.0f, 14.0f);
    spr_init(&s->glasses,     1.0f, 120.0f, 16.0f);

    /* Pure-black #000000 AMOLED background */
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);

    s_canvas = lv_canvas_create(root);
    lv_canvas_set_buffer(s_canvas, s_fb_front, W, H, LV_COLOR_FORMAT_RGB565);
    lv_obj_center(s_canvas);
    lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_canvas, surface_touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_canvas, surface_touch_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_canvas, surface_touch_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_canvas, surface_touch_cb, LV_EVENT_PRESS_LOST, NULL);

    /* Subtle top timer pill (tap to reveal Break / Demo / Reset controls) */
    s_hud_btn = lv_obj_create(root);
    lv_obj_remove_style_all(s_hud_btn);
    lv_obj_set_size(s_hud_btn, 190, 34);
    lv_obj_set_style_radius(s_hud_btn, 17, 0);
    lv_obj_set_style_bg_color(s_hud_btn, lv_color_hex(0x090D14), 0);
    lv_obj_set_style_bg_opa(s_hud_btn, 180, 0);
    lv_obj_align(s_hud_btn, LV_ALIGN_CENTER, 0, -176);
    lv_obj_add_flag(s_hud_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_hud_btn, hud_tap_cb, LV_EVENT_CLICKED, NULL);

    s_hud_lbl = lv_label_create(s_hud_btn);
    lv_obj_set_style_text_font(s_hud_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_hud_lbl, lv_color_hex(0x5CEEFF), 0);
    lv_label_set_text(s_hud_lbl, "FOCUS 45:00");
    lv_obj_center(s_hud_lbl);

    /* Subtle status caption (above home handle) */
    s_sub_lbl = lv_label_create(root);
    lv_obj_set_style_text_font(s_sub_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_sub_lbl, lv_color_hex(0x9ADCE8), 0);
    lv_label_set_text(s_sub_lbl, "");
    lv_obj_align(s_sub_lbl, LV_ALIGN_CENTER, 0, 136);
    lv_obj_remove_flag(s_sub_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Hidden quick-control drawer toggled by tapping the top timer pill */
    s_drawer = lv_obj_create(root);
    lv_obj_remove_style_all(s_drawer);
    lv_obj_set_size(s_drawer, 308, 46);
    lv_obj_align(s_drawer, LV_ALIGN_CENTER, 0, -130);
    lv_obj_add_flag(s_drawer, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *db = make_pill_btn(s_drawer, "Break", 0x56FFE0, 96, 40, drawer_break_cb);
    lv_obj_align(db, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *dd = make_pill_btn(s_drawer, "Demo", 0xFFD04D, 96, 40, drawer_demo_cb);
    lv_obj_align(dd, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *dr = make_pill_btn(s_drawer, "Reset", 0x7FB0FF, 96, 40, drawer_reset_cb);
    lv_obj_align(dr, LV_ALIGN_RIGHT_MID, 0, 0);

    port_perf_hold(true);
    port_mic_monitor_enable(true);
    port_sfx_play(SFX_CHIRP_HAPPY, 0);

    render_frame(0.016f);
    update_hud();
    s_timer = lv_timer_create(tick_cb, TICK_MS, NULL);
}

static void leave(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    port_mic_monitor_enable(false);
    port_perf_hold(false);
    close_picker();

    /* Always delete LVGL canvas BEFORE freeing its PSRAM buffers */
    if (s_canvas) {
        if (lv_obj_is_valid(s_canvas)) lv_obj_delete(s_canvas);
        s_canvas = NULL;
    }
    if (s_fb_back)  { port_big_free(s_fb_back);  s_fb_back = NULL; }
    if (s_fb_front) { port_big_free(s_fb_front); s_fb_front = NULL; }
    if (s)          { port_big_free(s);          s = NULL; }

    s_root = NULL;
    s_hud_btn = NULL;
    s_hud_lbl = NULL;
    s_sub_lbl = NULL;
    s_drawer = NULL;
    s_back_btn = NULL;
}

static lv_color_t tint(void) { return lv_color_hex(0x00F2FF); }

const badge_app_t app_buddy = {
    .name       = "Buddy",
    .art        = &app_icon_buddy,
    .icon       = LV_SYMBOL_EYE_OPEN,
    .tint       = tint,
    .radio      = RADIO_OFF,
    .keep_awake = true,
    .enter      = enter,
    .leave      = leave,
};

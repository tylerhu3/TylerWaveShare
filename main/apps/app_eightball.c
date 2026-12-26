/* Magic 8-Ball: classic glossy obsidian billiard ball with an interactive
 * cobalt-blue floating fortune triangle inside a dark liquid viewing window.
 * Shake the badge (QMI8658 IMU) or tap the screen to swirl the fluid and
 * float up one of the 20 classic answers. All large buffers live in PSRAM
 * (port_big_alloc) so permanent internal RAM (.bss) stays near zero. */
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
#define TICK_MS         20      /* 50 FPS animation tick */

/* Circular viewing window inside the glossy 8-ball */
#define WIN_R           134
#define BEZEL_R         144
#define DIRTY_R         146     /* bounding radius copied & invalidated per frame */

#define MAX_BUBBLES     26
#define SWIRL_DUR       1.05f   /* fluid turbulence duration (s) */
#define RISE_DUR        0.80f   /* triangle emergence duration (s) */

/* ── Classic 20 Magic 8-Ball answers ─────────────────────────── */
typedef enum {
    SENT_POS = 0,   /* affirmative (10) */
    SENT_MAYBE,     /* non-committal (5) */
    SENT_NEG,       /* negative (5) */
} sentiment_t;

typedef struct {
    const char  *text;
    sentiment_t  sent;
} fortune_t;

static const fortune_t FORTUNES[20] = {
    /* Affirmative (10) */
    { "IT IS\nCERTAIN",              SENT_POS },
    { "IT IS\nDECIDEDLY\nSO",        SENT_POS },
    { "WITHOUT\nA DOUBT",            SENT_POS },
    { "YES\nDEFINITELY",             SENT_POS },
    { "YOU MAY\nRELY ON IT",         SENT_POS },
    { "AS I SEE IT,\nYES",           SENT_POS },
    { "MOST\nLIKELY",                SENT_POS },
    { "OUTLOOK\nGOOD",               SENT_POS },
    { "YES",                         SENT_POS },
    { "SIGNS POINT\nTO YES",         SENT_POS },
    /* Non-committal (5) */
    { "REPLY HAZY,\nTRY AGAIN",      SENT_MAYBE },
    { "ASK AGAIN\nLATER",            SENT_MAYBE },
    { "BETTER NOT\nTELL YOU",        SENT_MAYBE },
    { "CANNOT\nPREDICT\nNOW",        SENT_MAYBE },
    { "CONCENTRATE\nAND ASK\nAGAIN", SENT_MAYBE },
    /* Negative (5) */
    { "DON'T\nCOUNT\nON IT",         SENT_NEG },
    { "MY REPLY\nIS NO",             SENT_NEG },
    { "MY SOURCES\nSAY NO",          SENT_NEG },
    { "OUTLOOK\nNOT SO\nGOOD",       SENT_NEG },
    { "VERY\nDOUBTFUL",              SENT_NEG },
};

typedef enum {
    EB_READY = 0,   /* classic white "8" medallion face */
    EB_SHAKING,     /* swirling deep-indigo liquid + bubbles */
    EB_RISING,      /* cobalt triangle floating up out of the fluid */
    EB_REVEALED,    /* floating triangle gently drifting with tilt */
} eb_phase_t;

typedef struct {
    float x, y;     /* relative to (CX, CY) */
    float vx, vy;
    float r;
    float alpha;
    float life, max_life;
} bubble_t;

typedef struct {
    eb_phase_t phase;
    float      phase_t;
    float      t_total;
    uint32_t   last_tick_ms;
    uint32_t   rng;

    int        ans_idx;
    int        prev_ans_idx;

    /* Floating triangle physics (relative to window center) */
    float      tri_x, tri_y;
    float      tri_vx, tri_vy;
    float      tri_ang;     /* radians */
    float      tri_vang;
    float      tri_scale;
    float      tri_depth;   /* 0 = submerged, 1 = surfaced */
    float      swirl_ang;
    float      swirl_vel;

    /* Ready-state "8" medallion subtle gravity parallax */
    float      med_x, med_y;

    /* IMU shake + gravity tracking */
    bool       imu_have_prev;
    float      prev_ax, prev_ay, prev_az;
    float      act_ax, act_ay, act_az;
    bool       act_set;
    float      grav_sx, grav_sy;
    float      shake_energy;
    float      shake_cd;

    /* Touch tracking (ignore drags >= 60 px so swipes don't trigger) */
    bool       touch_down;
    bool       touch_moved;
    int32_t    press_x, press_y;

    bubble_t   bubbles[MAX_BUBBLES];
    float      sin_lut[256];
    bool       perf_held;
    bool       need_redraw;
    int        idle_frames;
} eb_state_t;

static eb_state_t *s;
static uint16_t   *s_base;      /* static pre-baked glossy 8-ball sphere (PSRAM) */
static uint16_t   *s_fb;        /* live canvas buffer (PSRAM) */
static lv_obj_t   *s_canvas;
static lv_obj_t   *s_ans_lbl;
static lv_obj_t   *s_hint_lbl;
static lv_timer_t *s_timer;

/* ── Helpers ─────────────────────────────────────────────────── */
static inline uint16_t rgb565(int r, int g, int b)
{
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((uint16_t)(r >> 3) << 11) |
                      ((uint16_t)(g >> 2) << 5)  |
                      (uint16_t)(b >> 3));
}

static inline void blend_px(uint16_t *dst, int r, int g, int b, int a)
{
    if (a <= 0) return;
    if (a >= 255) {
        *dst = rgb565(r, g, b);
        return;
    }
    uint16_t bg = *dst;
    int br = ((bg >> 11) & 0x1F) * 255 / 31;
    int bg_g = ((bg >> 5) & 0x3F) * 255 / 63;
    int bb = (bg & 0x1F) * 255 / 31;
    int ia = 255 - a;
    int nr = (r * a + br * ia) >> 8;
    int ng = (g * a + bg_g * ia) >> 8;
    int nb = (b * a + bb * ia) >> 8;
    *dst = rgb565(nr, ng, nb);
}

static uint32_t rnd_u32(void)
{
    uint32_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s->rng = x ? x : 0xA511E9B3u;
    return s->rng;
}

static float rnd_f(float lo, float hi)
{
    return lo + ((float)(rnd_u32() & 0xFFFFu) / 65535.0f) * (hi - lo);
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float smoothstep(float a, float b, float x)
{
    float t = clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* ── Pre-bake glossy obsidian 8-ball exterior once on enter() ── */
static void bake_sphere_base(uint16_t *buf)
{
    const float R = 233.0f;
    const float invR = 1.0f / R;

    /* Primary overhead-left studio softbox light */
    const float lx = -0.44f, ly = -0.54f, lz = 0.717f;
    /* Secondary subtle cool bottom-right rim reflection */
    const float rx = 0.55f, ry = 0.62f, rz = 0.559f;

    for (int y = 0; y < H; y++) {
        float dy = (float)(y - CY);
        uint16_t *row = buf + y * W;
        for (int x = 0; x < W; x++) {
            float dx = (float)(x - CX);
            float d2 = dx * dx + dy * dy;
            if (d2 >= R * R) {
                row[x] = 0x0000;
                continue;
            }
            float d = sqrtf(d2);
            float nx = dx * invR;
            float ny = dy * invR;
            float nz = sqrtf(fmaxf(0.0f, 1.0f - nx * nx - ny * ny));

            /* Glossy obsidian billiard-ball lighting */
            float ndl = fmaxf(0.0f, nx * lx + ny * ly + nz * lz);
            float spec_soft = powf(ndl, 10.0f);
            float spec_sharp = powf(ndl, 52.0f);

            /* Studio arc highlight along upper-left shoulder */
            float hx = nx + 0.36f;
            float hy = ny + 0.44f;
            float hdist = sqrtf(hx * hx + hy * hy);
            float sheen = smoothstep(0.46f, 0.05f, hdist) * 0.20f;

            /* Subtle Fresnel rim light */
            float fresnel = powf(1.0f - nz, 3.0f);
            float rim_ndl = fmaxf(0.0f, nx * rx + ny * ry + nz * rz);

            float cr = 5.0f + ndl * 14.0f + spec_soft * 46.0f + spec_sharp * 135.0f + sheen * 110.0f
                       + fresnel * (10.0f + rim_ndl * 22.0f);
            float cg = 6.0f + ndl * 16.0f + spec_soft * 50.0f + spec_sharp * 142.0f + sheen * 116.0f
                       + fresnel * (14.0f + rim_ndl * 28.0f);
            float cb = 11.0f + ndl * 22.0f + spec_soft * 62.0f + spec_sharp * 155.0f + sheen * 132.0f
                       + fresnel * (26.0f + rim_ndl * 48.0f);

            /* Recessed metallic/plastic bezel surrounding the circular viewing window */
            if (d < (float)BEZEL_R && d >= (float)WIN_R) {
                float u = (d - (float)WIN_R) / (float)(BEZEL_R - WIN_R); /* 0 inner .. 1 outer */
                float ridge = sinf(u * (float)M_PI);
                /* Directional bevel lighting so the window looks recessed */
                float bdir = (dx * (-0.5f) + dy * (-0.65f)) / (d + 1.0f);
                float shade = 0.55f + 0.45f * (-bdir); /* bright on bottom-right inner lip */
                float br = (16.0f + ridge * 38.0f) * shade;
                float bg = (19.0f + ridge * 44.0f) * shade;
                float bb = (32.0f + ridge * 64.0f) * shade;
                /* Soft anti-aliased edge transition into outer shell */
                float blend = smoothstep(0.92f, 1.0f, u);
                cr = br * (1.0f - blend) + cr * blend;
                cg = bg * (1.0f - blend) + cg * blend;
                cb = bb * (1.0f - blend) + cb * blend;
            } else if (d < (float)WIN_R) {
                /* Deep liquid void placeholder (overdrawn dynamically) */
                cr = 4.0f; cg = 6.0f; cb = 18.0f;
            }

            row[x] = rgb565((int)cr, (int)cg, (int)cb);
        }
    }
}

/* ── Bubble particle helpers ─────────────────────────────────── */
static void spawn_bubbles(int count, float speed_mul)
{
    for (int k = 0; k < count; k++) {
        int slot = -1;
        for (int i = 0; i < MAX_BUBBLES; i++) {
            if (s->bubbles[i].life <= 0.0f) { slot = i; break; }
        }
        if (slot < 0) slot = (int)(rnd_u32() % MAX_BUBBLES);
        bubble_t *b = &s->bubbles[slot];
        float ang = rnd_f(0.0f, (float)(2.0 * M_PI));
        float rad = rnd_f(10.0f, (float)(WIN_R - 14));
        b->x = cosf(ang) * rad;
        b->y = sinf(ang) * rad;
        /* Swirl tangentially + slight upward drift */
        b->vx = (-sinf(ang) * rnd_f(45.0f, 125.0f) + rnd_f(-25.0f, 25.0f)) * speed_mul;
        b->vy = (cosf(ang) * rnd_f(45.0f, 125.0f) - rnd_f(18.0f, 55.0f)) * speed_mul;
        b->r = rnd_f(2.0f, 5.6f);
        b->max_life = rnd_f(0.55f, 1.45f);
        b->life = b->max_life;
        b->alpha = rnd_f(0.35f, 0.85f);
    }
}

static void step_bubbles(float dt)
{
    for (int i = 0; i < MAX_BUBBLES; i++) {
        bubble_t *b = &s->bubbles[i];
        if (b->life <= 0.0f) continue;
        b->life -= dt;
        if (b->life <= 0.0f) continue;

        /* Gentle vortex pull while shaking, buoyant float otherwise */
        if (s->phase == EB_SHAKING) {
            float tx = -b->y;
            float ty = b->x;
            float len = sqrtf(tx * tx + ty * ty) + 1.0f;
            b->vx += (tx / len) * 180.0f * dt;
            b->vy += (ty / len) * 180.0f * dt;
        } else {
            b->vy -= 36.0f * dt;
        }
        b->vx *= (1.0f - fminf(0.95f, dt * 1.8f));
        b->vy *= (1.0f - fminf(0.95f, dt * 1.8f));
        b->x += b->vx * dt;
        b->y += b->vy * dt;

        /* Keep inside circular viewing window */
        float d2 = b->x * b->x + b->y * b->y;
        float lim = (float)(WIN_R - 6);
        if (d2 > lim * lim) {
            float d = sqrtf(d2);
            b->x = b->x * (lim / d);
            b->y = b->y * (lim / d);
            b->vx *= -0.4f;
            b->vy *= -0.4f;
        }
    }
}

/* ── Trigger a new Magic 8-Ball shake & fortune pick ─────────── */
static void trigger_shake(void)
{
    if (!s) return;
    lv_display_trigger_activity(NULL);

    /* Mix timing + sensor state into RNG so answers feel genuinely unpredictable */
    s->rng ^= port_micros() * 2654435761u;
    s->rng ^= (uint32_t)((int)(s->grav_sx * 13.0f) ^ ((int)(s->grav_sy * 29.0f) << 11));

    int pick = (int)(rnd_u32() % 20u);
    if (pick == s->prev_ans_idx) {
        pick = (pick + 1 + (int)(rnd_u32() % 19u)) % 20;
    }
    s->ans_idx = pick;
    s->prev_ans_idx = pick;

    s->phase = EB_SHAKING;
    s->phase_t = 0.0f;
    s->shake_cd = 0.45f;
    s->swirl_vel = (rnd_u32() & 1u) ? 9.5f : -9.5f;
    s->tri_x = rnd_f(-22.0f, 22.0f);
    s->tri_y = rnd_f(-18.0f, 18.0f);
    s->tri_vx = rnd_f(-40.0f, 40.0f);
    s->tri_vy = rnd_f(-40.0f, 40.0f);
    s->tri_ang = rnd_f(-0.48f, 0.48f);
    s->tri_vang = rnd_f(-1.2f, 1.2f);
    s->tri_scale = 0.52f;
    s->tri_depth = 0.0f;
    s->idle_frames = 0;
    s->need_redraw = true;

    spawn_bubbles(20, 1.15f);

    if (s_ans_lbl) {
        lv_obj_set_style_text_opa(s_ans_lbl, 0, 0);
        lv_label_set_text(s_ans_lbl, FORTUNES[s->ans_idx].text);
    }
    if (s_hint_lbl) {
        lv_label_set_text(s_hint_lbl, "...");
        lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0x6D88C8), 0);
        lv_obj_set_style_text_opa(s_hint_lbl, 190, 0);
    }

    port_sfx_play(SFX_SIP_GLUG, 45);
}

static inline float fast_sin(float rad)
{
    int idx = (int)(rad * (256.0f / (float)(2.0 * M_PI))) & 255;
    return s->sin_lut[idx];
}

static inline float fast_cos(float rad)
{
    int idx = ((int)(rad * (256.0f / (float)(2.0 * M_PI))) + 64) & 255;
    return s->sin_lut[idx];
}

/* ── Window Rendering (only updates inner circle WIN_R) ──────── */
static void draw_ready_medallion(void)
{
    const float mx = (float)CX + s->med_x;
    const float my = (float)CY + s->med_y;
    const float med_r = 104.0f;
    const float med_r_lim2 = (med_r + 1.5f) * (med_r + 1.5f);
    const int win_r2 = WIN_R * WIN_R;
    const int inner_lim2 = (WIN_R - 3) * (WIN_R - 3);

    /* Crisp white circular "8" medallion with subtle dome shading */
    int y0 = CY - WIN_R;
    int y1 = CY + WIN_R;
    int x0 = CX - WIN_R;
    int x1 = CX + WIN_R;

    for (int y = y0; y <= y1; y++) {
        int wy = y - CY;
        int wy2 = wy * wy;
        uint16_t *dst = s_fb + y * W;
        const uint16_t *src = s_base + y * W;
        float ny = (float)wy * (1.0f / 233.0f);
        float mdy = (float)y - my;
        float mdy2 = mdy * mdy;
        for (int x = x0; x <= x1; x++) {
            int wx = x - CX;
            int w2 = wx * wx + wy2;
            if (w2 > win_r2) continue;

            if (w2 > inner_lim2) {
                dst[x] = src[x];
                continue;
            }

            /* Fast glossy obsidian surface under the medallion (no powf) */
            float nx = (float)wx * (1.0f / 233.0f);
            float nz2 = 1.0f - nx * nx - ny * ny;
            float nz = (nz2 > 0.0f) ? sqrtf(nz2) : 0.0f;
            float ndl = nx * (-0.44f) + ny * (-0.54f) + nz * 0.717f;
            if (ndl < 0.0f) ndl = 0.0f;
            float n2 = ndl * ndl;
            float n4 = n2 * n2;
            float n8 = n4 * n4;
            float n12 = n8 * n4;
            float n32 = n8 * n8 * n8 * n8;
            float spec = n12 * 38.0f + n32 * n12 * 115.0f;
            int br = (int)(6.0f + ndl * 15.0f + spec);
            int bg = (int)(7.0f + ndl * 17.0f + spec);
            int bb = (int)(12.0f + ndl * 24.0f + spec * 1.1f);
            dst[x] = rgb565(br, bg, bb);

            /* White "8" medallion circle */
            float mdx = (float)x - mx;
            float md2 = mdx * mdx + mdy2;
            if (md2 <= med_r_lim2) {
                float md = sqrtf(md2);
                float cov = clampf(med_r + 1.0f - md, 0.0f, 1.0f);
                float shade = 1.0f - 0.16f * ((mdx + 22.0f) * (mdx + 22.0f) + (mdy + 28.0f) * (mdy + 28.0f)) * (1.0f / (med_r * med_r * 1.6f));
                shade = clampf(shade, 0.76f, 1.0f);
                int wr = (int)(242.0f * shade);
                int wg = (int)(244.0f * shade);
                int wb = (int)(248.0f * shade);

                /* Geometric bold classic "8" (two stacked rings, slightly wider bottom) */
                float top_d2 = mdx * mdx + (mdy + 26.0f) * (mdy + 26.0f);
                float bot_d2 = mdx * mdx + (mdy - 26.0f) * (mdy - 26.0f);
                float ink = 0.0f;
                if (top_d2 < 32.0f * 32.0f && top_d2 > 13.0f * 13.0f) {
                    float top_d = sqrtf(top_d2);
                    ink = fminf(clampf(31.5f - top_d, 0.0f, 1.0f),
                                clampf(top_d - 13.5f, 0.0f, 1.0f));
                }
                if (bot_d2 < 37.0f * 37.0f && bot_d2 > 16.0f * 16.0f) {
                    float bot_d = sqrtf(bot_d2);
                    float b_ink = fminf(clampf(36.5f - bot_d, 0.0f, 1.0f),
                                        clampf(bot_d - 16.5f, 0.0f, 1.0f));
                    if (b_ink > ink) ink = b_ink;
                }
                if (ink > 0.0f) {
                    wr = (int)(wr * (1.0f - ink) + 14.0f * ink);
                    wg = (int)(wg * (1.0f - ink) + 16.0f * ink);
                    wb = (int)(wb * (1.0f - ink) + 24.0f * ink);
                }

                blend_px(&dst[x], wr, wg, wb, (int)(cov * 255.0f));
            }
        }
    }
}

/* Signed distance to a downward-pointing equilateral triangle with slightly rounded corners */
static inline float tri_sdf(float px, float py, float rad)
{
    /* Vertices of downward equilateral triangle inscribed in circle of radius `rad`:
     *   V0 = (-s, -h), V1 = (+s, -h), V2 = (0, +rad)
     *   where h = 0.5 * rad, s = 0.8660254 * rad */
    const float h = 0.50f * rad;
    const float s3 = 0.8660254f;

    float d0 = -py - h;
    float d1 =  s3 * px + 0.5f * (py - rad);
    float d2 = -s3 * px + 0.5f * (py - rad);
    return fmaxf(d0, fmaxf(d1, d2));
}

static void draw_liquid_window(void)
{
    const float swirl_c = cosf(s->swirl_ang);
    const float swirl_s = sinf(s->swirl_ang);
    const float turb = (s->phase == EB_SHAKING)
                     ? (1.0f - 0.25f * (s->phase_t / SWIRL_DUR))
                     : (s->phase == EB_RISING ? (1.0f - s->tri_depth) * 0.65f : 0.08f);
    const bool do_turb = (turb > 0.05f);
    const float t_w1 = s->t_total * 4.5f;
    const float t_w2 = -s->t_total * 3.2f;

    /* Triangle transform & sentiment-tuned cobalt glow */
    bool show_tri = (s->phase == EB_RISING || s->phase == EB_REVEALED) && (s->tri_depth > 0.02f);
    float tri_ca = cosf(-s->tri_ang);
    float tri_sa = sinf(-s->tri_ang);
    float tri_r = 117.0f * s->tri_scale;
    float depth = s->tri_depth;

    sentiment_t sent = FORTUNES[s->ans_idx].sent;
    /* Classic Magic 8-Ball cobalt-blue die with subtle sentiment accent */
    float tr_base = (sent == SENT_POS) ? 20.0f : (sent == SENT_MAYBE ? 46.0f : 38.0f);
    float tg_base = (sent == SENT_POS) ? 56.0f : (sent == SENT_MAYBE ? 44.0f : 34.0f);
    float tb_base = (sent == SENT_POS) ? 168.0f : (sent == SENT_MAYBE ? 162.0f : 126.0f);

    float er_base = (sent == SENT_POS) ? 72.0f : (sent == SENT_MAYBE ? 118.0f : 112.0f);
    float eg_base = (sent == SENT_POS) ? 148.0f : (sent == SENT_MAYBE ? 116.0f : 86.0f);
    float eb_base = (sent == SENT_POS) ? 255.0f : (sent == SENT_MAYBE ? 255.0f : 220.0f);

    const int win_r2 = WIN_R * WIN_R;
    const float inv_win_r2 = 1.0f / (float)win_r2;
    const float inv_gl2 = 1.0f / (68.0f * 68.0f);

    int y0 = CY - WIN_R;
    int y1 = CY + WIN_R;
    int x0 = CX - WIN_R;
    int x1 = CX + WIN_R;

    for (int y = y0; y <= y1; y++) {
        int wy = y - CY;
        int wy2 = wy * wy;
        int span = (int)sqrtf((float)(win_r2 - wy2));
        int xa = CX - span;
        int xb = CX + span;
        if (xa < x0) xa = x0;
        if (xb > x1) xb = x1;

        uint16_t *dst = s_fb + y * W;
        float ly = (float)wy - s->tri_y;
        float gy = (float)wy + 54.0f;
        float gy2 = gy * gy;

        for (int x = xa; x <= xb; x++) {
            int wx = x - CX;
            int w2 = wx * wx + wy2;
            float u2 = (float)w2 * inv_win_r2; /* 0 center .. 1 rim */

            /* Deep midnight-indigo alcohol fluid with radial well depth */
            float well = 1.0f - u2 * 0.78f;
            float r = 4.0f + well * 10.0f;
            float g = 7.0f + well * 18.0f;
            float b = 22.0f + well * 52.0f;

            /* Fast LUT swirling fluid wisps during shake & emergence */
            if (do_turb) {
                float rx = (float)wx * swirl_c - (float)wy * swirl_s;
                float ry = (float)wx * swirl_s + (float)wy * swirl_c;
                float wisp = fast_sin(rx * 0.052f + fast_sin(ry * 0.044f) * 1.4f + t_w1);
                float wisp2 = fast_cos(ry * 0.062f - rx * 0.036f + t_w2);
                float wave = wisp * wisp2 + 0.35f;
                if (wave > 0.0f) {
                    wave *= turb * (1.0f - u2 * 0.65f);
                    r += wave * 18.0f;
                    g += wave * 42.0f;
                    b += wave * 105.0f;
                }
            }

            /* Inner recessed shadow near the circular rim */
            if (u2 > 0.64f) {
                float rim_ao = smoothstep(0.64f, 1.0f, u2);
                float ao = 1.0f - rim_ao * 0.68f;
                r *= ao; g *= ao; b *= ao;
            }

            /* Floating cobalt-blue fortune triangle */
            if (show_tri) {
                float lx = (float)wx - s->tri_x;
                float px = lx * tri_ca - ly * tri_sa;
                float py = lx * tri_sa + ly * tri_ca;

                float sd = tri_sdf(px, py, tri_r);
                if (sd < 9.0f) {
                    if (sd < 1.2f) {
                        float cov = clampf(1.0f - sd, 0.0f, 1.0f) * depth;
                        float bevel = smoothstep(-14.0f, -1.5f, sd);
                        float sheen = smoothstep(80.0f, -65.0f, py) * 0.25f;

                        float tr = tr_base * (0.86f + sheen) + (er_base - tr_base) * bevel * 0.72f;
                        float tg = tg_base * (0.86f + sheen) + (eg_base - tg_base) * bevel * 0.72f;
                        float tb = tb_base * (0.86f + sheen) + (eb_base - tb_base) * bevel * 0.72f;

                        if (sd > -4.8f && sd < -1.0f) {
                            float rim_k = (1.0f - fabsf(sd + 2.9f) * (1.0f / 1.9f)) * 0.55f;
                            tr += (er_base - tr) * rim_k;
                            tg += (eg_base - tg) * rim_k;
                            tb += (eb_base - tb) * rim_k;
                        }

                        r = r * (1.0f - cov) + tr * cov;
                        g = g * (1.0f - cov) + tg * cov;
                        b = b * (1.0f - cov) + tb * cov;
                    } else {
                        float glow = (1.0f - (sd - 1.2f) * (1.0f / 7.8f));
                        glow = glow * glow * depth * 0.42f;
                        r += er_base * glow * 0.35f;
                        g += eg_base * glow * 0.45f;
                        b += eb_base * glow * 0.65f;
                    }
                }
            }

            /* Curved glass dome specular reflection (no sqrtf) */
            float gx = (float)wx + 46.0f;
            float gd2 = gx * gx + gy2;
            if (gd2 < 68.0f * 68.0f) {
                float gl = 1.0f - gd2 * inv_gl2;
                float gl_val = gl * gl * gl * 36.0f;
                r += gl_val * 0.85f;
                g += gl_val * 0.92f;
                b += gl_val * 1.15f;
            }
            /* Thin bright top-left glass meniscus arc */
            if (u2 > 0.74f && u2 < 0.94f && wx < 25 && wy < 25) {
                float arc = (1.0f - fabsf(u2 - 0.84f) * 10.0f) *
                            clampf((-(float)wx - (float)wy) * (1.0f / 170.0f), 0.0f, 1.0f);
                if (arc > 0.0f) {
                    r += arc * 42.0f;
                    g += arc * 56.0f;
                    b += arc * 88.0f;
                }
            }

            dst[x] = rgb565((int)r, (int)g, (int)b);
        }
    }

    /* Overlay translucent bubbles floating in the liquid */
    for (int i = 0; i < MAX_BUBBLES; i++) {
        bubble_t *bub = &s->bubbles[i];
        if (bub->life <= 0.0f) continue;
        float lf = bub->life / bub->max_life;
        float fade = (lf < 0.25f) ? (lf / 0.25f) : (lf > 0.85f ? (1.0f - lf) / 0.15f : 1.0f);
        float a_max = bub->alpha * fade;
        if (a_max <= 0.02f) continue;

        int bx = CX + (int)bub->x;
        int by = CY + (int)bub->y;
        int ri = (int)ceilf(bub->r) + 1;
        for (int dy = -ri; dy <= ri; dy++) {
            int py = by + dy;
            if (py < y0 || py > y1) continue;
            uint16_t *row = s_fb + py * W;
            for (int dx = -ri; dx <= ri; dx++) {
                int px = bx + dx;
                if (px < x0 || px > x1) continue;
                int wx = px - CX, wy = py - CY;
                if (wx * wx + wy * wy > (WIN_R - 2) * (WIN_R - 2)) continue;
                float d = sqrtf((float)(dx * dx + dy * dy));
                if (d > bub->r + 0.8f) continue;
                float edge = clampf(bub->r + 0.5f - d, 0.0f, 1.0f);
                /* Hollow specular bubble ring */
                float rim = smoothstep(bub->r * 0.35f, bub->r * 0.92f, d);
                float spec = (dx < 0 && dy < 0 && d < bub->r * 0.65f) ? 0.65f : 0.0f;
                float alpha = edge * a_max * (0.28f + 0.62f * rim + spec);
                blend_px(&row[px], 150, 205, 255, (int)(clampf(alpha, 0.0f, 1.0f) * 255.0f));
            }
        }
    }
}

static void render_frame(void)
{
    if (!s || !s_fb || !s_base || !s_canvas) return;

    if (s->phase == EB_READY) {
        draw_ready_medallion();
    } else {
        draw_liquid_window();
    }

    /* Invalidate only the circular viewing window bounding box */
    lv_area_t area = {
        .x1 = CX - DIRTY_R,
        .y1 = CY - DIRTY_R,
        .x2 = CX + DIRTY_R,
        .y2 = CY + DIRTY_R,
    };
    lv_obj_invalidate_area(s_canvas, &area);
}

/* ── IMU Shake & Gravity Poll ────────────────────────────────── */
static void poll_imu(float dt)
{
    float ax = 0.0f, ay = 0.0f, az = 1000.0f;
    bool have = port_imu_accel3(&ax, &ay, &az);
    if (!have) return;

    if (!s->act_set) {
        s->act_ax = ax; s->act_ay = ay; s->act_az = az; s->act_set = true;
    } else if (fabsf(ax - s->act_ax) + fabsf(ay - s->act_ay) + fabsf(az - s->act_az) > 130.0f) {
        s->act_ax = ax; s->act_ay = ay; s->act_az = az;
        lv_display_trigger_activity(NULL);
    }

    /* 1.75C screen axes: screen_right = -ay, screen_down = -ax (mg) */
    float sx = -ay;
    float sy = -ax;
    s->grav_sx += (sx - s->grav_sx) * fminf(1.0f, dt * 8.0f);
    s->grav_sy += (sy - s->grav_sy) * fminf(1.0f, dt * 8.0f);

    if (s->imu_have_prev) {
        float dax = ax - s->prev_ax;
        float day = ay - s->prev_ay;
        float daz = az - s->prev_az;
        float jerk = sqrtf(dax * dax + day * day + daz * daz);

        if (jerk > 560.0f) {
            s->shake_energy += (jerk - 420.0f) * dt * 0.0065f;
        } else {
            s->shake_energy = fmaxf(0.0f, s->shake_energy - dt * 1.4f);
        }

        if (s->shake_energy > 0.75f && s->shake_cd <= 0.0f) {
            s->shake_energy = 0.0f;
            trigger_shake();
        }
    }
    s->prev_ax = ax; s->prev_ay = ay; s->prev_az = az;
    s->imu_have_prev = true;
}

/* ── Main Animation Tick ─────────────────────────────────────── */
static void tick_cb(lv_timer_t *t)
{
    (void)t;
    /* Never call lv_timer_set_period() inside a callback; skip work when off */
    if (launcher_screen_is_off()) return;
    if (!s || !s_canvas) return;

    uint32_t now_ms = port_micros() / 1000u;
    float dt = (s->last_tick_ms == 0) ? (TICK_MS / 1000.0f)
                                      : (float)(now_ms - s->last_tick_ms) / 1000.0f;
    s->last_tick_ms = now_ms;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.08f) dt = 0.08f;

    s->t_total += dt;
    s->phase_t += dt;
    if (s->shake_cd > 0.0f) s->shake_cd -= dt;

    poll_imu(dt);
    step_bubbles(dt);

    if (s->phase == EB_READY) {
        float tgt_x = clampf(s->grav_sx * 0.012f, -10.0f, 10.0f);
        float tgt_y = clampf(s->grav_sy * 0.012f, -10.0f, 10.0f);
        float dx = tgt_x - s->med_x;
        float dy = tgt_y - s->med_y;
        s->med_x += dx * fminf(1.0f, dt * 6.0f);
        s->med_y += dy * fminf(1.0f, dt * 6.0f);
        if (fabsf(dx) > 0.15f || fabsf(dy) > 0.15f || s->need_redraw) {
            render_frame();
            s->need_redraw = false;
        }
        return;
    }

    if (s->phase == EB_SHAKING) {
        s->swirl_ang += s->swirl_vel * dt;
        s->swirl_vel *= (1.0f - fminf(0.95f, dt * 1.1f));
        if ((rnd_u32() % 5u) == 0u) spawn_bubbles(1, 0.85f);

        if (s->phase_t >= SWIRL_DUR) {
            s->phase = EB_RISING;
            s->phase_t = 0.0f;
            spawn_bubbles(8, 0.55f);
        }
        render_frame();
        return;
    }

    if (s->phase == EB_RISING) {
        float u = clampf(s->phase_t / RISE_DUR, 0.0f, 1.0f);
        float ease = smoothstep(0.0f, 1.0f, u);

        s->swirl_ang += s->swirl_vel * dt * (1.0f - ease);
        s->tri_depth = ease;
        s->tri_scale = 0.56f + 0.44f * ease;

        /* Spring the floating triangle toward center & upright */
        float tgt_x = clampf(s->grav_sx * 0.014f, -10.0f, 10.0f);
        float tgt_y = clampf(s->grav_sy * 0.014f, -10.0f, 10.0f);
        s->tri_vx += ((tgt_x - s->tri_x) * 26.0f - s->tri_vx * 6.0f) * dt;
        s->tri_vy += ((tgt_y - s->tri_y) * 26.0f - s->tri_vy * 6.0f) * dt;
        s->tri_x += s->tri_vx * dt;
        s->tri_y += s->tri_vy * dt;

        s->tri_vang += ((0.0f - s->tri_ang) * 24.0f - s->tri_vang * 6.2f) * dt;
        s->tri_ang += s->tri_vang * dt;

        if (s_ans_lbl) {
            /* Fade text in over the second half of emergence */
            float topa = smoothstep(0.32f, 0.96f, u);
            lv_obj_set_style_text_opa(s_ans_lbl, (lv_opa_t)(topa * 255.0f), 0);
            lv_obj_align(s_ans_lbl, LV_ALIGN_CENTER,
                         (int)s->tri_x, (int)(s->tri_y - 18.0f));
        }

        if (u >= 1.0f) {
            s->phase = EB_REVEALED;
            s->phase_t = 0.0f;
            s->tri_depth = 1.0f;
            s->tri_scale = 1.0f;

            sentiment_t sent = FORTUNES[s->ans_idx].sent;
            if (sent == SENT_POS)        port_sfx_play(SFX_CHIME_BREAK, 0);
            else if (sent == SENT_MAYBE) port_sfx_play(SFX_PERK, 0);
            else                         port_sfx_play(SFX_SIGH, 0);

            if (s_hint_lbl) {
                lv_label_set_text(s_hint_lbl, "Shake or tap again");
                lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0x6D82B4), 0);
                lv_obj_set_style_text_opa(s_hint_lbl, 175, 0);
            }
        }
        render_frame();
        return;
    }

    /* EB_REVEALED: gentle buoyant liquid float + tilt drift */
    float bob_x = sinf(s->t_total * 1.35f) * 3.2f + clampf(s->grav_sx * 0.014f, -11.0f, 11.0f);
    float bob_y = cosf(s->t_total * 1.05f) * 3.2f + clampf(s->grav_sy * 0.014f, -11.0f, 11.0f);
    float bob_a = sinf(s->t_total * 0.85f) * 0.045f + clampf(s->grav_sx * 0.00012f, -0.09f, 0.09f);

    s->tri_vx += ((bob_x - s->tri_x) * 14.0f - s->tri_vx * 5.2f) * dt;
    s->tri_vy += ((bob_y - s->tri_y) * 14.0f - s->tri_vy * 5.2f) * dt;
    s->tri_x += s->tri_vx * dt;
    s->tri_y += s->tri_vy * dt;

    s->tri_vang += ((bob_a - s->tri_ang) * 12.0f - s->tri_vang * 5.0f) * dt;
    s->tri_ang += s->tri_vang * dt;

    if (s_ans_lbl) {
        lv_obj_set_style_text_opa(s_ans_lbl, LV_OPA_COVER, 0);
        lv_obj_align(s_ans_lbl, LV_ALIGN_CENTER,
                     (int)s->tri_x, (int)(s->tri_y - 18.0f));
    }

    /* Render at 25 FPS while gently bobbing to keep CPU & QSPI light */
    if ((++s->idle_frames & 1) == 0) {
        render_frame();
    }
}

/* ── Full-screen Tap Handler (ignores drags >= 60 px & handle) ── */
static void touch_cb(lv_event_t *e)
{
    if (!s) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *in = lv_indev_active();
    lv_point_t p = { CX, CY };
    if (in) lv_indev_get_point(in, &p);

    if (code == LV_EVENT_PRESSED) {
        if (launcher_handle_zone(p.x, p.y)) {
            s->touch_down = false;
            return;
        }
        s->touch_down = true;
        s->touch_moved = false;
        s->press_x = p.x;
        s->press_y = p.y;
    } else if (code == LV_EVENT_PRESSING) {
        if (!s->touch_down) return;
        int32_t dx = p.x - s->press_x;
        int32_t dy = p.y - s->press_y;
        if (dx * dx + dy * dy >= 60 * 60) {
            s->touch_moved = true;
        }
    } else if (code == LV_EVENT_RELEASED) {
        if (!s->touch_down) return;
        s->touch_down = false;
        int32_t dx = p.x - s->press_x;
        int32_t dy = p.y - s->press_y;
        if (s->touch_moved || dx * dx + dy * dy >= 60 * 60) return;
        trigger_shake();
    }
}

/* ── App Lifecycle ───────────────────────────────────────────── */
static void enter(lv_obj_t *root)
{
    port_crumb(CRUMB_GAME);

    s = (eb_state_t *)port_big_alloc(sizeof(eb_state_t));
    if (!s) {
        lv_obj_t *err = lv_label_create(root);
        lv_label_set_text(err, "Out of memory");
        lv_obj_set_style_text_color(err, lv_color_white(), 0);
        lv_obj_center(err);
        return;
    }
    memset(s, 0, sizeof(*s));
    for (int i = 0; i < 256; i++) {
        s->sin_lut[i] = sinf((float)i * (float)(2.0 * M_PI / 256.0));
    }
    s->rng = port_micros() ^ 0x8B411E8Fu;
    if (s->rng == 0) s->rng = 0x8B411E8Fu;
    s->prev_ans_idx = -1;
    s->phase = EB_READY;
    s->need_redraw = true;

    const size_t fb_bytes = (size_t)W * H * sizeof(uint16_t);
    s_base = (uint16_t *)port_big_alloc(fb_bytes);
    s_fb   = (uint16_t *)port_big_alloc(fb_bytes);
    if (!s_base || !s_fb) {
        if (s_fb)   { port_big_free(s_fb);   s_fb = NULL; }
        if (s_base) { port_big_free(s_base); s_base = NULL; }
        port_big_free(s); s = NULL;
        lv_obj_t *err = lv_label_create(root);
        lv_label_set_text(err, "Out of memory");
        lv_obj_set_style_text_color(err, lv_color_white(), 0);
        lv_obj_center(err);
        return;
    }

    port_perf_hold(true);
    s->perf_held = true;

    bake_sphere_base(s_base);
    memcpy(s_fb, s_base, fb_bytes);

    s_canvas = lv_canvas_create(root);
    lv_canvas_set_buffer(s_canvas, s_fb, W, H, LV_COLOR_FORMAT_RGB565);
    lv_obj_center(s_canvas);
    lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_canvas, touch_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_canvas, touch_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_canvas, touch_cb, LV_EVENT_RELEASED, NULL);

    /* Fortune answer label centered inside the downward cobalt triangle */
    s_ans_lbl = lv_label_create(root);
    lv_label_set_text(s_ans_lbl, "");
    lv_obj_set_width(s_ans_lbl, 150);
    lv_label_set_long_mode(s_ans_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_ans_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ans_lbl, lv_color_hex(0xE8F4FF), 0);
    lv_obj_set_style_text_align(s_ans_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(s_ans_lbl, 1, 0);
    lv_obj_set_style_text_opa(s_ans_lbl, 0, 0);
    lv_obj_align(s_ans_lbl, LV_ALIGN_CENTER, 0, -18);
    lv_obj_remove_flag(s_ans_lbl, LV_OBJ_FLAG_CLICKABLE);

    /* Subtle prompt cleanly above the bottom home handle zone */
    s_hint_lbl = lv_label_create(root);
    lv_label_set_text(s_hint_lbl, "Shake or tap");
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0x7C8BA8), 0);
    lv_obj_set_style_text_opa(s_hint_lbl, 195, 0);
    lv_obj_align(s_hint_lbl, LV_ALIGN_CENTER, 0, 168);
    lv_obj_remove_flag(s_hint_lbl, LV_OBJ_FLAG_CLICKABLE);

    render_frame();
    s->need_redraw = false;

    s_timer = lv_timer_create(tick_cb, TICK_MS, NULL);
}

static void leave(void)
{
    if (s_timer) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    /* Always delete the canvas BEFORE freeing its backing PSRAM buffer */
    if (s_canvas) {
        if (lv_obj_is_valid(s_canvas)) lv_obj_delete(s_canvas);
        s_canvas = NULL;
    }
    if (s_fb) {
        port_big_free(s_fb);
        s_fb = NULL;
    }
    if (s_base) {
        port_big_free(s_base);
        s_base = NULL;
    }
    if (s) {
        if (s->perf_held) port_perf_hold(false);
        port_big_free(s);
        s = NULL;
    }
    s_ans_lbl = NULL;
    s_hint_lbl = NULL;
}

static lv_color_t tint(void) { return lv_color_hex(0x3B7CFF); }

const badge_app_t app_eightball = {
    .name       = "8-Ball",
    .art        = &app_icon_eightball,
    .icon       = LV_SYMBOL_EYE_OPEN,
    .tint       = tint,
    .radio      = RADIO_OFF,
    .keep_awake = false,
    .enter      = enter,
    .leave      = leave,
};

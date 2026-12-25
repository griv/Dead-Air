/* DEAD AIR: the picture. Black, white and grey only; runs in the main loop (no audio-interrupt rules, but -O2 and
 * single precision all the same).
 *
 *   vid_frame  (once a frame, 120 x 120): the ghost picture for the channel, mixed with coarse snow and fed back
 *              through the last frame slightly zoomed and rotated (the FEEDBACK knob); then the per-row effects for
 *              240 rows: the power collapse, vertical hold, the glitches, tearing from the sound, the hum bar,
 *              scanlines and the held keys' interference bars; and the text masks.
 *   vid_rows   (a strip at a time, 240 x 240): those applied, with fine snow per pixel and the text on top.
 *
 * No full-screen flashing faster than 3 a second: every change of the whole picture's brightness goes through one
 * slew (a swing from black to white takes at least 0.3 s), the negative picture fades in and out at the same pace,
 * and a dropout blacks out bands that cover less than a quarter of the screen. */
#include "video.h"
#include "plat.h"
#include "fastmath.h"

#define VW 120u
#define VH 120u
#define SW 240u
#define SH 240u
#define TROWS 240u                       /* the text's masks: the whole screen (the popup at the foot, the title in the middle) */
#define TBASE 0u

static uint8_t field[2][VW * VH] PLAT_POOL;
static uint8_t pic[VW * VH] PLAT_POOL;
static uint8_t tfill[TROWS][SW / 8u] PLAT_POOL, tline[TROWS][SW / 8u] PLAT_POOL;

enum { GL_NONE, GL_STUTTER, GL_REVERSE, GL_DROP, GL_CRUSH, GL_SLIP };   /* (engine.h's) */

static struct {
    uint32_t cur, frame, rng, ms, last_ms;
    int16_t rowsrc[SH], rowoff[SH], rowadd[SH];
    uint16_t rowmul[SH];
    int16_t colsrc[SW];
    uint8_t cols_id, crush, mirror, text_rows[TROWS];
    int32_t grain;                       /* fine snow, Q8 */
    float inv, roll, hum, dmean, fmean;
    uint32_t pic_built, mean, sum, sum_n, line_mode, line_was;
    uint32_t gseq, stut_tick;
    int32_t stut_dx;
    int32_t g0, gh, drop_y[3], drop_h[3], tear_y, tear_h, tear_dx;
    uint32_t tear_until;
    float text_a;
    int16_t trow[SH], txo[SH];           /* the text: each screen row's mask row (-1 none) and its sideways shift */
    int32_t techo;                       /* the text's faint echo to the right (VHS ringing), pixels; 0 none */
    uint32_t tg_next, tg_until, tg_kind; /* the title's own glitches: when the next comes, how long it lasts, what */
    int32_t tg_y, tg_h, tg_dx;
    int32_t diag;                        /* the interference's fine diagonal: its strength */
    int32_t moff;                        /* the flash guard's offset: holds the whole picture's brightness back */
    uint32_t diag_k;
    uint16_t lut[256];
} V;

static inline uint32_t rnd(void)
{
    V.rng = V.rng * 1664525u + 1013904223u;
    return V.rng;
}
static inline uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}
static inline int32_t clamp255(int32_t v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

void vid_init(void)
{
    uint32_t i;
    for (i = 0; i < 256u; i++) {         /* grey: a touch of gamma so the dark end has room */
        float f = (float)i * (1.0f / 255.0f);
        uint32_t g = (uint32_t)(255.0f * fm_powf(f + 1e-6f, 1.12f) + 0.5f);
        uint32_t c = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3);
        V.lut[i] = (uint16_t)((c >> 8) | (c << 8));
    }
    V.rng = 0x31415926u;
    V.pic_built = 0xFFFFFFFFu;
    V.dmean = 60.0f;
}

/* ------------------------------------------------------------- pictures --- */
/* each a 120 x 120 brightness image, 0..255 */

static void pic_testcard(void)
{
    uint32_t x, y;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            int32_t dx = (int32_t)x - 60, dy = (int32_t)y - 60, r2 = dx * dx + dy * dy, v = 120;
            if (x % 12u == 5u || y % 12u == 5u)
                v = 190;
            if (x < 6u || x >= 114u || y < 6u || y >= 114u)
                v = ((x / 6u + y / 6u) & 1u) ? 225 : 18;
            if (r2 < 47 * 47) {
                if (y < 40u)                              /* a step wedge */
                    v = 18 + (int32_t)(((x + 2u) / 17u) % 7u) * 36;
                else if (y < 52u)                         /* a multiburst, finer to the right */
                    v = 128 + (int32_t)(105.0f * fm_sin_turns((float)x * (0.04f + (float)x * 0.0035f)));
                else if (y < 70u) {
                    v = 175;
                    if (dx == 0 || dy == 0 || dx == 1 || dy == 1)
                        v = 10;
                    if (r2 > 9 * 9 && r2 < 11 * 11)
                        v = 250;
                } else if (y < 82u)
                    v = ((x / 8u) & 1u) ? 232 : 16;
                else
                    v = 30 + (int32_t)x * 2 - (x > 60u ? ((int32_t)x - 60) * 2 : 0);
                if (r2 > 45 * 45)
                    v = 240;
            }
            pic[y * VW + x] = (uint8_t)clamp255(v);
        }
}

static void pic_bars(uint32_t seed)
{
    static const uint8_t L[8] = {235, 206, 170, 145, 110, 85, 50, 16};
    uint32_t x, y;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            uint32_t b = x * 8u / VW;
            int32_t v;
            if (y < 88u)
                v = L[(seed & 1u ? 7u - b : b) & 7u];   /* (the second bars channel: reversed) */
            else if (y < 98u)
                v = (b & 1u) ? 16 : L[7u - b];
            else if (x < 22u)
                v = 235;
            else if (x < 44u)
                v = 10;
            else if (x < 66u)
                v = 120;
            else
                v = (x / 4u) & 1u ? 30 : 4;
            pic[y * VW + x] = (uint8_t)v;
        }
}

static void pic_data(uint32_t bits, uint32_t t, uint32_t seed)
{
    uint32_t x, y, scroll = t / 420u;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++)
            pic[y * VW + x] = 16;
    for (x = 4; x < 116u; x++)                         /* a header that ticks along */
        for (y = 4; y < 11u; y++)
            pic[y * VW + x] = (uint8_t)(((x + t / 60u) / 7u) % 5u == 0u ? 60 : 200);
    for (y = 0; y < 11u; y++) {
        uint32_t row = y + scroll, h = hash32(row * 2654435761u + seed * 97u) ^ bits;
        uint32_t c;
        for (c = 0; c < 12u; c++) {
            uint32_t on = (h >> (c + (row & 3u))) & 1u, x0 = 5u + c * 9u, y0 = 16u + y * 9u, i, j;
            if (y == 10u)                              /* the newest row: the pattern on the air */
                on = (bits >> ((c + t / 90u) & 15u)) & 1u;
            for (j = 0; j < 7u; j++)
                for (i = 0; i < 7u; i++)
                    pic[(y0 + j) * VW + x0 + i] = (uint8_t)(on ? 215 : 42);
        }
    }
}

static void pic_scope(const volatile float *s, uint32_t n)
{
    uint32_t x, y, i;
    float pk = 0.15f, k;
    int32_t py = 60;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            int32_t v = 14;
            if (x % 15u == 0u || y % 15u == 0u)
                v = 46;
            if (x == 60u || y == 60u)
                v = 76;
            pic[y * VW + x] = (uint8_t)v;
        }
    for (i = 0; i < n; i++)
        pk = fm_maxf(pk, fm_fabsf(s[i]));
    k = 46.0f / pk;
    for (x = 0; x < VW; x++) {
        int32_t yy = 60 - (int32_t)(s[x * n / VW] * k), a, b, j;
        yy = yy < 2 ? 2 : yy > 117 ? 117 : yy;
        a = x ? (py < yy ? py : yy) : yy;
        b = x ? (py < yy ? yy : py) : yy;
        for (j = a - 1; j <= b + 1; j++)
            if (j >= 0 && j < (int32_t)VH)
                pic[(uint32_t)j * VW + x] = (uint8_t)(j >= a && j <= b ? 255 : 150);
        py = yy;
    }
}

/* ------------------------------------------------------- line feedback --- */
/* The analogue pictures, after griv's own clips of analogue video feedback (ref/: horizon, dune, coast): nearly all
 * of their structure runs across the screen (measured: brightness varies 3 to 7 times more down than across), in fine
 * lines, few greys, slow drift. They are worked out at the screen's full 240 rows (single lines matter) by 120
 * across, in the field's two halves taken as one buffer, each row from the row above it last frame: a camera on its
 * own monitor, the picture slipping down a line a pass and fading. */
#define LH 240u
static float ljit[LH];                                 /* each row's own gain: the fine lines' texture */

static void line_jitter(uint32_t t)
{
    uint32_t y;
    for (y = 0; y < LH; y++) {
        float target = (float)((int32_t)(hash32(y * 2654435761u + (t / 1500u) * 97u + y) & 255u) - 128) * (1.0f / 128.0f);
        ljit[y] += (target - ljit[y]) * 0.02f;
    }
}

/* horizon: dark above, a bright edge a third down, its echoes fading below; held keys put more edges in */
static void line_horizon(uint8_t *ab, const vid_in_t *in, uint32_t t)
{
    float e = 80.0f + 6.0f * fm_sin_turns((float)t * 0.00005f) + 2.5f * fm_sin_turns((float)t * 0.00021f) +
              in->degauss * 14.0f * fm_sin_turns((float)t * 0.004f), bright = 200.0f + 50.0f * in->level;
    float decay = fm_minf(0.996f, 0.976f + 0.015f * in->feedback + 0.003f * in->fb_energy);   /* (horizon's clip: 0.989 a row) */
    int32_t ei = (int32_t)e, y, x, k;
    int32_t extra[VID_NBARS];
    for (k = 0; k < VID_NBARS; k++)                    /* the keys' edges, lower for lower notes */
        extra[k] = in->bar_lvl[k] > 0.05f ? ei + 14 + (int32_t)fm_clampf(150.0f - 40.0f * fm_log2f(in->bar_hz[k] * 0.01f + 1e-3f), 4.0f, 140.0f) : -1;
    for (y = (int32_t)LH - 1; y >= 0; y--) {
        uint8_t *row = ab + (uint32_t)y * VW;
        const uint8_t *up = y ? row - VW : row;
        float g = decay * (1.0f + 0.045f * ljit[y]);
        for (x = 0; x < (int32_t)VW; x++) {
            float shade = 1.0f - 0.09f * (((float)x - 60.0f) * (1.0f / 60.0f)) * (((float)x - 60.0f) * (1.0f / 60.0f)), v;
            if (y < ei - 34)
                v = 1.0f;
            else if (y < ei)                           /* a faint glow above the edge */
                v = bright * 0.3f * fm_exp2f((float)(y - ei) * 0.16f) * shade;
            else if (y <= ei + 1)
                v = bright * shade;
            else {
                v = (float)up[x] * g;
                for (k = 0; k < VID_NBARS; k++)
                    if (extra[k] >= 0 && (y == extra[k] || y == extra[k] + 1))
                        v = fm_maxf(v, bright * (0.35f + 0.5f * in->bar_lvl[k]) * shade);
            }
            row[x] = (uint8_t)clamp255((int32_t)v);
        }
    }
}

/* dune: white above, then a ramp of fine, slightly tilted lines that shimmer, deeper and darker down the screen */
static void line_dune(uint8_t *ab, const vid_in_t *in, uint32_t t)
{
    float e = 62.0f + 4.0f * fm_sin_turns((float)t * 0.00004f), slope = 0.012f + 0.03f * in->level, k = 0.19f, top = 0.0f;
    uint32_t y, x, i;
    for (i = 0; i < VID_NBARS; i++)                    /* the highest key held tightens the lines */
        if (in->bar_lvl[i] > top) {
            top = in->bar_lvl[i];
            k = 0.19f + 0.07f * fm_clampf(fm_log2f(in->bar_hz[i] * (1.0f / 110.0f) + 1e-3f), 0.0f, 3.0f) * top;
        }
    static float wv[VW];
    for (x = 0; x < VW; x++)                           /* the shimmer, by column: once a frame */
        wv[x] = slope * ((float)x - 60.0f) + 0.35f * fm_sin_turns((float)x * 0.012f + (float)t * 0.0009f) +
                0.12f * fm_sin_turns((float)x * 0.031f - (float)t * 0.0017f);
    for (y = 0; y < LH; y++) {
        uint8_t *row = ab + y * VW;
        float d = ((float)y - e) * (1.0f / (226.0f - e)), env = 252.0f - 175.0f * fm_clampf(d, 0.0f, 1.0f);
        float amt = 0.15f + 0.72f * fm_clampf(d, 0.0f, 1.0f);
        for (x = 0; x < VW; x++) {
            float v;
            if (y < 10u || y >= 228u)
                v = 3.0f;                              /* (the blanking at top and bottom) */
            else if ((float)y < e)
                v = 249.0f;
            else {
                float ph = ((float)y - e) * k + wv[x] + 0.5f * ljit[y];
                float c = fm_clampf((fm_sin_turns(ph) - 0.35f) * 1.9f, 0.0f, 1.0f);   /* (thin bright lines) */
                v = env * (1.0f - amt * (1.0f - c));
                v = 0.65f * v + 0.35f * (float)row[x];  /* (a little persistence: the shimmer is smooth) */
            }
            row[x] = (uint8_t)clamp255((int32_t)v);
        }
    }
}

/* night: dashes born at the top from the packets on the air, falling and fading, two rows a pass */
static void line_night(uint8_t *ab, const vid_in_t *in, uint32_t t)
{
    uint32_t c = in->bits & 0xFFFFu, pop = 0, i, births;
    int32_t y, x;
    float decay = fm_minf(0.992f, 0.968f + 0.022f * in->feedback);
    while (c) {
        pop += c & 1u;
        c >>= 1;
    }
    for (y = (int32_t)LH - 1; y >= 0; y--) {
        uint8_t *row = ab + (uint32_t)y * VW;
        const uint8_t *up = y >= 2 ? row - 2u * VW : 0;
        float g = decay * (1.0f + 0.03f * ljit[y]);
        if (y < 3 || y >= 236) {
            for (x = 0; x < (int32_t)VW; x++)
                row[x] = 2;
            continue;
        }
        for (x = 0; x < (int32_t)VW; x++) {
            int32_t sx = x + ((y & 7) == 0 ? 1 : 0);   /* (a slow drift sideways as they fall) */
            row[x] = (uint8_t)(up ? (float)up[sx < (int32_t)VW ? sx : x] * g : 4.0f);
        }
    }
    births = (pop * (uint32_t)(2.0f + 10.0f * in->level)) / 6u + 1u;
    for (i = 0; i < births; i++) {                     /* new dashes, near the top */
        uint32_t h = hash32(t * 2654435761u + i * 40503u), ry = 4u + h % 26u, len = 3u + (h >> 8) % 16u, rx = (h >> 14) % VW, j;
        uint8_t v = (uint8_t)(150u + (h >> 22) % 100u);
        for (j = 0; j < len && rx + j < VW; j++)
            ab[ry * VW + rx + j] = v;
    }
}

/* coast (and night: the same in negative, its dashes from the packets on the air): a flat light field, and under the
 * horizon a band of dark dashes in two greys, swept by diagonal streaks that cross in V shapes, fading back to light */
static void line_coast(uint8_t *ab, const vid_in_t *in, uint32_t t, int night)
{
    float h = 106.0f + 4.0f * fm_sin_turns((float)t * 0.00007f), f = 1.0f / 38.0f, top = 0.0f;
    float dens0 = 0.55f + 0.7f * in->level;
    uint32_t y, x, i, bits = in->bits;
    for (i = 0; i < VID_NBARS; i++)                    /* a key held: the streaks closer together */
        if (in->bar_lvl[i] > top) {
            top = in->bar_lvl[i];
            f = (1.0f / 38.0f) * (1.0f + 0.6f * fm_clampf(fm_log2f(in->bar_hz[i] * (1.0f / 110.0f) + 1e-3f), 0.0f, 3.0f) * top);
        }
    if (night) {
        uint32_t c = bits & 0xFFFFu, pop = 0;
        while (c) {
            pop += c & 1u;
            c >>= 1;
        }
        dens0 *= 0.45f + (float)pop * (1.0f / 14.0f);
    }
    static float cs1[VW], cc1[VW], cs2[VW], cc2[VW];
    for (x = 0; x < VW; x++) {                         /* the streaks' columns: sin(a + b) = sin a cos b + cos a sin b */
        float a1 = (float)x * f - (float)t * 0.00010f, a2 = (float)x * f + (float)t * 0.00013f;
        cs1[x] = fm_sin_turns(a1);
        cc1[x] = fm_sin_turns(a1 + 0.25f);
        cs2[x] = fm_sin_turns(a2);
        cc2[x] = fm_sin_turns(a2 + 0.25f);
    }
    for (y = 0; y < LH; y++) {
        uint8_t *row = ab + y * VW;
        float d = (float)y - h, dens = d < 0.0f ? 0.0f : fm_exp2f(-d * (1.0f / 30.0f)) * dens0;
        float rs = fm_sin_turns(d * (1.0f / 14.0f)), rc = fm_sin_turns(d * (1.0f / 14.0f) + 0.25f);
        uint32_t seg = 3u + hash32(y * 7919u) % 13u, off = hash32(y * 104729u) % 64u;
        uint32_t slow = (t + (hash32(y + 77u) & 1023u)) / 380u;
        for (x = 0; x < VW; x++) {
            float v = 236.0f;
            if (y < 2u || y >= 236u)
                v = 8.0f;
            else if (d >= 0.0f && d < 2.0f)
                v = 160.0f;                            /* the horizon itself */
            else if (dens > 0.004f) {
                float m1 = 0.5f + 0.5f * (cs1[x] * rc + cc1[x] * rs);
                float m2 = 0.5f + 0.5f * (cs2[x] * rc - cc2[x] * rs);
                float m = fm_maxf(m1, m2), n;
                uint32_t sid = (x + off) / seg, hv = hash32(y * 131u + sid * 2246822519u + slow * 3266489917u);
                if (night)
                    hv ^= (bits >> (sid & 15u) & 1u) ? 0u : 0x80000000u;
                n = (float)(hv >> 8) * (1.0f / 16777216.0f);
                m = m * m * m;
                if (n < dens * m * 1.7f)
                    v = n < dens * m * 0.8f ? 96.0f : 168.0f;   /* (the clip's two greys) */
            }
            if (night && y >= 2u && y < 236u)          /* (the blanking stays black) */
                v = 250.0f - v;
            row[x] = (uint8_t)v;
        }
    }
}

/* the crosshatch: an engineer's convergence grid, white lines and dots on black, bowing with the sound */
static void pic_grid(uint32_t t, float level)
{
    uint32_t x, y;
    float bow = 0.0009f + 0.004f * level + 0.0008f * fm_sin_turns((float)t * 0.00013f);
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            float dx = (float)x - 59.5f, dy = (float)y - 59.5f, r2 = dx * dx + dy * dy;
            float k = 1.0f + bow * r2 * 0.01f, gx = dx * k + 59.5f, gy = dy * k + 59.5f;   /* (pincushion) */
            int32_t ix = (int32_t)(gx + 600.0f) % 15, iy = (int32_t)(gy + 600.0f) % 15, v = 8;
            if (ix == 7 || iy == 7)
                v = 190;
            if (ix >= 6 && ix <= 8 && iy >= 6 && iy <= 8 && ((ix == 7) != (iy == 7)))
                v = 120;
            if ((ix == 0 || ix == 14) && (iy == 0 || iy == 14))
                v = 230;                               /* the dots between the lines */
            if (r2 > 44.0f * 44.0f && r2 < 46.0f * 46.0f)
                v = 160;
            if (fm_fabsf(dx) < 4.0f && fm_fabsf(dy) < 4.0f)
                v = fm_fabsf(dx) > 2.5f || fm_fabsf(dy) > 2.5f ? 250 : 8;
            pic[y * VW + x] = (uint8_t)v;
        }
}

/* ridges: the last sixteen waveforms stacked back to front, each hiding the ones behind it */
#define NRIDGE 16u
static int8_t ridge[NRIDGE][VW];
static uint32_t ridge_w, ridge_t;
static void pic_ridges(const volatile float *s, uint32_t n, uint32_t t)
{
    uint32_t x, y, i;
    float pk = 0.1f;
    if (t - ridge_t >= 90u) {                          /* a new line about 11 times a second */
        ridge_t = t;
        for (i = 0; i < n; i++)
            pk = fm_maxf(pk, fm_fabsf(s[i]));
        for (x = 0; x < VW; x++)
            ridge[ridge_w][x] = (int8_t)fm_clampf(s[x * n / VW] / pk * 100.0f, -127.0f, 127.0f);
        ridge_w = (ridge_w + 1u) % NRIDGE;
    }
    for (y = 0; y < VH * VW; y++)
        pic[y] = 6;
    for (i = 0; i < NRIDGE; i++) {                     /* the oldest first, at the back */
        const int8_t *r = ridge[(ridge_w + i) % NRIDGE];
        int32_t base = 26 + (int32_t)i * 5, amp = 6 + (int32_t)i, bright = 70 + (int32_t)i * 11;
        float edge;
        for (x = 0; x < VW; x++) {
            int32_t ly, j;
            edge = 1.0f - fm_fabsf((float)x - 59.5f) * (1.0f / 60.0f);   /* (calm at the sides, as the record's) */
            ly = base - (int32_t)((float)r[x] * (float)amp * edge * (1.0f / 100.0f));
            ly = ly < 0 ? 0 : ly > 118 ? 118 : ly;
            for (j = ly + 1; j <= base + 8 && j < (int32_t)VH; j++)
                pic[(uint32_t)j * VW + x] = 6;          /* what is behind, hidden */
            pic[(uint32_t)ly * VW + x] = (uint8_t)bright;
        }
    }
}

/* closedown: the station clock, the second hand sweeping on towards midnight */
static void pic_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t w, uint8_t v)
{
    int32_t n = (x1 > x0 ? x1 - x0 : x0 - x1) + (y1 > y0 ? y1 - y0 : y0 - y1) + 1, i;
    for (i = 0; i <= n; i++) {
        int32_t x = x0 + (x1 - x0) * i / n, y = y0 + (y1 - y0) * i / n;
        uint32_t a, b;
        for (b = 0; b < w; b++)
            for (a = 0; a < w; a++)
                if ((uint32_t)(x + (int32_t)a) < VW && (uint32_t)(y + (int32_t)b) < VH)
                    pic[(uint32_t)(y + (int32_t)b) * VW + (uint32_t)(x + (int32_t)a)] = v;
    }
}
static void pic_clock(uint32_t t)
{
    uint32_t x, y, i, sec = 23u * 3600u + 58u * 60u + 30u + t / 1000u;   /* (from 23:58:30 at power-on) */
    float fs = (float)(sec % 60u) + (float)(t % 1000u) * 0.001f, fm = (float)((sec / 60u) % 60u) + fs / 60.0f;
    float fh = (float)((sec / 3600u) % 12u) + fm / 60.0f;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            int32_t dx = (int32_t)x - 60, dy = (int32_t)y - 60, r2 = dx * dx + dy * dy;
            pic[y * VW + x] = (uint8_t)(r2 < 40 * 40 ? 22 : 8);
        }
    for (i = 0; i < 60u; i++) {                        /* the ring of seconds, lit up to now */
        float a = (float)i / 60.0f;
        int32_t px = 59 + (int32_t)(50.0f * fm_sin_turns(a)), py = 59 - (int32_t)(50.0f * fm_sin_turns(a + 0.25f));
        uint8_t v = (float)i <= fs ? 235 : 50;
        pic_line(px, py, px, py, 2, v);
    }
    for (i = 0; i < 12u; i++) {                        /* the hours */
        float a = (float)i / 12.0f, sa = fm_sin_turns(a), ca = fm_sin_turns(a + 0.25f);
        pic_line(60 + (int32_t)(33.0f * sa), 60 - (int32_t)(33.0f * ca), 60 + (int32_t)(39.0f * sa), 60 - (int32_t)(39.0f * ca),
                 i % 3u ? 1u : 2u, 200);
    }
    pic_line(60, 60, 60 + (int32_t)(20.0f * fm_sin_turns(fh / 12.0f)), 60 - (int32_t)(20.0f * fm_sin_turns(fh / 12.0f + 0.25f)), 3, 230);
    pic_line(60, 60, 60 + (int32_t)(31.0f * fm_sin_turns(fm / 60.0f)), 60 - (int32_t)(31.0f * fm_sin_turns(fm / 60.0f + 0.25f)), 2, 230);
    pic_line(60, 60, 60 + (int32_t)(36.0f * fm_sin_turns(fs / 60.0f)), 60 - (int32_t)(36.0f * fm_sin_turns(fs / 60.0f + 0.25f)), 1, 255);
    pic_line(58, 58, 58, 58, 5, 250);
}

/* the title card: DEAD AIR (the words are text masks, text_masks; this is the ring behind them) */
static void pic_text(int32_t x, int32_t y, uint32_t s, const char *t, uint8_t v);
static void pic_title(void)
{
    uint32_t x, y;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            int32_t dx = (int32_t)x - 60, dy = (int32_t)y - 60, r2 = dx * dx + dy * dy;
            pic[y * VW + x] = (uint8_t)(r2 > 50 * 50 && r2 < 53 * 53 ? 150 : 6);
        }
    for (x = 36; x < 84u; x++)                       /* (a rule under the words) */
        pic[74u * VW + x] = 90;
}

/* ---------------------------------------------------------------- text --- */
/* a chunky 5 x 7 face, drawn in blocks: the VCR's on-screen display */
static const uint8_t GLYPH[][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},   /* 0 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},   /* 2 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},   /* 4 5 */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},   /* 6 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},   /* 8 9 */
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},   /* A B */
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C},   /* C D */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},   /* E F */
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},   /* G H */
    {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},   /* I J */
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},   /* K L */
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},   /* M N */
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},   /* O P */
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},   /* Q R */
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},   /* S T */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},   /* U V */
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},   /* W X */
    {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F},   /* Y Z */
    {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}, {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00},   /* + - */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}, {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00},   /* . : */
    {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}, {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03},   /* / % */
};

static const uint8_t *glyph(char c)
{
    if (c >= '0' && c <= '9')
        return GLYPH[c - '0'];
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z')
        return GLYPH[10 + c - 'A'];
    switch (c) {
    case '+': return GLYPH[36];
    case '-': return GLYPH[37];
    case '.': return GLYPH[38];
    case ':': return GLYPH[39];
    case '/': return GLYPH[40];
    case '%': return GLYPH[41];
    default: return 0;
    }
}

static void pic_text(int32_t x, int32_t y, uint32_t sc, const char *t, uint8_t v)   /* into the 120 x 120 picture */
{
    for (; t && *t; t++) {
        const uint8_t *g = glyph(*t);
        uint32_t r, c, i, j;
        if (g)
            for (r = 0; r < 7u; r++)
                for (c = 0; c < 5u; c++)
                    if (g[r] >> (4u - c) & 1u)
                        for (j = 0; j < sc; j++)
                            for (i = 0; i < sc; i++) {
                                int32_t px = x + (int32_t)(c * sc + i), py = y + (int32_t)(r * sc + j);
                                if ((uint32_t)px < VW && (uint32_t)py < VH)
                                    pic[(uint32_t)py * VW + (uint32_t)px] = v;
                            }
        x += (int32_t)(6u * sc);
    }
}

static inline void mset(uint8_t (*m)[SW / 8u], int32_t x, int32_t y)
{
    y -= (int32_t)TBASE;
    if (x >= 0 && x < (int32_t)SW && y >= 0 && y < (int32_t)TROWS) {
        m[y][(uint32_t)x >> 3] |= (uint8_t)(1u << ((uint32_t)x & 7u));
        V.text_rows[y] = 1;
    }
}

static void mrect(int32_t x, int32_t y, int32_t w, int32_t h)   /* a block, and its black edge */
{
    int32_t i, j;
    for (j = -2; j < h + 2; j++)
        for (i = -2; i < w + 2; i++) {
            if (i >= 0 && i < w && j >= 0 && j < h)
                mset(tfill, x + i, y + j);
            else if (i >= -1 && j >= -1 && i <= w && j <= h + 1)
                mset(tline, x + i, y + j);
            else if (i > 0 && j > 0)                   /* (a shadow to the lower right) */
                mset(tline, x + i, y + j);
        }
}

static int32_t mtext(int32_t x, int32_t y, uint32_t s, const char *t)   /* scale s: blocks of s x s */
{
    for (; t && *t; t++) {
        const uint8_t *g = glyph(*t);
        uint32_t r, c;
        if (g)
            for (r = 0; r < 7u; r++)
                for (c = 0; c < 5u; c++)
                    if (g[r] >> (4u - c) & 1u)
                        mrect(x + (int32_t)(c * s), y + (int32_t)(r * s), (int32_t)s, (int32_t)s);
        x += (int32_t)(6u * s);
    }
    return x;
}

static void text_masks(const vid_in_t *in)
{
    uint32_t i;
    for (i = 0; i < TROWS; i++) {
        uint32_t k;
        if (!V.text_rows[i])
            continue;
        for (k = 0; k < SW / 8u; k++)
            tfill[i][k] = tline[i][k] = 0;
        V.text_rows[i] = 0;
    }
    if (in->title_card > 0.5f) {                       /* the title, in the chunky face, crisp over the picture */
        V.text_a = 1.0f;
        mtext(26, 106, 4, "DEAD AIR");
        return;
    }
    V.text_a = in->text_alpha;
    if (V.text_a <= 0.0f || !in->title)
        return;
    {   /* bottom-aligned: the block (title, value, bar) ends 14 rows above the screen's foot */
        int32_t end = in->bar >= 0 || in->bar == -2 ? 80 : in->value && in->value[0] ? 58 : 35, oy = 226 - end;
        mtext(14, 14 + oy, 3, in->title);
        if (in->value && in->value[0])
            mtext(14, 44 + oy, 2, in->value);
        if (in->bar >= 0) {                            /* a bar of blocks, filled to the value */
            uint32_t s, lit = ((uint32_t)in->bar * 20u + 50u) / 100u;
            for (s = 0; s < 20u; s++) {
                if (s < lit)
                    mrect(14 + (int32_t)s * 10, 66 + oy, 7, 12);
                else
                    mrect(14 + (int32_t)s * 10, 75 + oy, 7, 3);
            }
        } else if (in->bar == -2) {                    /* the tuning: the station in the middle, the needle */
            uint32_t s, at = (uint32_t)((in->tune + 100) * 20 / 200);
            for (s = 0; s <= 20u; s++)
                mrect(16 + (int32_t)s * 10, (s == 10u ? 64 : 73) + oy, 4, s == 10u ? 14 : 5);
            mrect(14 + (int32_t)at * 10, 62 + oy, 8, 18);
        }
    }
}

/* ---------------------------------------------------------------- frame --- */
/* the title's glitches: the words are crisp masks, so they break on their own terms, briefly and in thin bands, never
 * so much that DEAD AIR can't be read. They follow the sound's tearing a little, ring faintly to the right, and every
 * quarter to nearly a second a band of them is shoved sideways, repeats, drops out, or the whole word hops a row.
 * The popup text is left alone (trow = the row, no shift). */
static void title_glitch(const vid_in_t *in, uint32_t t)
{
    uint32_t y;
    int32_t hop = 0;
    for (y = 0; y < SH; y++) {
        V.trow[y] = (int16_t)y;
        V.txo[y] = 0;
    }
    V.techo = 0;
    if (in->title_card <= 0.5f) {
        V.tg_next = 0;
        return;
    }
    if (!V.tg_next)                                    /* (the first a moment after the card opens) */
        V.tg_next = t + 500u;
    if ((int32_t)(t - V.tg_next) >= 0) {
        uint32_t h = hash32(t * 2654435761u + 0x7A11u);
        V.tg_kind = h % 5u;                            /* 0, 1 shove; 2 repeat; 3 drop; 4 hop */
        V.tg_y = 102 + (int32_t)((h >> 4) % 32u);      /* (DEAD AIR is rows 106-133) */
        V.tg_h = 2 + (int32_t)((h >> 9) % 8u);
        V.tg_dx = (6 + (int32_t)((h >> 13) % 18u)) * ((h >> 18) & 1u ? 1 : -1);
        V.tg_until = t + 50u + (h >> 20) % 110u;
        V.tg_next = t + 250u + (h >> 24) % 650u;
    }
    V.techo = 5;
    if ((int32_t)(t - V.tg_until) < 0) {
        V.techo = 9;                                   /* (a glitch rings harder) */
        if (V.tg_kind == 4u)
            hop = V.tg_dx > 0 ? 2 : -2;
    }
    for (y = 96; y < 144u; y++) {
        int32_t r = (int32_t)y - hop, in_band = (int32_t)(t - V.tg_until) < 0 && (int32_t)y >= V.tg_y &&
                                                (int32_t)y < V.tg_y + V.tg_h;
        int32_t o = V.rowsrc[y] >= 0 ? -V.rowoff[y] / 2 : 0;   /* (the sound's tearing, half as much) */
        if (in_band) {
            if (V.tg_kind <= 1u)
                o += V.tg_dx;
            else if (V.tg_kind == 2u)
                r = V.tg_y + ((int32_t)y - V.tg_y) % 2;        /* (two rows, over and over) */
            else if (V.tg_kind == 3u)
                r = -1;
        }
        V.trow[y] = (int16_t)(r >= 0 && r < (int32_t)TROWS ? r : -1);
        V.txo[y] = (int16_t)o;
    }
}

void vid_frame(const vid_in_t *in)
{
    uint32_t x, y, t = in->ms, dt = V.last_ms ? t - V.last_ms : 33u;
    float clar = in->clarity, fbk = fm_clampf(in->feedback * 0.86f + in->fb_energy * 0.4f, 0.0f, 0.93f);
    float pv, ns, z, a, A, B, cx, cy, p = in->power, sv, sh, boost, tear, fdt;
    int32_t Ai, Bi, kq, pvq, nsq, piv = (int32_t)V.fmean;
    uint8_t *dst, *src;
    uint32_t sum = 0;
    V.last_ms = t;
    V.ms = t;
    V.frame++;
    if (dt > 200u)
        dt = 200u;
    fdt = (float)dt * 0.001f;

    /* the picture for the channel (the still ones built once) */
    {
        uint32_t want = in->title_card > 0.5f ? P_TITLE : in->pic, built = V.pic_built & 0xFFu;
        switch (want) {
        case P_TESTCARD:
            if (V.pic_built != (P_TESTCARD | in->pic_seed << 8))
                pic_testcard();
            V.pic_built = P_TESTCARD | in->pic_seed << 8;
            break;
        case P_BARS:
            if (V.pic_built != (P_BARS | in->pic_seed << 8))
                pic_bars(in->pic_seed);
            V.pic_built = P_BARS | in->pic_seed << 8;
            break;
        case P_TITLE:
            if (built != P_TITLE)
                pic_title();
            V.pic_built = P_TITLE;
            break;
        case P_DATA:
            pic_data(in->bits, t, in->pic_seed);
            V.pic_built = P_DATA;
            break;
        case P_SCOPE:
            pic_scope(in->scope, in->scope_n);
            V.pic_built = P_SCOPE;
            break;
        case P_GRID:
            pic_grid(t, in->level);
            V.pic_built = P_GRID;
            break;
        case P_RIDGES:
            pic_ridges(in->scope, in->scope_n, t);
            V.pic_built = P_RIDGES;
            break;
        case P_CLOCK:
            pic_clock(t);
            V.pic_built = P_CLOCK;
            break;
        case P_HORIZON:
        case P_DUNE:
        case P_COAST:
        case P_NIGHT:
            V.pic_built = want;
            break;
        default:
            V.pic_built = P_NONE;
            break;
        }
    }

    /* the 120 x 120 field: ghost picture + coarse snow, fed back zoomed and rotated */
    pv = in->title_card > 0.5f ? 0.85f * (1.0f - 0.6f * in->burst)
         : in->pic == P_NONE ? 0.0f : 0.5f * clar * clar * (1.0f - in->burst);
    if (in->title_card <= 0.5f && (in->pic == P_SCOPE || in->pic == P_RIDGES || in->pic == P_CLOCK || in->pic == P_GRID))
        pv = fm_minf(0.85f, pv * 1.6f);              /* (a thin line on black: it needs more to show) */
    ns = fm_clampf(0.18f + 0.75f * in->snow + 0.6f * (1.0f - clar) + in->burst + 0.3f * in->static_lvl, 0.0f, 1.0f);
    if (in->title_card > 0.5f)
        ns = fm_clampf(0.22f + in->burst * 0.8f, 0.0f, 1.0f);
    V.line_mode = in->title_card <= 0.5f && in->pic >= P_HORIZON && in->pic <= P_NIGHT;
    if (V.line_mode) {                                 /* the analogue pictures: their own feedback, 240 rows */
        uint8_t *ab = &field[0][0];
        float lv = fm_clampf(clar * clar * (1.0f - in->burst), 0.0f, 1.0f), nmix;
        uint32_t i, nq;
        if (V.line_was != in->pic)
            for (i = 0; i < VW * LH; i++)
                ab[i] = 0;
        V.line_was = in->pic;
        line_jitter(t);
        if (in->pic == P_HORIZON)
            line_horizon(ab, in, t);
        else if (in->pic == P_DUNE)
            line_dune(ab, in, t);
        else if (in->pic == P_NIGHT)
            line_night(ab, in, t);
        else
            line_coast(ab, in, t, 0);
        /* off the station, or in a burst, the picture goes under the snow; the snow knob adds a little */
        nmix = fm_clampf(1.0f - lv + 0.04f * in->snow + 0.06f * in->static_lvl, 0.0f, 1.0f);
        nq = (uint32_t)(nmix * 256.0f);
        for (i = 0; i < VW * LH; i++) {
            uint32_t v = ab[i];
            if (nq)
                v = (v * (256u - nq) + (rnd() >> 24) * nq) >> 8;
            sum += v;
            ab[i] = (uint8_t)v;
        }
        sum /= 2u;                                     /* (the mean as the 120 x 120 field's) */
        ns = fm_clampf(0.12f * in->snow + 0.8f * (1.0f - lv) + 0.08f * in->static_lvl, 0.0f, 1.0f);   /* (the clips are clean) */
    } else {
        V.line_was = P_NONE;
    z = 1.0f - 0.04f * in->feedback - 0.02f * in->level;
    a = in->feedback * (0.018f + 0.02f * fm_sin_turns((float)t * 0.00007f)) + in->degauss * 0.06f *
        fm_sin_turns((float)t * 0.0013f);
    A = fm_cosf(a) * z;
    B = fm_sinf(a) * z;
    Ai = (int32_t)(A * 65536.0f);
    Bi = (int32_t)(B * 65536.0f);
    cx = 60.0f + 3.0f * in->feedback * fm_sin_turns((float)t * 0.00011f);
    cy = 60.0f + 3.0f * in->feedback * fm_sin_turns((float)t * 0.00009f + 0.3f);
    kq = (int32_t)(fbk * 256.0f);
    pvq = (int32_t)(pv * 256.0f);
    nsq = (int32_t)(ns * 256.0f * (1.0f - 0.55f * pv));
    src = field[V.cur];
    V.cur ^= 1u;
    dst = field[V.cur];
    for (y = 0; y < VH; y++) {
        int32_t u = (int32_t)(cx * 65536.0f) + (int32_t)(-cx * (float)Ai) - (int32_t)(((float)y - cy) * (float)Bi);
        int32_t w = (int32_t)(cy * 65536.0f) + (int32_t)(-cx * (float)Bi) + (int32_t)(((float)y - cy) * (float)Ai);
        const uint8_t *pr = pic + y * VW;
        uint8_t *dr = dst + y * VW;
        for (x = 0; x < VW; x++) {
            int32_t ui = u >> 16, wi = w >> 16, fv = 0, base, v;
            if ((uint32_t)ui < VW && (uint32_t)wi < VH)
                fv = src[(uint32_t)wi * VW + (uint32_t)ui];
            u += Ai;
            w += Bi;
            base = ((int32_t)pr[x] * pvq + (int32_t)(rnd() >> 24) * nsq) >> 8;
            fv = piv + (((fv - piv) * 270) >> 8);      /* (more contrast each pass, about the frame's mean: the
                                                         * loop finds shapes; with the persistence under 0.93 its
                                                         * gain stays below 1, so it never runs to black or white) */
            fv = clamp255(fv);
            v = base + (((fv - base) * kq) >> 8);
            v -= v >> 6;                                /* (a little decay: the loop never fills white) */
            v = clamp255(v);
            dr[x] = (uint8_t)v;
            sum += (uint32_t)v;
        }
    }
    }

    /* vertical hold, the power collapse, the glitches, tearing, hum, scanlines, interference */
    if (in->slip > 0.0f)
        V.roll += (2.0f + 7.0f * in->slip) * (float)dt * 0.03f;
    else if (V.roll > 0.5f) {                          /* the hold comes back: the picture settles to the frame */
        float r = V.roll - (float)(int32_t)(V.roll / 240.0f) * 240.0f;
        V.roll = r < 120.0f ? r * 0.8f : r + (240.0f - r) * 0.2f;
        if (V.roll >= 239.5f || V.roll < 0.5f)
            V.roll = 0.0f;
    }
    if (in->glitch_seq != V.gseq) {                    /* a new glitch: where it breaks the picture */
        uint32_t h = hash32(in->glitch_seq * 7919u + t), k;
        V.gseq = in->glitch_seq;
        V.g0 = (int32_t)(h % 160u);
        V.gh = 6 + (int32_t)((h >> 8) % 26u);
        for (k = 0; k < 3u; k++) {
            uint32_t hk = hash32(h + k * 31u);
            V.drop_y[k] = (int32_t)(hk % 230u);
            V.drop_h[k] = k < 1u + (h >> 20) % 3u ? 4 + (int32_t)((hk >> 9) % 14u) : 0;   /* (at most 3 x 17 rows: < 1/4) */
        }
        V.tear_y = (int32_t)((h >> 4) % 200u);
        V.tear_h = 8 + (int32_t)((h >> 12) % 30u);
        V.tear_dx = (int32_t)((h >> 3) % 60u) - 30;
        V.tear_until = t + 120u;
        if (in->glitch == GL_SLIP)
            V.roll += 30.0f;
    }
    if (in->glitch == GL_STUTTER && t / 90u != V.stut_tick) {
        uint32_t h = hash32(t / 90u + in->glitch_seq * 131u);
        V.stut_tick = t / 90u;
        V.g0 = (int32_t)(h % 170u);
        V.gh = 5 + (int32_t)((h >> 8) % 22u);
        V.stut_dx = (int32_t)((h >> 16) % 50u) - 25;
    }
    sv = fm_clampf((p - 0.12f) * (1.0f / 0.88f), 0.006f, 1.0f);
    sh = fm_clampf(p * (1.0f / 0.12f), 0.015f, 1.0f);
    boost = fm_minf(2.4f, fm_rsqrtf(sv * sh));
    V.hum += (float)dt * 0.012f;                       /* the hum bar rolls up slowly */
    if (V.hum >= 240.0f)
        V.hum -= 240.0f;
    tear = 3.0f + 38.0f * in->level + 14.0f * in->static_lvl;
    if (V.line_mode)
        tear *= 0.4f;                                  /* (the lines hold steadier) */
    if (in->title_card > 0.5f)
        tear *= 0.5f;                                  /* (the title holds steadier, but not still) */
    V.crush = in->glitch == GL_CRUSH;
    V.mirror = in->glitch == GL_REVERSE;
    V.grain = (int32_t)(256.0f * fm_clampf((V.line_mode ? 0.0f : 0.12f) + 0.7f * ns, 0.0f, 0.95f));
    /* the negative picture fades (0.3 s), and the whole picture's brightness slews (the flash guard) */
    {
        float step = fdt / 0.3f, tgt = in->invert, fm = (float)sum / (float)(VW * VH), pm;
        V.fmean = fm;
        V.inv += fm_clampf(tgt - V.inv, -step, step);
        pm = fm * (1.0f - V.inv) + (255.0f - fm) * V.inv;
        if (p < 0.98f)                                 /* (the collapse is its own ramp, 0.45-0.6 s) */
            V.dmean = pm;
        else
            V.dmean += fm_clampf(pm - V.dmean, -255.0f * step, 255.0f * step);
        V.moff = (int32_t)(V.dmean - pm);
    }
    for (y = 0; y < SH; y++) {
        float dy = (float)y - 119.5f, sy, hb, mul;
        int32_t src_y, off, add = 0;
        uint32_t k;
        if (p < 0.004f || fm_fabsf(dy) > 120.0f * sv) {
            V.rowsrc[y] = -1;
            continue;
        }
        sy = 119.5f + dy / sv + V.roll;
        src_y = (int32_t)sy % (int32_t)SH;
        if (src_y < 0)
            src_y += (int32_t)SH;
        if (V.roll > 0.5f && src_y < 9)                /* the frame's blanking, rolling through */
            src_y = -1;
        if (in->glitch == GL_STUTTER && src_y >= V.g0 && src_y < V.g0 + V.gh * 4)
            src_y = V.g0 + (src_y - V.g0) % V.gh;
        if (in->glitch == GL_DROP)
            for (k = 0; k < 3u; k++)
                if ((int32_t)y >= V.drop_y[k] && (int32_t)y < V.drop_y[k] + V.drop_h[k])
                    src_y = -1;
        V.rowsrc[y] = (int16_t)src_y;
        /* tearing: the sound pulls the lines sideways; a glitch shoves a band */
        off = (int32_t)(in->scope[y * in->scope_n / SH] * tear);
        off += (int32_t)(in->degauss * 34.0f * fm_sin_turns((float)y * 0.011f + (float)t * 0.0011f));
        if (t < V.tear_until && (int32_t)y >= V.tear_y && (int32_t)y < V.tear_y + V.tear_h)
            off += V.tear_dx;
        if (in->glitch == GL_SLIP)
            off += (int32_t)((float)y * 0.08f);
        if (in->glitch == GL_STUTTER && V.rowsrc[y] >= V.g0 && V.rowsrc[y] < V.g0 + V.gh)
            off += V.stut_dx;
        off = off > 200 ? 200 : off < -200 ? -200 : off;
        V.rowoff[y] = (int16_t)off;
        /* the hum bar, the scanlines, the collapsed beam's brightness, the degauss */
        hb = (float)y - V.hum;
        if (hb < -120.0f)
            hb += 240.0f;
        if (hb > 120.0f)
            hb -= 240.0f;
        mul = (1.0f - 0.2f * fm_maxf(0.0f, 1.0f - hb * hb * (1.0f / 1600.0f))) * ((y & 1u) ? (V.line_mode ? 0.86f : 0.66f) : 1.0f) * boost;
        mul *= 1.0f + in->degauss * 0.25f * fm_sin_turns((float)y * 0.02f - (float)t * 0.002f);
        V.rowmul[y] = (uint16_t)(mul * 256.0f);
        /* the keys held: interference bars, each by its pitch */
        for (k = 0; k < VID_NBARS; k++)
            if (in->bar_lvl[k] > 0.01f) {
                float f = fm_clampf(in->bar_hz[k] * (1.0f / 1800.0f), 0.012f, 0.35f);
                add += (int32_t)(in->bar_lvl[k] * (V.line_mode ? 6.0f : 17.0f) *
                                 fm_sin_turns((float)y * f - (float)t * 0.00045f * (1.0f + (float)k * 0.37f)));
            }
        add += (int32_t)(in->het * 60.0f * fm_sin_turns((float)y * 0.25f + (float)t * 0.003f));   /* the whistle */
        V.rowadd[y] = (int16_t)(add + V.moff);
    }
    V.cols_id = sh >= 0.999f;
    if (!V.cols_id)
        for (x = 0; x < SW; x++) {
            float dx = (float)x - 119.5f;
            V.colsrc[x] = (int16_t)(fm_fabsf(dx) > 120.0f * sh ? -1 : (int32_t)(119.5f + dx / sh));
        }
    /* the keys' fine diagonal: the higher, the finer */
    {
        float top = 0.0f;
        uint32_t k;
        for (k = 0; k < VID_NBARS; k++)
            if (in->bar_lvl[k] > top) {
                top = in->bar_lvl[k];
                V.diag_k = 2u + (uint32_t)fm_clampf(in->bar_hz[k] * 0.02f, 0.0f, 14.0f);
            }
        V.diag = V.line_mode ? 0 : (int32_t)(top * 9.0f);   /* (the analogue pictures answer the keys themselves) */
    }
    title_glitch(in, t);
    text_masks(in);
    V.mean = V.sum_n ? V.sum / V.sum_n : 0u;
    V.sum = V.sum_n = 0;
}

uint32_t vid_mean(void) { return V.mean; }

/* ----------------------------------------------------------------- rows --- */
void vid_rows(uint16_t *dst, uint32_t y0, uint32_t n)
{
    const uint8_t *f = field[V.cur];
    uint32_t y, x, tick = V.ms >> 4;
    int32_t grain = V.grain, inv = (int32_t)(V.inv * 256.0f), diag = V.diag;
    for (y = y0; y < y0 + n && y < SH; y++) {
        uint16_t *d = dst + (y - y0) * SW;
        int32_t sy = V.rowsrc[y], off = V.rowoff[y], mul = V.rowmul[y], add = V.rowadd[y];
        const uint8_t *fr;
        uint32_t rowsum = 0;
        int32_t tr = V.trow[y], txo = V.txo[y], techo = V.techo;
        int text = tr >= (int32_t)TBASE && V.text_rows[tr - (int32_t)TBASE] && V.text_a > 0.0f;
        if (sy < 0) {
            for (x = 0; x < SW; x++)
                d[x] = V.lut[0];
            V.sum_n += SW;
            continue;
        }
        if (V.crush)
            sy &= ~7;
        fr = V.line_mode ? &field[0][0] + (uint32_t)sy * VW : f + ((uint32_t)sy >> 1) * VW;   /* (lines: every row its own) */
        for (x = 0; x < SW; x++) {
            int32_t sx = V.cols_id ? (int32_t)x : V.colsrc[x], v;
            if (sx < 0) {
                d[x] = V.lut[0];
                continue;
            }
            if (V.mirror)
                sx = (int32_t)SW - 1 - sx;
            sx += off;
            if (sx < 0)
                sx += (int32_t)SW;
            else if (sx >= (int32_t)SW)
                sx -= (int32_t)SW;
            if (V.crush)
                sx &= ~7;
            v = fr[(uint32_t)sx >> 1];
            if (V.crush)
                v = (v & 0xC0) | 0x20;
            v = ((v * mul) >> 8) + add + ((((int32_t)(rnd() >> 24) - 128) * grain) >> 8);
            if (diag)
                v += (int32_t)((((x + y + tick) / V.diag_k) & 1u) ? diag : -diag);
            v = clamp255(v);
            v += ((255 - 2 * v) * inv) >> 8;
            if (text) {                                   /* the text on top, fading (the title: shifted, ringing) */
                int32_t tx = (int32_t)x - txo;
                const uint8_t *mf = tfill[tr - (int32_t)TBASE], *ml = tline[tr - (int32_t)TBASE];
                if (tx >= 0 && tx < (int32_t)SW && (mf[tx >> 3] >> (tx & 7) & 1u))
                    v = v + (int32_t)((float)(236 - v) * V.text_a);
                else if (tx >= 0 && tx < (int32_t)SW && (ml[tx >> 3] >> (tx & 7) & 1u))
                    v = v - (int32_t)((float)v * 0.85f * V.text_a);
                else if (techo && tx >= techo && (mf[(tx - techo) >> 3] >> ((tx - techo) & 7) & 1u))
                    v = v + ((150 - v) >> 2);            /* (the echo: a faint grey) */
            }
            rowsum += (uint32_t)v;
            d[x] = V.lut[v];
        }
        V.sum += rowsum;
        V.sum_n += SW;
    }
}

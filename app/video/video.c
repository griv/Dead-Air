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
#define TROWS 112u                       /* the text lives in the bottom 112 rows */
#define TBASE (SH - TROWS)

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
    uint32_t pic_built, mean, sum, sum_n;
    uint32_t gseq, stut_tick;
    int32_t stut_dx;
    int32_t g0, gh, drop_y[3], drop_h[3], tear_y, tear_h, tear_dx;
    uint32_t tear_until;
    float text_a;
    float eye_open, eye_x, eye_y, eye_tx, eye_ty;
    uint32_t blink_at, look_at;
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
    V.eye_open = 1.0f;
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

static void pic_eye(uint32_t t)
{
    uint32_t x, y;
    float open;
    if (t >= V.blink_at) {                             /* a blink now and then: 0.25 s */
        if (t - V.blink_at > 250u)
            V.blink_at = t + 3000u + (hash32(t) % 6000u);
    }
    open = t >= V.blink_at && t - V.blink_at < 250u ? fm_fabsf((float)(t - V.blink_at) - 125.0f) / 125.0f : 1.0f;
    if (t >= V.look_at) {                              /* it looks somewhere else */
        V.look_at = t + 1200u + (hash32(t * 3u) % 3000u);
        V.eye_tx = (float)((int32_t)(hash32(t + 7u) % 33u) - 16);
        V.eye_ty = (float)((int32_t)(hash32(t + 11u) % 11u) - 5);
    }
    V.eye_x += (V.eye_tx - V.eye_x) * 0.18f;
    V.eye_y += (V.eye_ty - V.eye_y) * 0.18f;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            float nx = ((float)x - 60.0f) * (1.0f / 52.0f), ny = ((float)y - 60.0f) * (1.0f / 30.0f);
            float lid = (1.0f - nx * nx) * open, ex = (float)x - 60.0f - V.eye_x, ey = (float)y - 60.0f - V.eye_y;
            float d2 = ex * ex + ey * ey;
            int32_t v = 52 - (int32_t)(fm_fabsf(ny) * 10.0f);
            if (lid > 0.0f && fm_fabsf(ny) < lid) {
                v = 196 - (int32_t)(nx * nx * 70.0f);
                if (d2 < 17.0f * 17.0f)
                    v = 96 + (int32_t)(fm_sqrtf(d2) * 2.2f) + (int32_t)((((uint32_t)(ex * 3.0f) ^ (uint32_t)(ey * 3.0f)) & 7u) * 3u);
                if (d2 < 6.5f * 6.5f)
                    v = 6;
                {
                    float hx = ex + 5.0f, hy = ey + 5.0f;
                    if (hx * hx + hy * hy < 6.0f)
                        v = 250;
                }
                if (fm_fabsf(ny) > lid - 0.08f)
                    v = 24;
            } else if (lid > -0.1f && fm_fabsf(fm_fabsf(ny) - lid) < 0.07f)
                v = 22;
            pic[y * VW + x] = (uint8_t)clamp255(v);
        }
}

static void pic_tracks(uint32_t t)
{
    uint32_t x, y, p;
    float phase = (float)(t % 100000u) * 0.0016f;
    for (y = 0; y < VH; y++)
        for (x = 0; x < VW; x++) {
            int32_t v;
            if (y < 44u)
                v = 70 + (int32_t)y * 2;                   /* the sky, lighter to the horizon */
            else {
                float dy = (float)y - 43.0f, z = 30.0f / dy, half = dy * 0.78f, fx = (float)x - 60.0f;
                float zz = z + phase, fr = zz - (float)(int32_t)zz;
                v = 34 + (int32_t)(dy * 0.4f);
                if (fm_fabsf(fx) < half && fr < 0.22f)    /* the sleepers, coming closer */
                    v = 92;
                if (fm_fabsf(fm_fabsf(fx) - half * 0.8f) < 0.6f + dy * 0.03f)   /* the rails */
                    v = 225;
            }
            pic[y * VW + x] = (uint8_t)v;
        }
    for (p = 0; p < 4u; p++) {                         /* telegraph poles going past */
        float z = (float)p * 2.5f + 2.5f - (phase * 0.5f - (float)(int32_t)(phase * 0.5f)) * 2.5f;
        int32_t base = 43 + (int32_t)(30.0f / z), h = (int32_t)(90.0f / z), px = 60 + (int32_t)(60.0f / z);
        int32_t j;
        for (j = base - h; j < base; j++)
            if (j >= 0 && j < (int32_t)VH && px >= 0 && px < (int32_t)VW) {
                pic[(uint32_t)j * VW + (uint32_t)px] = 8;
                if (px + 1 < (int32_t)VW)
                    pic[(uint32_t)j * VW + (uint32_t)px + 1u] = 8;
            }
    }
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
    switch (in->pic) {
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
    case P_DATA:
        pic_data(in->bits, t, in->pic_seed);
        V.pic_built = P_DATA;
        break;
    case P_SCOPE:
        pic_scope(in->scope, in->scope_n);
        V.pic_built = P_SCOPE;
        break;
    case P_EYE:
        pic_eye(t);
        V.pic_built = P_EYE;
        break;
    case P_TRACKS:
        pic_tracks(t);
        V.pic_built = P_TRACKS;
        break;
    default:
        V.pic_built = P_NONE;
        break;
    }

    /* the 120 x 120 field: ghost picture + coarse snow, fed back zoomed and rotated */
    pv = in->pic == P_NONE ? 0.0f : 0.5f * clar * clar * (1.0f - in->burst);
    ns = fm_clampf(0.18f + 0.75f * in->snow + 0.6f * (1.0f - clar) + in->burst + 0.3f * in->static_lvl, 0.0f, 1.0f);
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
    V.crush = in->glitch == GL_CRUSH;
    V.mirror = in->glitch == GL_REVERSE;
    V.grain = (int32_t)(256.0f * fm_clampf(0.12f + 0.7f * ns, 0.0f, 0.95f));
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
        mul = (1.0f - 0.2f * fm_maxf(0.0f, 1.0f - hb * hb * (1.0f / 1600.0f))) * ((y & 1u) ? 0.66f : 1.0f) * boost;
        mul *= 1.0f + in->degauss * 0.25f * fm_sin_turns((float)y * 0.02f - (float)t * 0.002f);
        V.rowmul[y] = (uint16_t)(mul * 256.0f);
        /* the keys held: interference bars, each by its pitch */
        for (k = 0; k < VID_NBARS; k++)
            if (in->bar_lvl[k] > 0.01f) {
                float f = fm_clampf(in->bar_hz[k] * (1.0f / 1800.0f), 0.012f, 0.35f);
                add += (int32_t)(in->bar_lvl[k] * 17.0f *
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
        V.diag = (int32_t)(top * 9.0f);
    }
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
        int text = y >= TBASE && V.text_rows[y - TBASE] && V.text_a > 0.0f;
        if (sy < 0) {
            for (x = 0; x < SW; x++)
                d[x] = V.lut[0];
            V.sum_n += SW;
            continue;
        }
        if (V.crush)
            sy &= ~7;
        fr = f + ((uint32_t)sy >> 1) * VW;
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
            if (text) {                                   /* the text on top, fading */
                uint32_t bit = 1u << (x & 7u);
                if (tfill[y - TBASE][x >> 3] & bit)
                    v = v + (int32_t)((float)(236 - v) * V.text_a);
                else if (tline[y - TBASE][x >> 3] & bit)
                    v = v - (int32_t)((float)v * 0.85f * V.text_a);
            }
            rowsum += (uint32_t)v;
            d[x] = V.lut[v];
        }
        V.sum += rowsum;
        V.sum_n += SW;
    }
}

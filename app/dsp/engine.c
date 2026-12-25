/* DEAD AIR: the sound engine. Runs in the audio interrupt: single precision, no libm (fastmath.h), no 64-bit maths.
 *
 *   emitters (the background field + up to 5 keys, one type per channel)
 *     -> tuning (off the station: the signal fades and muffles, static rises, a heterodyne whistle)
 *     -> + snow (coloured noise), crackle (clicks, sparks), bursts (a channel change)
 *     -> feedback (crossed stereo delays tuned to the newest key, tanh in the loop, a level guard)
 *     -> glitch (stutter, reverse, dropout, crush, half-speed slip; the holds; degauss wobble; power off)
 *     -> wash (a long, dark feedback-delay-network reverb)
 *     -> DC block, a peak compressor and a soft limiter.
 *
 * The EMF character, from what such recordings usually show (no recordings were in ref/ to measure): mains hum is
 * the line frequency with a strong rectifier buzz at twice it and narrow conduction spikes; switch-mode supplies
 * whine at a few kHz, chopped by their load; data links are bursts of carrier in frames (GSM's 217 Hz frames, WiFi's
 * 10 Hz beacons); long wires ring at their own resonances. */
#include "engine.h"
#include "plat.h"
#include "fastmath.h"

#define SR 44100.0f
#define ISR (1.0f / 44100.0f)
#define BLK 256u

eng_ctl_t eng_ctl;
eng_vis_t eng_vis;

/* ---------------------------------------------------------------- noise --- */
static inline uint32_t xs(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}
static inline float rndf(uint32_t *s) { return (float)(int32_t)xs(s) * 4.656612873e-10f; }      /* -1 .. 1 */
static inline float rnd01(uint32_t *s) { return (float)(xs(s) >> 8) * (1.0f / 16777216.0f); }   /* 0 .. 1 */
static uint32_t rng = 0x9E3779B9u;

/* a slow random wander: a new target now and then, glided to */
typedef struct {
    float cur, tgt;
    int32_t left;
} wander_t;
static float wander(wander_t *w, int32_t min_blocks, int32_t span_blocks, float glide)
{
    if (--w->left <= 0) {
        w->tgt = rndf(&rng);
        w->left = min_blocks + (int32_t)(xs(&rng) % (uint32_t)span_blocks);
    }
    w->cur += (w->tgt - w->cur) * glide;
    return w->cur;
}

/* ------------------------------------------------------------- emitters --- */
#define NVS (ENG_NVOICE + 1)              /* voice 0: the background field */
#define COMB 2048u                        /* WIRE's comb: down to 21.5 Hz */
static float comb_buf[NVS][COMB] PLAT_POOL;

typedef struct {
    float ph, ph2, ph3, y1, gs, sv1, sv2;     /* phases, feedback, gate, a resonator */
    float env, hz;
    uint32_t seq, rng;
    uint32_t pat, bit, gap, cur;              /* PACKET: the pattern, the bit, the gap between packets */
    float bitph, benv;
    float ic1[3], ic2[3];                     /* AIR: three TPT state-variable filters */
    uint32_t cw;                              /* WIRE: the comb's write index */
    float clp;
    wander_t wn;
    float wan;
    uint32_t type;
} vstate_t;
static vstate_t vs[NVS];

/* each type's level, so they sit together (measured in the host simulator: tests/levels.txt) */
static const float EMIT_GAIN[NEM] = {0.45f, 0.80f, 0.65f, 5.5f, 1.0f, 0.40f};
static const float PAN[NVS] = {0.0f, -0.55f, 0.55f, -0.25f, 0.25f, 0.0f};

static void voice_reset(vstate_t *v, uint32_t type)
{
    uint32_t i, s = v->rng ? v->rng : 0x1234567u + (uint32_t)(v - vs) * 7919u;
    float env = v->env, hz = v->hz;
    uint32_t seq = v->seq;
    *v = (vstate_t){0};
    v->rng = s;
    v->env = env;
    v->hz = hz;
    v->seq = seq;
    v->type = type;
    v->pat = xs(&v->rng) | 1u;
    for (i = 0; i < COMB; i++)
        comb_buf[v - vs][i] = 0.0f;
}

/* one block of one voice into out (mono, about -1 .. 1). bright 0..1 */
static void emit(vstate_t *v, float hz, float bright, float *out, uint32_t n)
{
    uint32_t i;
    float inc = hz * ISR;
    v->wan = wander(&v->wn, 30, 140, 0.02f);
    switch (v->type) {
    case EM_MAINS: {                      /* hum at hz/2, rectifier buzz at hz, conduction spikes into a resonance */
        float f = 2.0f * fm_sin_turns(fm_minf(2400.0f + 1800.0f * bright, 9000.0f) * ISR * 0.5f);
        float load = 1.0f + 0.18f * v->wan, grit = 0.15f + 0.55f * bright;
        for (i = 0; i < n; i++) {
            float r, r2, r8, hum, spike = 0.0f;
            v->ph += inc;
            v->ph -= (float)(int32_t)v->ph;
            v->ph2 += inc * 0.5f;
            v->ph2 -= (float)(int32_t)v->ph2;
            r = fm_sin_turns(v->ph * 0.5f);           /* |sin|: the full-wave rectified line */
            r2 = r * r;
            r8 = r2 * r2;
            r8 *= r8;
            hum = fm_sin_turns(v->ph2);
            if (r > 0.975f)                           /* the diodes conduct only at the crest: a buzz of spikes */
                spike = rndf(&v->rng) * (r - 0.975f) * 40.0f;
            v->sv2 += f * v->sv1;                     /* (Chamberlin resonator: the transformer's laminations) */
            v->sv1 += f * (spike - v->sv2 - 0.12f * v->sv1);
            out[i] = load * (0.42f * hum + 0.95f * (r8 - 0.273f) + 0.3f * (r2 - 0.5f)) + grit * 0.5f * v->sv1;
        }
        break;
    }
    case EM_WHINE: {                      /* a switch-mode supply: a high tone chopped at hz, spikes at the edges */
        float fw = fm_clampf(hz * 16.0f, 2200.0f, 14500.0f) * (1.0f + 0.012f * v->wan), incw = fw * ISR;
        float duty = 0.45f + 0.15f * v->wan;
        for (i = 0; i < n; i++) {
            float g, d, x;
            v->ph += inc;
            v->ph -= (float)(int32_t)v->ph;
            v->ph2 += incw;
            v->ph2 -= (float)(int32_t)v->ph2;
            g = v->ph < duty ? 1.0f : 0.0f;
            d = v->gs;
            v->gs += (g - v->gs) * 0.3f;
            d = v->gs - d;                            /* the switching edge */
            x = fm_sin_turns(v->ph2);
            out[i] = v->gs * (x + 0.22f * fm_sin_turns(2.0f * v->ph2 + 0.13f)) * (0.55f + 0.3f * bright) + 2.2f * d;
        }
        break;
    }
    case EM_PACKET: {                     /* bursts of carrier in a 16-bit pattern that thins packet by packet */
        float bitinc = fm_clampf(hz * 0.25f, 6.0f, 600.0f) * ISR;
        for (i = 0; i < n; i++) {
            float sq;
            v->bitph += bitinc;
            if (v->bitph >= 1.0f) {                   /* the next bit */
                v->bitph -= 1.0f;
                if (v->bit < 16u) {
                    v->cur = (v->pat >> v->bit) & 1u;
                    v->bit++;
                } else {
                    v->cur = 0;
                    if (v->gap)
                        v->gap--;
                    else {                            /* a packet again: some bits gone, or a new one */
                        uint32_t b;
                        for (b = 0; b < 16u; b++)
                            if ((xs(&v->rng) & 7u) == 0u)
                                v->pat &= ~(1u << b);
                        if (!(v->pat & 0xFFFFu))
                            v->pat = xs(&v->rng) | 0x8001u;
                        v->bit = 0;
                        v->gap = 3u + (xs(&v->rng) % 22u);
                    }
                }
            }
            v->benv += ((v->cur ? 1.0f : 0.0f) - v->benv) * (v->cur ? 0.08f : 0.012f);
            v->ph += inc;
            v->ph -= (float)(int32_t)v->ph;
            v->ph3 += inc * 4.0f;                    /* a higher carrier on top: the data's sheen */
            v->ph3 -= (float)(int32_t)v->ph3;
            sq = v->ph < 0.5f ? 1.0f : -1.0f;
            v->gs += (sq - v->gs) * (0.25f + 0.5f * bright);   /* (softened square) */
            out[i] = v->benv * (0.8f * v->gs + 0.35f * bright * fm_sin_turns(v->ph3));
        }
        break;
    }
    case EM_WIRE: {                       /* noise in a comb tuned to hz: a humming wire */
        float d = fm_clampf(SR / hz, 2.0f, (float)(COMB - 4u)), fb = 0.9945f + 0.004f * bright;
        float damp = 0.3f + 0.5f * bright, *cb = comb_buf[v - vs], breath = 0.55f + 0.45f * fm_fabsf(v->wan);
        int32_t di = (int32_t)d;
        float fr = d - (float)di;
        for (i = 0; i < n; i++) {
            uint32_t r0 = (v->cw - (uint32_t)di) & (COMB - 1u), r1 = (r0 - 1u) & (COMB - 1u);
            float y = cb[r0] + fr * (cb[r1] - cb[r0]);
            v->sv1 += (rndf(&v->rng) - v->sv1) * 0.2f;   /* (dark noise: the wire is struck by the wind, not hiss) */
            v->clp += (y - v->clp) * damp;
            cb[v->cw] = fm_flush(v->sv1 * 0.05f * breath + fb * v->clp);
            v->cw = (v->cw + 1u) & (COMB - 1u);
            out[i] = v->clp;                     /* only what rings */
        }
        break;
    }
    case EM_AIR: {                        /* noise through three narrow resonances (not quite harmonic) */
        static const float RATIO[3] = {1.0f, 2.76f, 5.40f}, WT[3] = {1.0f, 0.6f, 0.35f};
        float a1[3], a2[3], a3[3], k[3], w[3];
        uint32_t b;
        for (b = 0; b < 3u; b++) {
            float f = fm_minf(hz * RATIO[b] * (1.0f + 0.004f * v->wan * (float)(b + 1u)), 15000.0f);
            float q = 45.0f + 70.0f * bright, g = fm_tanf(FM_PI * f * ISR), bw = f / q;
            k[b] = 1.0f / q;
            a1[b] = 1.0f / (1.0f + g * (g + k[b]));
            a2[b] = g * a1[b];
            a3[b] = g * a2[b];
            w[b] = WT[b] * (b ? bright : 1.0f) * k[b] * 0.35f * fm_rsqrtf(FM_PI * bw * ISR);
        }
        for (i = 0; i < n; i++) {
            float x = rndf(&v->rng), y = 0.0f;
            for (b = 0; b < 3u; b++) {
                float v3 = x - v->ic2[b], v1 = a1[b] * v->ic1[b] + a2[b] * v3, v2 = v->ic2[b] + a2[b] * v->ic1[b] + a3[b] * v3;
                v->ic1[b] = 2.0f * v1 - v->ic1[b];
                v->ic2[b] = 2.0f * v2 - v->ic2[b];
                y += w[b] * v1;
            }
            out[i] = y;
        }
        for (b = 0; b < 3u; b++) {
            v->ic1[b] = fm_flush(v->ic1[b]);
            v->ic2[b] = fm_flush(v->ic2[b]);
        }
        break;
    }
    default: {                            /* CARRIER: a self-modulating whistle, beating against its twin */
        float beta = (0.07f + 0.22f * bright) * (1.0f + 0.6f * v->wan);
        float inc2 = inc * (2.0f + 0.0025f + 0.002f * v->wan);
        for (i = 0; i < n; i++) {
            float y;
            v->ph += inc;
            v->ph -= (float)(int32_t)v->ph;
            v->ph2 += inc2;
            v->ph2 -= (float)(int32_t)v->ph2;
            y = fm_sin_turns(v->ph + beta * v->y1);
            v->y1 = 0.5f * (y + v->y1);
            out[i] = y + 0.18f * fm_sin_turns(v->ph2);
        }
        break;
    }
    }
}

/* ------------------------------------------------------------- feedback --- */
#define FBN 4096u
static float fb_l[FBN] PLAT_POOL, fb_r[FBN] PLAT_POOL;
static struct {
    uint32_t w;
    float len;                            /* the loop's length now, samples (glides to its target) */
    float lpl, lpr, hpl, hpr, env, g;
} fbs;

static inline float fb_read(const float *b, float d)
{
    int32_t di = (int32_t)d;
    float fr = d - (float)di;
    uint32_t r0 = (fbs.w - (uint32_t)di) & (FBN - 1u), r1 = (r0 - 1u) & (FBN - 1u);
    return b[r0] + fr * (b[r1] - b[r0]);
}

/* --------------------------------------------------------------- glitch --- */
#define GLN 16384u                        /* 0.37 s of stereo at 16 bits */
#define GSCALE 8000.0f
static int16_t gbuf[2u * GLN] PLAT_POOL;
static struct {
    uint32_t w;                           /* write index (wraps) */
    uint32_t kind;                        /* GL_* now */
    int32_t left;                         /* samples left of it (held ones: refreshed) */
    uint32_t ri;                          /* read index */
    float rf, rate;                       /* fraction, rate */
    uint32_t start, len;                  /* STUTTER's slice */
    uint32_t reading;                     /* the output comes from the buffer */
    float duck;                           /* the switch's dip: 0..1 */
    uint32_t pending;                     /* a switch waits for the dip to reach 0 */
    uint32_t p_kind;
    int32_t p_left;
    float crush_q, hold_l, hold_r;
    uint32_t hold_n, hold_k;
    float drop_g, iv, ring_ph;
    float amt;
    uint32_t held_prev;
} gl;

static inline float g_at(uint32_t idx, uint32_t c) { return (float)gbuf[2u * (idx & (GLN - 1u)) + c] * (1.0f / GSCALE); }

static void glitch_start(uint32_t kind, int32_t len)
{
    gl.pending = 1;
    gl.p_kind = kind;
    gl.p_left = len;
}

/* the dip has reached 0: what was asked begins */
static void glitch_apply(void)
{
    uint32_t k = gl.p_kind;
    gl.kind = k;
    gl.left = gl.p_left;
    gl.rf = 0.0f;
    gl.rate = 1.0f;
    gl.reading = 0;
    switch (k) {
    case GL_STUTTER:
        gl.len = (uint32_t)fm_clampf((float)gl.len, 900.0f, 9000.0f);
        gl.start = gl.w - gl.len;
        gl.ri = gl.start;
        gl.reading = 1;
        break;
    case GL_REVERSE:
        gl.ri = gl.w - 1u;
        gl.rate = -1.0f;
        gl.reading = 1;
        break;
    case GL_SLIP:
        gl.ri = gl.w - 1u;
        gl.rate = 1.0f;
        gl.reading = 1;
        break;
    case GL_CRUSH:
        gl.crush_q = 4.0f + 28.0f * rnd01(&rng);
        gl.hold_k = 1u + (xs(&rng) % 7u);
        break;
    default:
        break;
    }
    eng_vis.glitch_seq++;
}

/* ---------------------------------------------------------------- wash --- */
static const uint32_t AP_LEN[4] = {211, 347, 491, 613};
static const uint32_t LN_LEN[4] = {3203, 3881, 4451, 5113};
static float ap_buf[211 + 347 + 491 + 613] PLAT_POOL;
static float ln_buf[3203 + 3881 + 4451 + 5113 + 64] PLAT_POOL;
static struct {
    float *ap[4], *ln[4];
    uint32_t api[4], lni[4];
    float lp[4], pre, mph;
} wv;

static inline float ln_read(uint32_t k, float back)   /* line k, back samples ahead of the oldest (modulation) */
{
    uint32_t len = LN_LEN[k], b = (uint32_t)back, i0 = wv.lni[k] + b, i1;
    float fr = back - (float)b, a, c;
    if (i0 >= len)
        i0 -= len;
    i1 = i0 + 1u >= len ? i0 + 1u - len : i0 + 1u;
    a = wv.ln[k][i0];
    c = wv.ln[k][i1];
    return a + fr * (c - a);
}

/* ---------------------------------------------------------------- state --- */
static float bufL[BLK], bufR[BLK], tmp[BLK];
static struct {
    float clarity, lp_a, het_ph, het_amp, het_f, tstat;
    float snow_lp1[2], snow_lp2[2], sig_lp[2];
    float crk[2], spark, spark_env;
    float burst, deg, deg_ph, deg_t, thump_ph, pwr, pwr_on_t;
    uint32_t burst_seq, deg_seq, was_on;
    float pg;
    float dc_x[2], dc_y[2], comp_env, comp_g;
    wander_t drift_w, tune_w;
    float lfo_ph;
    float sm_snow, sm_field, sm_fb, sm_wash, sm_colour, sm_crackle;
    uint32_t emitter;
    float rms_acc;
} st;

void eng_init(void)
{
    uint32_t i, o = 0;
    for (i = 0; i < NVS; i++) {
        vs[i].rng = 0xA5A5A5u + i * 104729u;
        voice_reset(&vs[i], eng_ctl.emitter);
        vs[i].hz = 110.0f;
    }
    for (i = 0; i < 4u; i++) {
        wv.ap[i] = ap_buf + o;
        o += AP_LEN[i];
    }
    for (o = 0, i = 0; i < 4u; i++) {
        wv.ln[i] = ln_buf + o;
        o += LN_LEN[i];
    }
    fbs.len = 2000.0f;
    st.pwr = eng_ctl.power ? 1.0f : 0.0f;  /* (off at boot: the app switches it on, and the tube warms) */
    st.pg = st.pwr;
    st.was_on = eng_ctl.power != 0;
    st.comp_g = 1.0f;
    gl.duck = 1.0f;
    st.emitter = eng_ctl.emitter;
}

void eng_panic(void)
{
    uint32_t i;
    for (i = 0; i < NVS; i++)
        vs[i].env = 0.0f;
    for (i = 0; i < FBN; i++)
        fb_l[i] = fb_r[i] = 0.0f;
    for (i = 0; i < sizeof ln_buf / sizeof ln_buf[0]; i++)
        ln_buf[i] = 0.0f;
    for (i = 0; i < sizeof ap_buf / sizeof ap_buf[0]; i++)
        ap_buf[i] = 0.0f;
    for (i = 0; i < 2u * GLN; i++)
        gbuf[i] = 0;
}

static inline float soft_limit(float x)   /* linear to 0.7, then a tanh knee to 0.97 */
{
    float a = fm_fabsf(x);
    if (a <= 0.7f)
        return x;
    a = 0.7f + 0.27f * fm_tanhf((a - 0.7f) * (1.0f / 0.27f));
    return x < 0.0f ? -a : a;
}

void eng_render(int32_t *lr, uint32_t n, float gain)
{
    uint32_t i, k, type = eng_ctl.emitter % NEM;
    float t_snow = eng_ctl.snow, t_field = eng_ctl.field, t_fb = eng_ctl.feedback, t_wash = eng_ctl.wash;
    float t_colour = eng_ctl.colour, t_crackle = eng_ctl.crackle, drift = eng_ctl.drift, glitch = eng_ctl.glitch;
    float pitchmul, tune, d, c, c0, fbhz, sq_rms = 0.0f, sig_peak = 0.0f;
    int power = eng_ctl.power != 0;
    if (n > BLK)
        n = BLK;
    eng_vis.blocks++;

    /* the knobs glide a little (a block at a time) */
    st.sm_snow += (t_snow - st.sm_snow) * 0.15f;
    st.sm_field += (t_field - st.sm_field) * 0.15f;
    st.sm_fb += (t_fb - st.sm_fb) * 0.08f;
    st.sm_wash += (t_wash - st.sm_wash) * 0.08f;
    st.sm_colour += (t_colour - st.sm_colour) * 0.15f;
    st.sm_crackle += (t_crackle - st.sm_crackle) * 0.15f;

    if (type != st.emitter) {             /* ALGO: every voice becomes the new type */
        st.emitter = type;
        for (k = 0; k < NVS; k++)
            voice_reset(&vs[k], type);
    }

    /* drift: the pitch wanders, and with LFO on the tuning sways on and off the station */
    pitchmul = fm_exp2f(wander(&st.drift_w, 40, 200, 0.01f) * (0.004f + 0.05f * drift));
    tune = eng_ctl.tune;
    if (eng_ctl.lfo) {
        st.lfo_ph += (float)n * ISR * (1.0f / 23.0f);
        st.lfo_ph -= (float)(int32_t)st.lfo_ph;
        tune += (0.12f + 0.55f * drift) * (0.65f * fm_sin_turns(st.lfo_ph) + 0.35f * wander(&st.tune_w, 60, 300, 0.01f));
    }
    d = fm_fabsf(tune);
    c = fm_expf(-(d * d) * (1.0f / (0.1f * 0.1f)));
    c0 = st.clarity;
    st.clarity = c;
    eng_vis.clarity = c;

    /* events */
    if (eng_ctl.burst_seq != st.burst_seq) {
        st.burst_seq = eng_ctl.burst_seq;
        st.burst = 1.0f;
    }
    if (power && !st.was_on) {            /* power on: a thump and a burst of static as the tube warms */
        st.burst = fm_maxf(st.burst, 0.7f);
        st.deg = 0.45f;
        st.deg_t = 0.0f;
        st.thump_ph = 0.0f;
    }
    st.was_on = (uint32_t)power;
    if (eng_ctl.degauss_seq != st.deg_seq) {
        st.deg_seq = eng_ctl.degauss_seq;
        st.deg = 1.0f;
        st.deg_t = 0.0f;
        st.thump_ph = 0.0f;
    }

    /* ---- emitters ---- */
    for (i = 0; i < n; i++)
        bufL[i] = bufR[i] = 0.0f;
    for (k = 0; k < NVS; k++) {
        vstate_t *v = &vs[k];
        float tgt, hz, lvl, bright, pl, pr, e0;
        if (k == 0) {
            tgt = power ? st.sm_field : 0.0f;
            hz = eng_ctl.station_hz;
            bright = 0.55f;
        } else {
            eng_voice_ctl_t *vc = &eng_ctl.v[k - 1u];
            if (vc->seq != v->seq) {      /* a new press */
                v->seq = vc->seq;
                v->hz = vc->hz;
                if (type == EM_PACKET) {
                    v->pat = xs(&v->rng) | 0x8001u;
                    v->bit = 0;
                    v->gap = 0;
                }
            }
            tgt = vc->gate && power ? 0.3f + 0.7f * vc->vel : 0.0f;
            hz = vc->hz;
            bright = 0.25f + 0.75f * vc->vel;
        }
        if (tgt == 0.0f && v->env < 1e-4f) {
            v->env = 0.0f;
            if (k)
                eng_vis.vlev[k - 1u] = 0.0f;
            continue;
        }
        v->hz += (hz - v->hz) * 0.5f;
        emit(v, fm_clampf(v->hz * pitchmul, 20.0f, 9000.0f), bright, tmp, n);
        lvl = EMIT_GAIN[type] * (k ? 0.75f : 0.9f);
        pl = 0.5f - 0.5f * PAN[k];
        pr = 0.5f + 0.5f * PAN[k];
        pl = fm_sqrtf(pl) * 1.41f;
        pr = fm_sqrtf(pr) * 1.41f;
        e0 = v->env;
        for (i = 0; i < n; i++) {
            float s;
            v->env += (tgt - v->env) * (tgt > v->env ? 0.008f : 0.00025f);
            s = tmp[i] * v->env * lvl;
            bufL[i] += s * pl;
            bufR[i] += s * pr;
        }
        if (k)
            eng_vis.vlev[k - 1u] = 0.5f * (e0 + v->env);
    }

    /* ---- tuning, snow, crackle, bursts, the degauss thump ---- */
    {
        float lp_t = 1.0f - fm_expf(-FM_TWO_PI * (350.0f + 15000.0f * c * c) * ISR);
        float het_f = (140.0f + 5200.0f * d) * (1.0f + 0.004f * st.drift_w.cur), het_inc = het_f * ISR;
        float het_amp = 0.2f * (1.0f - c) * fm_clampf(1.25f - d, 0.0f, 1.0f) * (power ? 1.0f : 0.0f);
        float tstat = (1.0f - c) * 0.42f * (power ? 1.0f : 0.0f);
        float snow = st.sm_snow * st.sm_snow * 0.55f * (power ? 1.0f : 0.0f);
        float col = st.sm_colour, w1, w2, w3;
        float pcrk = st.sm_crackle * st.sm_crackle * 0.0016f + (1.0f - c) * 0.00012f + st.burst * 0.002f;
        float a1 = 1.0f - fm_expf(-FM_TWO_PI * 250.0f * ISR), a2 = 1.0f - fm_expf(-FM_TWO_PI * 3000.0f * ISR);
        float het0 = st.het_amp, cg0 = c0, dc = (c - c0) / (float)n, dh = (het_amp - het0) / (float)n;
        float crk_lvl = 0.25f + 0.75f * st.sm_crackle;
        if (col < 0.5f) {
            w1 = (1.0f - 2.0f * col) * 7.5f;
            w2 = 2.0f * col * 2.2f;
            w3 = 0.0f;
        } else {
            w1 = 0.0f;
            w2 = (2.0f - 2.0f * col) * 2.2f;
            w3 = 2.0f * col - 1.0f;
        }
        st.het_amp = het_amp;
        eng_vis.het = het_amp;
        for (i = 0; i < n; i++) {
            float cg = cg0 + dc * (float)i, ha = het0 + dh * (float)i, nl = 0.0f, nr = 0.0f, sl, sr, h, b = st.burst, x;
            uint32_t ch;
            /* the signal: faded and muffled off the station, ducked by a burst */
            st.sig_lp[0] += (bufL[i] - st.sig_lp[0]) * lp_t;
            st.sig_lp[1] += (bufR[i] - st.sig_lp[1]) * lp_t;
            sl = st.sig_lp[0] * cg * (1.0f - 0.85f * b);
            sr = st.sig_lp[1] * cg * (1.0f - 0.85f * b);
            /* the heterodyne */
            st.het_ph += het_inc;
            st.het_ph -= (float)(int32_t)st.het_ph;
            h = ha * fm_sin_turns(st.het_ph);
            /* snow, in colour; static from the tuning and bursts is bright */
            for (ch = 0; ch < 2u; ch++) {
                float w = rndf(&rng), s;
                st.snow_lp1[ch] += (w - st.snow_lp1[ch]) * a1;
                st.snow_lp2[ch] += (w - st.snow_lp2[ch]) * a2;
                s = snow * (w1 * st.snow_lp1[ch] + w2 * st.snow_lp2[ch] + w3 * w);
                s += (tstat + 0.6f * b) * (0.6f * w + 0.9f * st.snow_lp2[ch]);
                if (ch)
                    nr = s;
                else
                    nl = s;
            }
            /* crackle: clicks, and now and then a spark (a short burst of noise) */
            if (rnd01(&rng) < pcrk) {
                float a = crk_lvl * (0.3f + 0.7f * rnd01(&rng)) * (rndf(&rng) < 0.0f ? -1.0f : 1.0f);
                float p = rnd01(&rng);
                st.crk[0] += a * (1.0f - p) * 1.6f;
                st.crk[1] += a * p * 1.6f;
                if (rnd01(&rng) < 0.04f)
                    st.spark_env = 0.5f * crk_lvl;
            }
            x = st.spark_env * rndf(&rng);
            st.spark_env *= 0.9993f;
            nl += st.crk[0] + x;
            nr += st.crk[1] + x;
            st.crk[0] *= -0.45f;                  /* (a click rings a few samples) */
            st.crk[1] *= -0.45f;
            /* the degauss: a thump falling in pitch, and a decaying mains buzz */
            if (st.deg > 0.001f) {
                float tf = 70.0f - 35.0f * fm_minf(st.deg_t * 2.0f, 1.0f), th, bz;
                st.deg_t += ISR;
                st.thump_ph += tf * ISR;
                st.thump_ph -= (float)(int32_t)st.thump_ph;
                th = fm_sin_turns(st.thump_ph) * fm_expf(-st.deg_t * 6.0f) * 1.1f;
                bz = fm_sin_turns(st.thump_ph * 3.0f) * fm_sin_turns(st.deg_t * 50.0f) * 0.25f * st.deg;
                st.deg *= 0.99996f;
                nl += th + bz;
                nr += th + bz;
            }
            bufL[i] = sl + h + nl;
            bufR[i] = sr + h + nr;
            st.burst *= 0.99991f;                 /* (about 250 ms) */
        }
        eng_vis.burst = st.burst;
        eng_vis.degauss = st.deg;
        eng_vis.static_lvl = fm_minf(1.0f, snow * 1.6f + tstat * 1.8f + st.burst);
    }

    /* ---- feedback: crossed delays, tuned to the newest key ---- */
    {
        float fbk = st.sm_fb, g, wet = 0.75f * fm_powf(fbk + 1e-6f, 0.7f), tgt, kk = 1.0f, e = fbs.env;
        float lpa = 1.0f - fm_expf(-FM_TWO_PI * (2200.0f + 2500.0f * fbk) * ISR);
        fbhz = fm_clampf(eng_ctl.fb_hz * pitchmul, 30.0f, 4000.0f);
        tgt = SR / fbhz;
        while (tgt * kk < 1400.0f)
            kk *= 2.0f;
        tgt *= kk;
        if (tgt > 7600.0f)
            tgt = 7600.0f;
        g = 1.12f * fm_powf(fbk + 1e-6f, 1.2f);
        if (e > 0.38f)                            /* the guard: a loop that sings too loud is turned down */
            g *= 0.38f / e;
        fbs.g = g;
        for (i = 0; i < n; i++) {
            float ol, or_, xl, xr;
            fbs.len += (tgt - fbs.len) * 0.0015f;
            ol = fb_read(fb_l, fbs.len * 0.51f);
            or_ = fb_read(fb_r, fbs.len * 0.49f);
            fbs.lpl += (or_ - fbs.lpl) * lpa;         /* (crossed: right into left) */
            fbs.lpr += (ol - fbs.lpr) * lpa;
            fbs.hpl += (fbs.lpl - fbs.hpl) * 0.006f;  /* (and no DC or rumble round the loop) */
            fbs.hpr += (fbs.lpr - fbs.hpr) * 0.006f;
            xl = fm_tanhf(g * (fbs.lpl - fbs.hpl));
            xr = fm_tanhf(g * (fbs.lpr - fbs.hpr));
            fb_l[fbs.w] = fm_flush(bufL[i] + xl);
            fb_r[fbs.w] = fm_flush(bufR[i] + xr);
            fbs.w = (fbs.w + 1u) & (FBN - 1u);
            e = fm_maxf(fm_fabsf(xl), fm_fabsf(xr)) > e ? fm_maxf(fm_fabsf(xl), fm_fabsf(xr)) : e * 0.9997f;
            bufL[i] += wet * ol;
            bufR[i] += wet * or_;
        }
        fbs.env = e;
        eng_vis.fb_energy = e * fbk;
    }

    /* ---- glitch ---- */
    {
        uint32_t held = (eng_ctl.hold_stutter ? 1u : 0u) | (eng_ctl.hold_crush ? 2u : 0u) | (eng_ctl.hold_slip ? 4u : 0u);
        float pstart = glitch * glitch * 0.05f, deg = st.deg;
        if (held != gl.held_prev) {               /* a hold pressed or let go */
            uint32_t pressed = held & ~gl.held_prev;
            gl.held_prev = held;
            if (pressed & 1u) {
                float per = SR / fbhz;
                gl.len = (uint32_t)(per * (float)(uint32_t)(3900.0f / per + 1.0f));
                glitch_start(GL_STUTTER, 1 << 30);
            } else if (pressed & 4u)
                glitch_start(GL_SLIP, 1 << 30);
            else if (pressed & 2u)
                glitch_start(GL_CRUSH, 1 << 30);
            else if (!held)
                glitch_start(GL_NONE, 0);
        } else if (!held && !gl.pending && (gl.kind == GL_NONE || gl.left <= 0)) {
            if (gl.kind != GL_NONE)
                glitch_start(GL_NONE, 0);
            else if (power && rnd01(&rng) < pstart) {
                uint32_t r = xs(&rng) % 100u;
                if (r < 30u) {
                    gl.len = 1500u + xs(&rng) % 7000u;
                    glitch_start(GL_STUTTER, (int32_t)(gl.len * (2u + xs(&rng) % 3u)));
                } else if (r < 48u)
                    glitch_start(GL_REVERSE, 3000 + (int32_t)(xs(&rng) % 4500u));
                else if (r < 65u)
                    glitch_start(GL_DROP, 900 + (int32_t)(xs(&rng) % 5000u));
                else if (r < 85u)
                    glitch_start(GL_CRUSH, 4000 + (int32_t)(xs(&rng) % 16000u));
                else
                    glitch_start(GL_SLIP, 8000 + (int32_t)(xs(&rng) % 16000u));
            }
        }
        gl.iv += ((eng_ctl.hold_invert ? 1.0f : 0.0f) - gl.iv) * 0.15f;
        eng_vis.invert = gl.iv;
        for (i = 0; i < n; i++) {
            float l = bufL[i], r = bufR[i], wob = 0.0f;
            int32_t vl, vr;
            /* into the buffer, always */
            vl = (int32_t)(l * GSCALE);
            vr = (int32_t)(r * GSCALE);
            gbuf[2u * gl.w] = (int16_t)(vl > 32767 ? 32767 : vl < -32768 ? -32768 : vl);
            gbuf[2u * gl.w + 1u] = (int16_t)(vr > 32767 ? 32767 : vr < -32768 ? -32768 : vr);
            gl.w = (gl.w + 1u) & (GLN - 1u);
            /* the dip around a switch */
            if (gl.pending) {
                gl.duck -= 1.0f / 48.0f;
                if (gl.duck <= 0.0f) {
                    gl.duck = 0.0f;
                    gl.pending = 0;
                    glitch_apply();
                }
            } else if (gl.duck < 1.0f)
                gl.duck = fm_minf(1.0f, gl.duck + 1.0f / 48.0f);
            /* power: the tape slows (read the buffer at the power's rate), then silence */
            if (power)                            /* (linear: off in 0.6 s, the slowing tape's lag fits the buffer) */
                st.pwr = fm_minf(1.0f, st.pwr + 1.0f / (0.45f * SR));
            else
                st.pwr = fm_maxf(0.0f, st.pwr - 1.0f / (0.6f * SR));
            if (deg > 0.02f)                      /* the degauss wobbles everything: a delay that swings from 0 */
                wob = deg * deg * 260.0f * (1.0f - fm_cosf(FM_TWO_PI * 4.3f * st.deg_t));
            if (gl.reading || st.pwr < 0.999f || wob > 0.0f) {
                float rate = gl.rate, rl, rr;
                uint32_t lag;
                if (gl.kind == GL_SLIP)           /* half speed, with the tape's flutter */
                    rate = 0.5f + 0.03f * fm_sin_turns((float)(gl.left & 8191) * (1.0f / 8192.0f) * 6.0f);
                if (!power)
                    rate *= st.pwr;
                if (!gl.reading && (st.pwr < 0.999f || wob > 0.0f)) {
                    if (!power && st.pwr < 0.999f && rate < 1.0f) {   /* (start reading where we are) */
                        gl.reading = 1;
                        gl.ri = gl.w - 2u;
                        gl.rf = 0.0f;
                    }
                }
                if (gl.reading) {
                    uint32_t i0 = gl.ri - (uint32_t)wob;
                    float fr = gl.rf;
                    rl = g_at(i0, 0) + fr * (g_at(i0 + 1u, 0) - g_at(i0, 0));
                    rr = g_at(i0, 1) + fr * (g_at(i0 + 1u, 1) - g_at(i0, 1));
                    gl.rf += rate;
                    while (gl.rf >= 1.0f) {
                        gl.rf -= 1.0f;
                        gl.ri++;
                    }
                    while (gl.rf < 0.0f) {
                        gl.rf += 1.0f;
                        gl.ri--;
                    }
                    if (gl.kind == GL_STUTTER && gl.ri - gl.start >= gl.len)
                        gl.ri -= gl.len;
                    lag = gl.w - gl.ri;
                    if (lag > GLN - 600u || lag < 2u) {   /* the buffer runs out: a tape skip */
                        if (gl.kind == GL_STUTTER) {
                            gl.start = gl.w - gl.len;
                            gl.ri = gl.start;
                        } else if (gl.kind == GL_SLIP || gl.kind == GL_REVERSE || !power) {
                            gl.ri = gl.w - 2u;
                            if (gl.kind == GL_REVERSE)
                                gl.ri = gl.w - 2u;
                        } else
                            gl.ri = gl.w - 2u;
                    }
                    l = rl;
                    r = rr;
                } else {                              /* the wobble alone: a swinging delay */
                    uint32_t i0 = gl.w - 2u - (uint32_t)wob;
                    float fr = wob - (float)(uint32_t)wob;
                    l = g_at(i0, 0) - fr * (g_at(i0, 0) - g_at(i0 - 1u, 0));
                    r = g_at(i0, 1) - fr * (g_at(i0, 1) - g_at(i0 - 1u, 1));
                }
            }
            if (gl.kind == GL_CRUSH) {                /* fewer bits, fewer samples */
                if (++gl.hold_n >= gl.hold_k) {
                    gl.hold_n = 0;
                    gl.hold_l = (float)(int32_t)(l * gl.crush_q + (l > 0.0f ? 0.5f : -0.5f)) / gl.crush_q;
                    gl.hold_r = (float)(int32_t)(r * gl.crush_q + (r > 0.0f ? 0.5f : -0.5f)) / gl.crush_q;
                }
                l = gl.hold_l;
                r = gl.hold_r;
            }
            gl.drop_g += ((gl.kind == GL_DROP ? 0.0f : 1.0f) - gl.drop_g) * 0.02f;
            if (gl.iv > 0.001f) {                     /* GLO: ring modulation */
                float m;
                gl.ring_ph += fm_clampf(fbhz * 0.5f + 30.0f, 30.0f, 1500.0f) * ISR;
                gl.ring_ph -= (float)(int32_t)gl.ring_ph;
                m = 1.0f - gl.iv + gl.iv * 1.4f * fm_sin_turns(gl.ring_ph);
                l *= m;
                r *= m;
            }
            {
                float gg = gl.duck * gl.drop_g * (power ? fm_minf(1.0f, st.pwr * 1.6f) : st.pwr);
                bufL[i] = l * gg;
                bufR[i] = r * gg;
            }
            if (gl.left > 0)
                gl.left--;
        }
        if (!power && st.pwr < 0.01f) {               /* off: reading stops, the buffer empties into silence */
            gl.reading = 0;
            if (gl.kind != GL_NONE && !gl.pending)
                gl.kind = GL_NONE;
        }
        if (power && st.pwr < 0.999f && gl.kind == GL_NONE && gl.reading)
            gl.reading = 0;                           /* (back on: straight from the signal) */
        if (gl.kind == GL_NONE && !gl.pending && gl.reading && st.pwr >= 0.999f)
            gl.reading = 0;
        eng_vis.glitch = gl.kind;
        eng_vis.glitch_amt = gl.kind == GL_CRUSH ? 1.0f - gl.crush_q / 32.0f : 1.0f;
        eng_vis.power = st.pwr;
    }

    /* ---- wash ---- */
    {
        float wash = st.sm_wash, t60 = 3.5f + 13.0f * wash, gk[4], mix_d = 1.0f - 0.45f * wash, mix_w = 1.3f * wash;
        float damp = 0.22f, pre_a = 1.0f - fm_expf(-FM_TWO_PI * 2600.0f * ISR), we = 0.0f;
        for (k = 0; k < 4u; k++)
            gk[k] = fm_expf(-6.9078f * (float)LN_LEN[k] * ISR / t60);
        wv.mph += (float)n * ISR * 0.13f;
        wv.mph -= (float)(int32_t)wv.mph;
        for (i = 0; i < n; i++) {
            float x, o[4], s, m1 = 8.0f + 7.0f * fm_sin_turns(wv.mph + (float)i * ISR * 0.13f), wl, wr;
            uint32_t j;
            wv.pre += ((bufL[i] + bufR[i]) * 0.5f - wv.pre) * pre_a;
            x = wv.pre;
            for (j = 0; j < 4u; j++) {                    /* diffusion */
                float *b = wv.ap[j], y = b[wv.api[j]], u = x + 0.62f * y;
                b[wv.api[j]] = u;
                x = y - 0.62f * u;
                if (++wv.api[j] >= AP_LEN[j])
                    wv.api[j] = 0;
            }
            o[0] = ln_read(0, m1);
            o[1] = ln_read(1, 0.0f);
            o[2] = ln_read(2, 16.0f - m1);
            o[3] = ln_read(3, 0.0f);
            for (j = 0; j < 4u; j++)
                wv.lp[j] += (o[j] - wv.lp[j]) * damp;     /* dark */
            s = 0.5f * (wv.lp[0] + wv.lp[1] + wv.lp[2] + wv.lp[3]);
            for (j = 0; j < 4u; j++) {                    /* Householder: every line into every other */
                float fbv = (wv.lp[j] - s) * gk[j] + x * (j & 1u ? -0.5f : 0.5f);
                wv.ln[j][wv.lni[j]] = fm_flush(fbv);
                if (++wv.lni[j] >= LN_LEN[j])
                    wv.lni[j] = 0;
            }
            wl = wv.lp[0] + 0.6f * wv.lp[2];
            wr = wv.lp[1] + 0.6f * wv.lp[3];
            we = fm_maxf(we, fm_fabsf(wl));
            bufL[i] = bufL[i] * mix_d + wl * mix_w;
            bufR[i] = bufR[i] * mix_d + wr * mix_w;
        }
        eng_vis.wash_energy = we * wash;
    }

    /* ---- DC, compressor, limiter, out (power off cuts the wash's tail too) ---- */
    {
        float pg1 = power ? 1.0f : st.pwr;
        for (i = 0; i < n; i++) {
            float p = st.pg + (pg1 - st.pg) * (float)i / (float)n;
            bufL[i] *= p;
            bufR[i] *= p;
        }
        st.pg = pg1;
    }
    for (i = 0; i < n; i++) {
        float l = bufL[i], r = bufR[i], pk;
        st.dc_y[0] = l - st.dc_x[0] + 0.99857f * st.dc_y[0];
        st.dc_x[0] = l;
        st.dc_y[1] = r - st.dc_x[1] + 0.99857f * st.dc_y[1];
        st.dc_x[1] = r;
        l = st.dc_y[0];
        r = st.dc_y[1];
        pk = fm_maxf(fm_fabsf(l), fm_fabsf(r));
        sig_peak = fm_maxf(sig_peak, pk);
        st.comp_env = pk > st.comp_env ? st.comp_env + (pk - st.comp_env) * 0.05f : st.comp_env * 0.99985f;
        st.comp_g = st.comp_env > 0.75f ? 0.75f / st.comp_env : 1.0f;
        l = soft_limit(l * st.comp_g);
        r = soft_limit(r * st.comp_g);
        sq_rms += l * l + r * r;
        if (!(i & 1u)) {
            uint32_t h = eng_vis.hist_w;
            eng_vis.scope[(i >> 1) & (ENG_SCOPE - 1u)] = 0.5f * (l + r);
            eng_vis.scope_s[(i >> 1) & (ENG_SCOPE - 1u)] = 0.5f * (l - r);
            eng_vis.hist[h] = 0.5f * (l + r);
            eng_vis.hist_w = (h + 1u) & (ENG_HIST - 1u);
        }
        lr[2u * i] = (int32_t)(l * gain);
        lr[2u * i + 1u] = (int32_t)(r * gain);
    }
    st.dc_y[0] = fm_flush(st.dc_y[0]);
    st.dc_y[1] = fm_flush(st.dc_y[1]);
    eng_vis.level = fm_sqrtf(sq_rms / (2.0f * (float)n));
    if (sig_peak > eng_vis.peak)
        eng_vis.peak = sig_peak;
    eng_vis.bits = vs[0].pat;
}

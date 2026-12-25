/* DEAD AIR: the sound engine (dsp/engine.c, an o2 unit).
 * Signal path: emitters -> tuning -> (+ snow, crackle) -> feedback -> glitch -> wash -> soft limiter.
 * The main loop writes eng_ctl; the audio interrupt reads it once a block and writes eng_vis for the screen. */
#pragma once
#include <stdint.h>

enum { EM_MAINS, EM_WHINE, EM_PACKET, EM_WIRE, EM_AIR, EM_CARRIER, NEM };
#define ENG_NVOICE 5                     /* keys played at once, beside the background field */

/* the glitch the output is in (eng_vis.glitch): the screen breaks the same way at the same moment */
enum { GL_NONE, GL_STUTTER, GL_REVERSE, GL_DROP, GL_CRUSH, GL_SLIP, NGL };

typedef struct {
    volatile float hz;                   /* the key's pitch */
    volatile float vel;                  /* 0..1 */
    volatile uint32_t gate;              /* 1 held */
    volatile uint32_t seq;               /* a new press: the voice starts again */
} eng_voice_ctl_t;

typedef struct {
    volatile uint32_t emitter;           /* EM_* */
    volatile float station_hz;           /* the background field's pitch */
    volatile float tune;                 /* -1 .. 1, 0 = on the station */
    volatile float snow, colour, field, crackle, feedback, drift, glitch, wash;   /* 0..1 */
    volatile uint32_t lfo;               /* the tuning drifts by itself (LFO toggle) */
    volatile uint32_t hold_stutter, hold_crush, hold_slip, hold_invert;   /* FX, EDIT, ENV, GLO held */
    volatile uint32_t power;             /* 1 on (PLAY) */
    volatile uint32_t degauss_seq;       /* + 1: a degauss thump (REC) */
    volatile uint32_t burst_seq;         /* + 1: a burst of static (a channel change) */
    volatile float fb_hz;                /* the pitch the feedback follows: the newest key's, else the station's */
    eng_voice_ctl_t v[ENG_NVOICE];
} eng_ctl_t;

#define ENG_SCOPE 128
typedef struct {
    volatile float level;                /* the output's RMS this block, 0..1 */
    volatile float clarity;              /* 1 on the station, 0 lost in static */
    volatile float het;                  /* the heterodyne whistle's level */
    volatile float static_lvl;           /* how much of the output is static (snow, tuning, bursts) */
    volatile float fb_energy;            /* the feedback loop's level */
    volatile float wash_energy;
    volatile uint32_t glitch;            /* GL_*: the one playing now */
    volatile float glitch_amt;           /* its strength (crush depth, slip depth) */
    volatile uint32_t glitch_seq;        /* + 1 at each new glitch */
    volatile float invert;               /* 0..1 the ring modulation (GLO) */
    volatile float power;                /* 0 off .. 1 on: the picture collapses with it */
    volatile float degauss;              /* 1 at the thump, decaying */
    volatile float burst;                /* 1 at a channel change, decaying */
    volatile float vlev[ENG_NVOICE];     /* each voice's level */
    volatile uint32_t bits;              /* the packet emitter's pattern now (the data picture) */
    volatile float scope[ENG_SCOPE];     /* the last block, mono (L + R) / 2, every other sample */
    volatile float scope_s[ENG_SCOPE];   /* .. and its side (L - R) / 2: the X-Y picture */
#define ENG_HIST 512u
    volatile float hist[ENG_HIST];       /* the last 512 mono samples at 22 kHz (every other one), a ring: the waterfall */
    volatile uint32_t hist_w;            /* where the next goes */
    volatile uint32_t blocks;            /* blocks rendered */
    volatile float peak;                 /* the largest |sample| since the screen last cleared it (before the limiter) */
} eng_vis_t;

extern eng_ctl_t eng_ctl;
extern eng_vis_t eng_vis;

void eng_init(void);
void eng_render(int32_t *lr, uint32_t n, float gain);   /* gain: full scale (24-bit) times MASTER */
void eng_panic(void);

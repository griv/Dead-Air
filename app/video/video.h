/* DEAD AIR: the picture (video/video.c, an o2 unit). Black, white and grey only.
 * vid_frame works out a frame at 120 x 120 (the feedback buffer, the ghost picture, the coarse snow) and the per-row
 * effects; vid_rows then makes screen rows from it at 240 x 240 (fine snow, scanlines, the hum bar, tearing,
 * interference, glitches, the power collapse, the text), a strip at a time, so input is read between strips. */
#pragma once
#include <stdint.h>

enum { P_NONE, P_TESTCARD, P_BARS, P_DATA, P_SCOPE, P_XY, P_WATERFALL, P_ZONE, P_RADAR, P_TITLE, NPIC };
#define VID_NBARS 5

typedef struct {
    uint32_t ms;                         /* now */
    uint32_t pic;                        /* P_*: the channel's ghost picture */
    uint32_t pic_seed;                   /* the channel (a picture's details differ by it) */
    float clarity;                       /* 1 tuned in: the picture shows through */
    float snow;                          /* the SNOW knob, 0..1 */
    float static_lvl;                    /* how much static the sound has */
    float feedback;                      /* the FEEDBACK knob, 0..1, and the loop's level */
    float fb_energy;
    float level;                         /* the sound's level */
    const volatile float *scope;         /* the last block of sound (ENG_SCOPE samples): mono, and its side */
    const volatile float *scope_s;
    uint32_t scope_n;
    const volatile float *hist;          /* the last ENG_HIST mono samples at 22 kHz, a ring from hist_w */
    uint32_t hist_n, hist_w;
    float title_card;                    /* 1: the title card instead of the channel's picture */
    uint32_t glitch;                     /* GL_* now */
    uint32_t glitch_seq;
    float glitch_amt;
    float invert;                        /* GLO: the negative picture, 0..1 */
    float slip;                          /* ENV held: the picture loses vertical hold */
    float power;                         /* 0 off .. 1 on */
    float degauss, burst, wash, het;
    uint32_t bits;                       /* the packet pattern (the data picture) */
    float bar_lvl[VID_NBARS], bar_hz[VID_NBARS];   /* held keys: their levels and pitches */
    const char *title, *value;           /* the text (0 / "": none) */
    int32_t bar;                         /* 0..100 a bar, -2 the tuning (tune), -1 none */
    int32_t tune;                        /* -100 .. 100 */
    float text_alpha;                    /* 0..1 (it fades) */
} vid_in_t;

void vid_init(void);
void vid_frame(const vid_in_t *in);
/* rows y0 .. y0 + n - 1 of the screen into dst (240 pixels a row, RGB565 in the panel's byte order) */
void vid_rows(uint16_t *dst, uint32_t y0, uint32_t n);
uint32_t vid_mean(void);                 /* the last frame's mean brightness, 0..255 (the flash check) */

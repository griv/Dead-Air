/* DEAD AIR: an fm1-base firmware. This header is the app's half of the contract with the platform
 * (device/unity.c, host/plat_host.c). */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "DEAD AIR"
#define APP_SPLASH_RGB RGB(220, 220, 220)
#define APP_BLOCK 256u                   /* frames per audio block: 5.8 ms at 44.1 kHz */
#define APP_TOUCH                        /* velocity from the keys (lib/touch.h) */
#define APP_CANVAS_PX (240u * 48u)       /* the screen is drawn in strips of 24 rows, two halves of this canvas */
#define APP_PALETTE 4u                   /* MONO: the platform's own screens in grey too */
/* MASTER: the cube of its position (the platform's default is the square), so the low half has room for
 * headphones: a quarter is -36 dB, half -18 dB (32-bit: 4096^2 >> 12 is 4096, times 4096 fits) */
#define APP_GAIN(m) ((((m) * (m)) >> 12) * (m) >> 12)
#define APP_SPLASH                       /* the first screen: black (the title follows as the tube warms) */
void app_splash(void);

/* the store: the app's settings (every channel), the panel calibration (the platform's), and their flash offsets */
enum { OBJ_SETTINGS, OBJ_PANEL, OBJ_NOBJ };
#define APP_STORE_MAP {0xFC000u, 0xDC000u}

/* the contract: the platform calls these */
void app_init(void);                     /* boot: the engine, then the saved settings (or the factory's) */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);   /* audio interrupt: n stereo frames, 24-bit */
void app_panic(void);                    /* silence now (before an update rewrites the flash) */
void app_ui_init(void);                  /* the first screen, after the splash */
void app_frame(void);                    /* the UI: input and a redraw, about 60 times a second */
void app_input_only(void);               /* between frames: input only */
void app_say(const char *a, const char *b);   /* a short message on the screen and to a screen reader */

/* the host simulator's checks (host/plat_host.c "expect") */
#define APP_HOST_EXPECT
int app_expect(const char *what, int *got);

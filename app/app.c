/* DEAD AIR: the controls, the channels, saving and MIDI; the sound is dsp/engine.c, the picture video/.
 * Part of the unity build (device/unity.c, host/plat_host.c), after the platform: gfx.c, lcd.c and announce.c are in
 * scope. */
#include "fastmath.h"
#include "dsp/engine.h"
#include "video/video.h"

/* ------------------------------------------------------------ channels --- */
#define NCH 12
enum { K_SNOW, K_FIELD, K_FEEDBACK, K_WASH, K_COLOUR, K_CRACKLE, K_DRIFT, K_GLITCH, NKNOB };

typedef struct {
    uint8_t emitter;                     /* EM_* */
    int8_t tune;                         /* -100 .. 100, 0 = on the station */
    uint16_t station;                    /* the station's pitch, 0.1 Hz */
    uint8_t knob[NKNOB];                 /* 0 .. 100 */
} chan_t;

typedef struct {
    const char *name;
    uint8_t pic;
    chan_t ch;
} preset_t;

/*                                         emitter     tune  station  snow field fb  wash col crk drift glitch */
static const preset_t PRESETS[NCH] = {
    {"SNOW",       P_NONE,     {EM_AIR,     0,  1100, {78, 35, 10, 55, 55, 25, 30, 10}}},
    {"MAINS",      P_SCOPE,    {EM_MAINS,   0,  1000, {25, 75, 15, 30, 40, 30, 15,  8}}},
    {"TESTCARD",   P_TESTCARD, {EM_CARRIER, 0,  5000, {30, 55, 10, 40, 60, 10, 10,  5}}},
    {"ROUTER",     P_DATA,     {EM_PACKET,  0,  8800, {20, 65, 20, 30, 70, 15, 20, 35}}},
    {"HOWL",       P_XY,        {EM_CARRIER, 0,  2200, {30, 45, 88, 60, 50, 20, 35, 15}}},
    {"AURORA",     P_BARS,     {EM_AIR,     0,  1960, {45, 60, 35, 85, 30,  5, 60,  5}}},
    {"FRIDGE",     P_BARS,     {EM_WHINE,   0,  1200, {15, 60, 10, 25, 35, 10, 25,  5}}},
    {"SUBSTATION", P_SCOPE,    {EM_WIRE,    0,  1000, {30, 80, 30, 45, 45, 55, 20, 15}}},
    {"LIFT",       P_WATERFALL, {EM_WHINE,   0,  3300, {25, 55, 25, 50, 50, 20, 40, 20}}},
    {"LAST TRAIN", P_ZONE,      {EM_WIRE,    0,   734, {35, 70, 40, 70, 35, 35, 45, 12}}},
    {"PHONE",      P_RADAR,     {EM_PACKET,  0,  2170, {25, 70, 15, 35, 60, 20, 15, 25}}},
    {"CLOSEDOWN",  P_TESTCARD, {EM_CARRIER, 0, 10000, {50, 45, 20, 75, 45, 15, 25, 10}}},
};
static const char *const EMIT_NAME[NEM] = {"MAINS", "WHINE", "PACKET", "WIRE", "AIR", "CARRIER"};
static const char *const KNOB_NAME[NKNOB] = {"SNOW", "FIELD", "FEEDBACK", "WASH", "COLOUR", "CRACKLE", "DRIFT", "GLITCH"};

#define SET_MAGIC 0x44454131u            /* "DEA1": the settings record; another magic loads the factory's */
typedef struct {
    uint32_t magic;
    uint8_t chan;                        /* 0 .. 11 */
    int8_t octave;                       /* -2 .. +2 */
    uint8_t lfo, arp, seq, home;         /* the toggles */
    uint8_t rsv[2];
    chan_t ch[NCH];
} settings_t;
static settings_t set;
static uint8_t set_dirty;

/* ------------------------------------------------------------ the engine --- */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    eng_render(lr, n, (float)master_q12 * (1.0f / 4096.0f) * 8388607.0f * 0.5f);   /* (-6 dB: headroom for ears) */
}

void app_panic(void)
{
    uint32_t i;
    for (i = 0; i < ENG_NVOICE; i++)
        eng_ctl.v[i].gate = 0;
    eng_panic();
}

static float note_hz(int32_t note) { return 440.0f * fm_exp2f((float)(note - 69) / 12.0f); }

static chan_t *cur(void) { return &set.ch[set.chan % NCH]; }

/* the channel's settings to the engine */
static void engine_params(void)
{
    const chan_t *c = cur();
    eng_ctl.emitter = c->emitter % NEM;
    eng_ctl.station_hz = (float)c->station * 0.1f;
    eng_ctl.tune = (float)c->tune * 0.01f;
    eng_ctl.snow = (float)c->knob[K_SNOW] * 0.01f;
    eng_ctl.field = (float)c->knob[K_FIELD] * 0.01f;
    eng_ctl.feedback = (float)c->knob[K_FEEDBACK] * 0.01f;
    eng_ctl.wash = (float)c->knob[K_WASH] * 0.01f;
    eng_ctl.colour = (float)c->knob[K_COLOUR] * 0.01f;
    eng_ctl.crackle = (float)c->knob[K_CRACKLE] * 0.01f;
    eng_ctl.drift = (float)c->knob[K_DRIFT] * 0.01f;
    eng_ctl.glitch = (float)c->knob[K_GLITCH] * 0.01f;
    eng_ctl.lfo = set.lfo;
}

/* --------------------------------------------------------------- voices --- */
/* up to five notes from the keys and MIDI; the newest one steers the feedback */
static struct {
    int16_t note[ENG_NVOICE];            /* -1 free */
    uint32_t age[ENG_NVOICE], clock;
    uint32_t seq;
} vo;

static void fb_follow(void)              /* the feedback follows the newest note held, else the station */
{
    uint32_t i, best = 0, found = 0;
    for (i = 0; i < ENG_NVOICE; i++)
        if (vo.note[i] >= 0 && eng_ctl.v[i].gate && vo.age[i] >= best) {
            best = vo.age[i];
            found = i + 1u;
        }
    eng_ctl.fb_hz = found ? eng_ctl.v[found - 1u].hz : eng_ctl.station_hz;
}

static void voice_on(int32_t note, uint32_t vel)
{
    uint32_t i, pick = 0, best = 0xFFFFFFFFu, found = 0;
    for (i = 0; i < ENG_NVOICE; i++)     /* the same note again, else the longest-free voice, else the oldest */
        if (vo.note[i] == note) {
            pick = i;
            found = 1;
        }
    for (i = 0; !found && i < ENG_NVOICE; i++)
        if (vo.note[i] < 0 && vo.age[i] < best) {
            best = vo.age[i];
            pick = i;
            found = 2;
        }
    for (i = 0; !found && i < ENG_NVOICE; i++)
        if (vo.age[i] < best) {
            best = vo.age[i];
            pick = i;
        }
    vo.note[pick] = (int16_t)note;
    vo.age[pick] = ++vo.clock;
    eng_ctl.v[pick].hz = note_hz(note);
    eng_ctl.v[pick].vel = (float)vel / 127.0f;
    eng_ctl.v[pick].seq = ++vo.seq;
    eng_ctl.v[pick].gate = 1;
    fb_follow();
}

static void voice_off(int32_t note)
{
    uint32_t i;
    for (i = 0; i < ENG_NVOICE; i++)
        if (vo.note[i] == note) {
            eng_ctl.v[i].gate = 0;
            vo.note[i] = -1;
            vo.age[i] = vo.clock;        /* (released: free, the longest-free taken first) */
        }
    fb_follow();
}

static void voices_off(void)
{
    uint32_t i;
    for (i = 0; i < ENG_NVOICE; i++) {
        eng_ctl.v[i].gate = 0;
        vo.note[i] = -1;
    }
    fb_follow();
}

/* ------------------------------------------------------------------- UI --- */
static uint32_t xs32(uint32_t *s)
{
    uint32_t x = *s ? *s : 0x2545F491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

static struct {
    char title[24], value[24];           /* the one line of text: a channel, or a parameter and its bar */
    int32_t bar;                         /* 0..100, -1 none; -2 the tuning (centred) */
    uint32_t text_t;                     /* when it was set (it fades after 2 s) */
    uint32_t keys, btn;
    uint8_t latched[NKEYS];              /* ARP: the keys latched, by note */
    int16_t key_note[NKEYS];             /* the note each key started (an octave change between press and release) */
    uint8_t alt;                         /* SEL: the knobs' second layer */
    uint8_t power;
    uint32_t save_t;                     /* SAVE went down (0: not held, or its hold acted) */
    uint32_t scan_next;                  /* SEQ: when the next channel comes */
    uint32_t deg_t;                      /* REC lit for a moment */
    uint32_t rng;
    uint32_t frame;
    uint32_t home_t, diag_until, diag_shown;   /* HOME held: the load readout */
    uint32_t fps_t, fps_n, fps;
    uint32_t title_until;                /* the title card shows until then (0: not now) */
} ui;

static void text_cpy(char *d, const char *s, uint32_t max)
{
    uint32_t i;
    for (i = 0; i + 1u < max && s && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static uint32_t text_len(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        n++;
    return n;
}

static void int_text(int32_t v, char *b, int sign, int pad2)
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (pad2 && n < 2)
        t[n++] = '0';
    if (v < 0)
        *b++ = '-';
    else if (sign)
        *b++ = v ? '+' : ' ';
    while (n)
        *b++ = t[--n];
    *b = 0;
}

/* the text on the screen, and to a screen reader */
static void show(const char *title, const char *value, int32_t bar)
{
    text_cpy(ui.title, title, sizeof ui.title);
    text_cpy(ui.value, value, sizeof ui.value);
    ui.bar = bar;
    ui.text_t = plat_ms() | 1u;
    if (ann_on()) {
        char t[52];
        text_cpy(t, title, 24);
        if (value && value[0]) {
            uint32_t k = 0;
            while (t[k])
                k++;
            t[k++] = ' ';
            text_cpy(t + k, value, 24);
        }
        ann_say(t, 0, ANN_NOW);
    }
}

void app_say(const char *a, const char *b) { show(a, b, -1); }

static void show_channel(void)
{
    char t[8] = "CH ";
    int_text((int32_t)set.chan + 1, t + 3, 0, 1);
    show(t, PRESETS[set.chan % NCH].name, -1);
}

static void show_knob(uint32_t k)
{
    char t[8];
    int_text(cur()->knob[k], t, 0, 0);
    show(KNOB_NAME[k], t, cur()->knob[k]);
}

static void show_tune(void)
{
    char t[8];
    int_text(cur()->tune, t, 1, 0);
    show(cur()->tune ? "TUNING" : "ON STATION", t, -2);
}

static void dirty(void)
{
    set_dirty = 1;
    engine_params();
}

static void channel_set(int32_t ch, int say)
{
    set.chan = (uint8_t)(((ch % NCH) + NCH) % NCH);
    eng_ctl.burst_seq++;                 /* a burst of static at each change */
    set_dirty = 1;
    engine_params();
    fb_follow();
    if (say)
        show_channel();
}

static void factory_channel(uint32_t ch)
{
    set.ch[ch % NCH] = PRESETS[ch % NCH].ch;
}

static void settings_defaults(void)
{
    uint32_t i;
    set.magic = SET_MAGIC;
    set.chan = 0;
    set.octave = 0;
    set.lfo = set.arp = set.seq = set.home = 0;
    for (i = 0; i < NCH; i++)
        factory_channel(i);
}

static void settings_load(void)
{
    uint32_t i, ok;
    ok = plat_store_load(OBJ_SETTINGS, &set, sizeof set) == (int)sizeof set && set.magic == SET_MAGIC &&
         set.chan < NCH && set.octave >= -2 && set.octave <= 2;
    for (i = 0; ok && i < NCH; i++) {
        uint32_t k;
        ok = set.ch[i].emitter < NEM && set.ch[i].tune >= -100 && set.ch[i].tune <= 100 && set.ch[i].station >= 200u &&
             set.ch[i].station <= 40000u;
        for (k = 0; ok && k < NKNOB; k++)
            ok = set.ch[i].knob[k] <= 100u;
    }
    if (!ok)
        settings_defaults();
    set.lfo = set.lfo ? 1 : 0;
    set.arp = set.arp ? 1 : 0;
    set.seq = set.seq ? 1 : 0;
    set.home = set.home ? 1 : 0;
}

void app_init(void)
{
    uint32_t i;
    for (i = 0; i < ENG_NVOICE; i++)
        vo.note[i] = -1;
    settings_load();
    engine_params();
    eng_ctl.fb_hz = eng_ctl.station_hz;
    eng_ctl.power = 0;                   /* off: app_ui_init switches it on, with the title */
    eng_init();
}

/* ------------------------------------------------------------------ input --- */
static void note_send(int32_t note, uint32_t vel)   /* MIDI out on channel 1: note on, or off with vel 0 */
{
    if (vel)
        plat_midi_send(0x09u | 0x90u << 8 | (uint32_t)note << 16 | vel << 24, TO_USB);
    else
        plat_midi_send(0x08u | 0x80u << 8 | (uint32_t)note << 16, TO_USB);
}

static void midi_poll(void)
{
    uint32_t pkt;
    int port;
    while (plat_midi_in(&pkt, &port)) {
        uint32_t st = (pkt >> 8) & 0xFFu, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu;
        if ((st & 0xF0u) == 0x90u && d2)
            voice_on((int32_t)d1, d2);
        else if ((st & 0xF0u) == 0x80u || (st & 0xF0u) == 0x90u)
            voice_off((int32_t)d1);
        else if ((st & 0xF0u) == 0xC0u && d1 < NCH)   /* a program change picks the channel */
            channel_set((int32_t)d1, 1);
        else if ((st & 0xF0u) == 0xB0u && (d1 == 123u || d1 == 120u))   /* all notes / sound off */
            voices_off();
    }
}

static int32_t knob_step(int32_t e)      /* faster turns go further */
{
    int32_t a = e < 0 ? -e : e;
    return e * (a > 2 ? 4 : 2);
}

static void knob_turn(uint32_t k, int32_t e)
{
    chan_t *c = cur();
    c->knob[k] = (uint8_t)clamp((int32_t)c->knob[k] + knob_step(e), 0, 100);
    dirty();
    show_knob(k);
}

static void key_input(uint32_t keys)
{
    uint32_t k;
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if ((keys & bit) && !(ui.keys & bit)) {
            int32_t note = 53 + (int32_t)k + 12 * set.octave;
            uint32_t v = touch_vel(k);
            if (set.arp) {               /* latched: a key held on, pressed again let go */
                if (ui.latched[k]) {
                    ui.latched[k] = 0;
                    voice_off(ui.key_note[k]);
                    note_send(ui.key_note[k], 0);
                    continue;
                }
                ui.latched[k] = 1;
            }
            ui.key_note[k] = (int16_t)note;
            voice_on(note, v ? v : 100u);
            note_send(note, v ? v : 100u);
        } else if (!(keys & bit) && (ui.keys & bit) && !set.arp) {
            voice_off(ui.key_note[k]);
            note_send(ui.key_note[k], 0);
        }
    }
}

static void unlatch(void)
{
    uint32_t k;
    for (k = 0; k < NKEYS; k++)
        if (ui.latched[k]) {
            ui.latched[k] = 0;
            if (!(ui.keys >> k & 1u)) {
                voice_off(ui.key_note[k]);
                note_send(ui.key_note[k], 0);
            }
        }
}

static void save_all(void)
{
    if (plat_store_save(OBJ_SETTINGS, &set, sizeof set) == 0) {
        set_dirty = 0;
        show("SAVED", "", -1);
    } else
        show("SAVE", "FAILED", -1);
}

static void toggle(uint8_t *v, const char *name)
{
    *v = (uint8_t)!*v;
    set_dirty = 1;
    engine_params();
    show(name, *v ? "ON" : "OFF", -1);
}

static void input(void)
{
    uint32_t keys, btn = plat_buttons(), k, now = plat_ms(), pressed;
    int32_t e;
    touch_poll();
    keys = touch_keys();
    midi_poll();
    key_input(keys);
    pressed = btn & ~ui.btn;
    for (k = 0; k < NB; k++) {
        if (!(pressed >> k & 1u))
            continue;
        switch (k) {
        case B_SEL:
            ui.alt = (uint8_t)!ui.alt;
            show(ui.alt ? "COLOUR CRACKLE" : "SNOW FIELD", ui.alt ? "DRIFT GLITCH" : "FEEDBACK WASH", -1);
            break;
        case B_LFO:
            toggle(&set.lfo, "DRIFT LFO");
            break;
        case B_ARP:
            toggle(&set.arp, "LATCH");
            if (!set.arp)
                unlatch();
            break;
        case B_SEQ:
            toggle(&set.seq, "SCAN");
            ui.scan_next = now + 4000u;
            break;
        case B_HOME:
            ui.home_t = now | 1u;        /* acts on release (a hold shows the load) */
            break;
        case B_REC:
            eng_ctl.degauss_seq++;
            ui.deg_t = now | 1u;
            show("DEGAUSS", "", -1);
            break;
        case B_PLAY:                     /* off: the title collapses to a dot; on: the title, then the channel */
            ui.power = (uint8_t)!ui.power;
            eng_ctl.power = ui.power;
            ui.title_until = ui.power ? now + 2600u : 0u;
            ui.text_t = 0;
            break;
        case B_OCTDN:
        case B_OCTUP: {
            int32_t o = clamp(set.octave + (k == B_OCTUP ? 1 : -1), -2, 2);
            char t[4];
            if (o != set.octave) {
                set.octave = (int8_t)o;
                set_dirty = 1;
                int_text(o, t, 1, 0);
                show("OCTAVE", t, -1);
            }
            break;
        }
        case B_SAVE:
            ui.save_t = now | 1u;        /* acts on release (a hold restores the channel's factory settings) */
            break;
        default:
            break;
        }
    }
    if (ui.home_t) {                     /* HOME: a tap hides the text; held 0.8 s, the load for 6 s */
        if (btn >> B_HOME & 1u) {
            if (now - ui.home_t >= 800u) {
                ui.home_t = 0;
                ui.diag_until = now + 6000u;
                ui.diag_shown = 0;
            }
        } else {
            ui.home_t = 0;
            set.home = (uint8_t)!set.home;
            set_dirty = 1;
            if (!set.home)
                show("TEXT", "ON", -1);
        }
    }
    if (ui.save_t) {
        if (btn >> B_SAVE & 1u) {
            if (now - ui.save_t >= 1000u) {
                ui.save_t = 0;
                factory_channel(set.chan);
                channel_set(set.chan, 0);
                show("FACTORY", PRESETS[set.chan].name, -1);
            }
        } else {
            ui.save_t = 0;
            save_all();
        }
    }
    /* the holds */
    eng_ctl.hold_stutter = btn >> B_FX & 1u;
    eng_ctl.hold_crush = btn >> B_EDIT & 1u;
    eng_ctl.hold_slip = btn >> B_ENV & 1u;
    eng_ctl.hold_invert = btn >> B_GLO & 1u;
    /* the encoders */
    if ((e = plat_enc(EN_PRESET)) != 0)
        channel_set((int32_t)set.chan + e, 1);
    if ((e = plat_enc(EN_SELECT)) != 0) {
        cur()->tune = (int8_t)clamp(cur()->tune + e, -100, 100);
        dirty();
        show_tune();
    }
    if ((e = plat_enc(EN_ALGO)) != 0) {
        cur()->emitter = (uint8_t)(((int32_t)cur()->emitter + e % NEM + NEM) % NEM);
        dirty();
        show("EMITTER", EMIT_NAME[cur()->emitter], -1);
    }
    for (k = 0; k < 4u; k++)
        if ((e = plat_enc((int)(EN_K1 + k))) != 0)
            knob_turn(k + (ui.alt ? 4u : 0u), e);
    /* SEQ: the set surfs the channels by itself */
    if (set.seq && ui.power && (int32_t)(now - ui.scan_next) >= 0) {
        ui.scan_next = now + 3500u + (xs32(&ui.rng) % 5000u);
        channel_set((int32_t)set.chan + 1, 1);
    }
    ui.keys = keys;
    ui.btn = btn;
}

void app_input_only(void) { input(); }

/* the lights: what is held or on lit; the unlit keys flicker faintly with the static */
static void lights(void)
{
    uint32_t lit = 0, keys = 0, k, flick = 0, dens;
    lit |= ui.alt ? 1u << B_SEL : 0u;
    lit |= ui.btn & ((1u << B_FX) | (1u << B_EDIT) | (1u << B_ENV) | (1u << B_GLO));
    lit |= set.lfo ? 1u << B_LFO : 0u;
    lit |= set.arp ? 1u << B_ARP : 0u;
    lit |= set.seq ? 1u << B_SEQ : 0u;
    lit |= set.home ? 1u << B_HOME : 0u;
    lit |= set_dirty ? 1u << B_SAVE : 0u;
    lit |= set.octave < 0 ? 1u << B_OCTDN : 0u;
    lit |= set.octave > 0 ? 1u << B_OCTUP : 0u;
    lit |= ui.deg_t && plat_ms() - ui.deg_t < 600u ? 1u << B_REC : 0u;
    lit |= ui.power ? LED_PLAY_GREEN : 0u;
    for (k = 0; k < NKEYS; k++)
        if ((ui.keys >> k & 1u) || ui.latched[k])
            keys |= 1u << k;
    dens = (uint32_t)(eng_vis.static_lvl * 255.0f) + 18u;   /* (always a little) */
    for (k = 0; k < NKEYS; k++)
        if ((xs32(&ui.rng) & 255u) < dens)
            flick |= 1u << k;
    if (!ui.power)
        flick = 0;
    plat_lights(lit, keys, ~lit & ((1u << NB) - 1u), flick & ~keys, 1);
}

/* ---------------------------------------------------------------- screen --- */
/* The picture shares the sound's state (eng_vis): its level tears the lines, the held keys add interference, a
 * glitch breaks the picture as it breaks the sound. Drawn in ten strips of 24 rows into the two halves of the
 * canvas: one strip is drawn while the last goes out, and the controls are read between them. */
#define STRIP 24u
static uint32_t frame_t;

static void draw(void)
{
    vid_in_t in;
    uint32_t i, now = plat_ms(), age = now - ui.text_t;
    const chan_t *c = cur();
    in.ms = now;
    in.pic = PRESETS[set.chan % NCH].pic;
    in.pic_seed = set.chan;
    in.clarity = eng_vis.clarity;
    in.snow = (float)c->knob[K_SNOW] * 0.01f;
    in.static_lvl = eng_vis.static_lvl;
    in.feedback = (float)c->knob[K_FEEDBACK] * 0.01f;
    in.fb_energy = eng_vis.fb_energy;
    in.level = fm_minf(1.0f, eng_vis.level * 2.5f);
    in.scope = eng_vis.scope;
    in.scope_s = eng_vis.scope_s;
    in.scope_n = ENG_SCOPE;
    in.hist = eng_vis.hist;
    in.hist_n = ENG_HIST;
    in.hist_w = eng_vis.hist_w;
    in.glitch = eng_vis.glitch;
    in.glitch_seq = eng_vis.glitch_seq;
    in.glitch_amt = eng_vis.glitch_amt;
    in.invert = eng_ctl.hold_invert ? 1.0f : 0.0f;
    in.slip = eng_ctl.hold_slip ? 1.0f : eng_vis.glitch == GL_SLIP ? 0.35f : 0.0f;
    in.power = eng_vis.power;
    in.degauss = eng_vis.degauss;
    in.burst = eng_vis.burst;
    in.wash = eng_vis.wash_energy;
    in.het = eng_vis.het;
    in.bits = eng_vis.bits;
    for (i = 0; i < VID_NBARS; i++) {
        in.bar_lvl[i] = eng_vis.vlev[i];
        in.bar_hz[i] = eng_ctl.v[i].hz;
    }
    in.title = ui.title;
    in.value = ui.value;
    in.bar = ui.bar;
    in.tune = c->tune;
    in.title_card = !ui.power || ui.title_until ? 1.0f : 0.0f;
    in.text_alpha = set.home || !ui.text_t || !ui.power || ui.title_until ? 0.0f
                    : age < 1600u ? 1.0f : age < 2200u ? (float)(2200u - age) * (1.0f / 600.0f) : 0.0f;
    if (ui.text_t && age >= 2200u)
        ui.text_t = 0;
    vid_frame(&in);
    for (i = 0; i < 240u / STRIP; i++) {
        uint16_t *buf = cv_px + (i & 1u) * 240u * STRIP;   /* (the other half may still be going out) */
        vid_rows(buf, i * STRIP, STRIP);
        lcd_blit(0, i * STRIP, 240, STRIP, buf);
        input();
    }
}

void app_splash(void) { lcd_fill(0, 0, 240, 240, C_BLACK); }

void app_ui_init(void)
{
    touch_on(1);
    vid_init();
    lcd_fill(0, 0, 240, 240, C_BLACK);
    ui.rng = 0x1234567u;
    ui.power = 1;                        /* the tube warms: a thump, the picture opens on the title */
    eng_ctl.power = 1;
    ui.title_until = plat_ms() + 3000u;
}

void app_frame(void)
{
    uint32_t now = plat_ms();
    input();
    if (ui.title_until && (int32_t)(now - ui.title_until) >= 0) {   /* the title gives way: static, then the channel */
        ui.title_until = 0;
        eng_ctl.burst_seq++;
        show_channel();
    }
    ann_tick(now);
    lights();
    if (ui.diag_until && (int32_t)(ui.diag_until - now) > 0 && now - ui.diag_shown >= 500u) {
        char a[24] = "CPU ", b[24] = "FPS ", t[12];   /* the render's load now and at its peak, dropouts, pictures */
        ui.diag_shown = now;
        int_text((int32_t)plat_cpu_pct(), t, 0, 0);
        text_cpy(a + 4, t, 8);
        text_cpy(a + 4 + text_len(t), "% XR ", 6);
        int_text((int32_t)plat_xruns(), t, 0, 0);
        text_cpy(a + text_len(a), t, 8);
        int_text((int32_t)ui.fps, t, 0, 0);
        text_cpy(b + 4, t, 8);
        show(a, b, (int32_t)clamp((int32_t)plat_cpu_pct(), 0, 100));
        set.home = 0;
    } else if (ui.diag_until && (int32_t)(ui.diag_until - now) <= 0)
        ui.diag_until = 0;
    if (now - frame_t >= 30u) {          /* about 30 pictures a second (the frames come 16 ms apart); input every pass between */
        frame_t = now;
        draw();
        ui.frame++;
        ui.fps_n++;
        if (now - ui.fps_t >= 1000u) {
            ui.fps = ui.fps_n * 1000u / (now - ui.fps_t);
            ui.fps_t = now;
            ui.fps_n = 0;
        }
    }
}

#ifdef PLAT_HOST
int app_expect(const char *what, int *got)
{
    if (!strcmp(what, "chan"))
        *got = set.chan + 1;
    else if (!strcmp(what, "emitter"))
        *got = cur()->emitter;
    else if (!strcmp(what, "tune"))
        *got = cur()->tune;
    else if (!strcmp(what, "octave"))
        *got = set.octave;
    else if (!strcmp(what, "dirty"))
        *got = set_dirty;
    else if (!strcmp(what, "power"))
        *got = ui.power;
    else if (!strcmp(what, "alt"))
        *got = ui.alt;
    else if (!strcmp(what, "lfo"))
        *got = set.lfo;
    else if (!strcmp(what, "arp"))
        *got = set.arp;
    else if (!strcmp(what, "seq"))
        *got = set.seq;
    else if (!strcmp(what, "home"))
        *got = set.home;
    else if (!strcmp(what, "glitch"))
        *got = (int)eng_vis.glitch;
    else if (!strcmp(what, "voices")) {
        uint32_t i;
        *got = 0;
        for (i = 0; i < ENG_NVOICE; i++)
            *got += eng_ctl.v[i].gate ? 1 : 0;
    } else if (!strncmp(what, "knob", 4))   /* knobN: K_* */
        *got = cur()->knob[atoi(what + 4) % NKNOB];
    else if (!strcmp(what, "level"))     /* the output's RMS, per mille */
        *got = (int)(eng_vis.level * 1000.0f);
    else if (!strcmp(what, "title"))
        *got = ui.title_until != 0;
    else if (!strcmp(what, "clarity"))
        *got = (int)(eng_vis.clarity * 100.0f);
    else
        return 0;
    return 1;
}
#endif

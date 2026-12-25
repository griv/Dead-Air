# DEAD AIR

*by griv*

An old television picking up things it shouldn't. Every channel has one **emitter**, a kind of electromagnetic
noise, always on in the background as the **field**. The keys play up to five more of it, with velocity. Around it are
static, crackle, feedback, glitches and a long, dark wash. Left alone it drifts and chatters; touched, it gets stranger.

The screen is live static, and the sound and the picture share their state. Loud sound tears the lines sideways,
held keys add interference bars, and a glitch breaks the picture at the moment it breaks the sound. When a channel is
tuned in, a ghost picture shows through the snow.

## Controls

| Control | What it does |
| --- | --- |
| **PRESET** | The channel, 1–12, with a burst of static at each change |
| **SELECT** | Fine tuning. On the station the signal is clear. Off it, static rises, the signal fades and muffles, and a heterodyne whistle comes in |
| **ALGO** | The channel's emitter: MAINS, WHINE, PACKET, WIRE, AIR, CARRIER |
| **K1–K4** | SNOW, FIELD, FEEDBACK, WASH |
| **SEL** | Switches K1–K4 to COLOUR, CRACKLE, DRIFT, GLITCH (lit while switched) |
| **FX** (hold) | Stutter |
| **EDIT** (hold) | Bit crush |
| **ENV** (hold) | Tape slip to half speed. The picture loses vertical hold |
| **GLO** (hold) | Invert: ring modulation, and a negative picture |
| **LFO** | Drift: the tuning sways on and off the station by itself (how far: DRIFT) |
| **ARP** | Latch: a key stays on until you press it again |
| **SEQ** | Scan: the set channel-surfs by itself every few seconds |
| **HOME** | Hide the text. Hold it about a second to show the load (CPU %, audio dropouts, pictures a second) |
| **REC** | Degauss: a thump and a wobble |
| **PLAY** | Power off and on. Off, the picture collapses to a dot; on, the DEAD AIR title card (as at power-on) warms up, glitching now and then, then the channel |
| **OCT− / OCT+** | Octave, −2 to +2 |
| **SAVE** | Store everything: every channel, the toggles, the octave. Hold it a second to restore the channel's factory settings |
| **MASTER** | Volume, on a cube law: a quarter is −36 dB, half −18 dB |

The knobs are endless and run 0–100; turn faster to move further. The text shows the channel, or one parameter and
its bar, and fades after about two seconds.

**MIDI:** notes in on any channel play like the keys. A program change 0–11 picks the channel. All Notes Off or All
Sound Off releases everything. The keys go out as notes on channel 1. Bluetooth and WiFi are off. USB audio is on,
so you can record the FM-1 over the cable.

## Channels

| | Channel | Emitter | Picture |
| --- | --- | --- | --- |
| 1 | SNOW | AIR | static only |
| 2 | MAINS | MAINS | oscilloscope |
| 3 | TESTCARD | CARRIER | test card |
| 4 | ROUTER | PACKET | data blocks |
| 5 | HOWL | CARRIER, feedback near full | horizon: a bright edge and its fading echoes; keys add edges, FEEDBACK lengthens the trail |
| 6 | AURORA | AIR, a long wash | bars |
| 7 | FRIDGE | WHINE | crosshatch: a convergence grid that bows with the sound |
| 8 | SUBSTATION | WIRE, heavy crackle | ridges: the last sixteen waveforms stacked back to front |
| 9 | LIFT | WHINE | dune: shimmering tilted lines; the sound bends them, keys tighten them |
| 10 | LAST TRAIN | WIRE | coast: dashes in crossing streaks under a light sky; the sound thickens them |
| 11 | PHONE | PACKET, at GSM's 217 Hz | night: dashes born from the packets, falling and fading |
| 12 | CLOSEDOWN | CARRIER | the station clock, sweeping on towards midnight |

**Emitters:**

- **MAINS:** hum at half the pitch, with a full-wave rectifier's buzz and the diodes' conduction spikes ringing a resonance.
- **WHINE:** a switch-mode supply's high tone, chopped at the pitch, with spikes at the switching edges.
- **PACKET:** bursts of carrier in a 16-bit pattern that loses bits packet by packet, until a new one comes.
- **WIRE:** dark noise in a comb tuned to the pitch.
- **AIR:** noise through three narrow resonances that are not quite harmonic.
- **CARRIER:** a self-modulating whistle beating against its twin.

## The screen

Black, white and grey only. Full-screen static with scanlines and a slow rolling hum bar. A 120 × 120 brightness
buffer is fed back slightly zoomed and rotated, more with FEEDBACK. Channels 5, 9, 10 and 11 use line feedback instead, after griv's own analogue video feedback clips: the picture
slips down a line each pass and fades, at the screen's full 240 rows, clean and nearly snow-free. The screen never flashes fully more than three
times a second: whole-picture brightness changes are slewed, the negative fades in and out, and dropouts black out
bands, never the whole screen.

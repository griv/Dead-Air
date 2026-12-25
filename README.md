# DEAD AIR

A custom firmware for the M-VAVE FM-1: a noise machine that sounds like an old television picking up things it
shouldn't. Built on [fm1-base](https://github.com/charlesvestal/fm1-base) (MPL-2.0, the `base/` submodule). How to
play it: [app/docs/MANUAL.md](app/docs/MANUAL.md).

    git clone --recursive ...                    # or: git submodule update --init --recursive
    base/tools/setup_toolchain.sh                # the pinned JieLi toolchain and SDK files (once)
    base/.venv/bin/python base/tools/build.py app          # app/build/deadair.fwsc (Docker or Colima on macOS)
    python3 base/tools/build.py app --host       # the host simulator: app/build/host/deadair_host
    python3 base/tools/build.py app --web        # the browser emulator: app/build/emu (Emscripten)

The checks (host simulator):

    app/build/host/deadair_host app/tests/basic.txt app/build/host   # the controls, saving, MIDI
    app/tools/render.sh && app/tools/analyse.py                      # a WAV per channel: clipping, DC, silence, runaway
    app/tools/shots.sh                                               # the screenshots, app/build/shots/sheet.png
    app/build/host/deadair_host app/tests/flash.txt app/build/flash && app/tools/flashcheck.py app/build/flash

| Path | What |
| --- | --- |
| `app/app.c` | The controls, the channels, saving, MIDI, the screen's strips |
| `app/dsp/engine.c` | The sound: emitters, tuning, feedback, glitch, wash, limiter (the audio interrupt) |
| `app/video/video.c` | The picture: feedback buffer, ghost pictures, static, effects, the VCR text |
| `app/tests/` | Host simulator scripts |
| `app/tools/` | Rendering and analysis scripts |

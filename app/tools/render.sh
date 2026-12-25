#!/bin/sh
# Build the host simulator and render the WAV tests into app/build/wav: tools/render.sh [SCRIPT ...]
set -e
cd "$(dirname "$0")/.."
python3 ../base/tools/build.py . --host >/dev/null
mkdir -p build/wav
for t in ${@:-tests/channels.txt tests/emitters.txt tests/stress.txt tests/holds.txt tests/feedback.txt}; do
    build/host/deadair_host "$t" build/wav | grep -E "FAIL|fail|host:" || true
done

#!/bin/sh
# Build the host simulator and take the screenshots (tests/screens.txt) into app/build/shots, plus a contact sheet
set -e
cd "$(dirname "$0")/.."
python3 ../base/tools/build.py . --host >/dev/null 2>&1
mkdir -p build/shots
build/host/deadair_host tests/screens.txt build/shots | grep -E "FAIL|host:" || true
python3 - <<'PY'
from PIL import Image, ImageDraw
from pathlib import Path
d = Path("build/shots"); names = sorted(p for p in d.glob("*.png") if not p.name.startswith("sheet"))
cols = 6; w = 240 + 8; h = 240 + 22
rows = (len(names) + cols - 1) // cols
sheet = Image.new("RGB", (cols * w, rows * h), (40, 40, 48)); dr = ImageDraw.Draw(sheet)
for i, p in enumerate(names):
    x, y = (i % cols) * w, (i // cols) * h
    sheet.paste(Image.open(p).convert("RGB").resize((240, 240)), (x + 4, y + 18)); dr.text((x + 6, y + 3), p.stem, fill=(220, 220, 220))
sheet.save(d / "sheet.png")
PY

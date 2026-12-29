"""Build a cropped contact sheet from Docs/Screenshots/*.png for quick visual review.

Usage: python Scripts/character/qa_sheet.py out.png cols x0 y0 x1 y1 img1 [img2 ...]
(imgN are file names in Docs/Screenshots, with or without .png)
"""
import sys
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent.parent
SHOTS = ROOT / "Docs" / "Screenshots"

out, cols, x0, y0, x1, y1 = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), int(sys.argv[6])
names = [n if n.endswith(".png") else n + ".png" for n in sys.argv[7:]]
cw = 620
ch = max(1, int(round(cw * (y1 - y0) / max(1, (x1 - x0)))))
rows = (len(names) + cols - 1) // cols
sheet = Image.new("RGB", (cw * cols, ch * rows), (20, 20, 20))
for i, n in enumerate(names):
    im = Image.open(SHOTS / n).convert("RGB").crop((x0, y0, x1, y1)).resize((cw, ch))
    sheet.paste(im, ((i % cols) * cw, (i // cols) * ch))
sheet.save(out)
print("saved", out, sheet.size)

# Genera common/font.h a partir de DejaVu Sans Mono (licencia libre).
# Tres tamaños: FSML 10x20, FBIG 16x32 (Latin-1 32..255) y FHUGE 48x96 (solo 32..63: digitos y ':').
from PIL import Image, ImageDraw, ImageFont
import sys
REG = '/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf'
BOLD = '/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf'
def gen(path, size, w, h, name, lo, hi):
    f = ImageFont.truetype(path, size); asc, desc = f.getmetrics()
    s = f"#define {name}_W {w}\n#define {name}_H {h}\n#define {name}_LO {lo}\n#define {name}_HI {hi}\nstatic const unsigned char {name}[{hi-lo+1}][{w*h}]={{\n"
    for c in range(lo, hi + 1):
        im = Image.new('L', (w, h), 0); d = ImageDraw.Draw(im)
        ch = chr(c) if not (127 <= c < 160) else ' '
        d.text((0, (h - (asc + desc)) // 2), ch, font=f, fill=255)
        s += "{" + ",".join(map(str, im.tobytes())) + "},\n"
    return s + "};\n"
out = gen(REG, 16, 10, 20, 'FSML', 32, 255) + gen(BOLD, 26, 16, 32, 'FBIG', 32, 255) + gen(BOLD, 80, 48, 96, 'FHUGE', 32, 63)
open(sys.argv[1], 'w').write(out)

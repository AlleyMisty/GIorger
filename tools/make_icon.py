from PIL import Image, ImageDraw, ImageFilter
import math, os
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.makedirs(os.path.join(root, "build"), exist_ok=True)
S = 1024
# Work at 2x for silky anti-aliasing
W = S * 2
img = Image.new("RGBA", (W, W), (0, 0, 0, 0))

# Rounded-square background with subtle vertical/diagonal gradient
mask = Image.new("L", (W, W), 0)
ImageDraw.Draw(mask).rounded_rectangle((48, 48, W - 48, W - 48), radius=440, fill=255)
bg = Image.new("RGBA", (W, W), (0, 0, 0, 0))
pix = bg.load()
for y in range(W):
    for x in range(0, W, 8):
        t = (x + y) / (2.0 * W)
        r = int(18 + 14 * t)
        g = int(30 + 17 * t)
        b = int(46 + 22 * t)
        for k in range(8):
            if x + k < W:
                pix[x + k, y] = (r, g, b, 255)
img = Image.composite(bg, img, mask)

d = ImageDraw.Draw(img)
# Inner bevel border
d.rounded_rectangle((64, 64, W - 64, W - 64), radius=428, outline=(118, 158, 194, 150), width=10)
# Central display frame
frame = (300, 360, W - 300, W - 610)
d.rounded_rectangle(frame, radius=150, fill=(15, 26, 41, 235), outline=(210, 232, 255, 255), width=56)

# Gauge inside frame
cx, cy, rad = W // 2, int(W * 0.555), int(W * 0.185)
bbox = (cx - rad, cy - rad, cx + rad, cy + rad)
# inactive arc
d.arc(bbox, 185, 355, fill=(69, 91, 118, 255), width=54)
# active accent arc: sage-blue to teal feel via two overlapping arcs
d.arc(bbox, 195, 320, fill=(137, 203, 250, 255), width=54)
d.arc(bbox, 250, 320, fill=(131, 219, 184, 255), width=54)
# Needle (rounded line via polygon + circles)
ang = math.radians(300)
nx = cx + int(math.cos(ang) * rad * 0.72)
ny = cy + int(math.sin(ang) * rad * 0.72)
d.line((cx, cy, nx, ny), fill=(240, 247, 255, 255), width=46)
for px, py in ((cx, cy), (nx, ny)):
    d.ellipse((px - 23, py - 23, px + 23, py + 23), fill=(240, 247, 255, 255))
# Pivot
d.ellipse((cx - 48, cy - 48, cx + 48, cy + 48), fill=(131, 219, 184, 255))
d.ellipse((cx - 17, cy - 17, cx + 17, cy + 17), fill=(18, 32, 47, 255))


img = img.resize((S, S), Image.LANCZOS)
img.save(os.path.join(root, "assets", "giorger.png"))
img.save(os.path.join(root, "assets", "giorger.ico"), sizes=[(16,16),(20,20),(24,24),(32,32),(40,40),(48,48),(64,64),(128,128),(256,256)])
# also preview on transparent/light backgrounds
prev = Image.new("RGBA", (S + 160, S + 160), (236, 239, 243, 255))
prev.alpha_composite(img, (80, 80))
prev.convert("RGB").save(os.path.join(root, "build", "giorger_icon_preview.png"))
print("icon generated")

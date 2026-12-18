"""Draws the Stream Deck plugin's icons into streamdeck/files/imgs. Run it again after changing a shape."""
import math
import sys
from pathlib import Path

from PIL import Image, ImageDraw

OUT = Path(__file__).resolve().parent.parent / "streamdeck" / "files" / "imgs"
ORANGE = (255, 122, 26, 255)
WHITE = (255, 255, 255, 255)
GRAY = (152, 152, 157, 255)
BLACK = (0, 0, 0, 255)
SS = 8  # drawn larger, then scaled down for smooth edges


def canvas(size, background=(0, 0, 0, 0)):
    image = Image.new("RGBA", (size * SS, size * SS), background)
    return image, ImageDraw.Draw(image)


def save(image, size, name):
    image.resize((size, size), Image.LANCZOS).save(OUT / f"{name}.png")


def flame(draw, cx, cy, h, color):
    """A drop with a point on top: Puffy's mark."""
    r = h * 0.36
    bottom = cy + h / 2 - r
    top = cy - h / 2
    draw.ellipse([cx - r, bottom - r, cx + r, bottom + r], fill=color)
    # Tangent lines from the tip to the circle.
    d = bottom - top
    angle = math.asin(min(1, r / d))
    tx = r * math.cos(angle)
    ty = bottom - r * math.sin(angle)
    draw.polygon([(cx, top), (cx - tx, ty), (cx + tx, ty)], fill=color)


def mark(size, name, background, color):
    s = size * SS
    image, draw = canvas(size)
    if background:
        draw.rounded_rectangle([0, 0, s - 1, s - 1], radius=s * 0.22, fill=background)
    flame(draw, s / 2, s / 2, s * 0.62, color)
    save(image, size, name)


def session(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    flame(draw, s / 2, s / 2, s * 0.86, color)
    save(image, size, name)


def profiles(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    r = s * 0.17
    for x in (0.3, 0.7):
        for y in (0.3, 0.7):
            draw.ellipse([s * x - r, s * y - r, s * x + r, s * y + r], fill=color)
    save(image, size, name)


def heat(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    w = s * 0.08
    # Thermometer
    draw.rounded_rectangle([s * 0.26, s * 0.08, s * 0.44, s * 0.7], radius=s * 0.09, outline=color, width=int(w))
    draw.ellipse([s * 0.17, s * 0.6, s * 0.53, s * 0.96], fill=color)
    # Plus
    draw.rectangle([s * 0.6, s * 0.36, s * 0.96, s * 0.36 + w * 1.3], fill=color)
    draw.rectangle([s * 0.78 - w * 0.65, s * 0.18, s * 0.78 + w * 0.65, s * 0.54 + w * 0.65], fill=color)
    save(image, size, name)


def clock(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    w = int(s * 0.09)
    draw.ellipse([s * 0.08, s * 0.08, s * 0.92, s * 0.92], outline=color, width=w)
    draw.line([(s / 2, s / 2), (s / 2, s * 0.24)], fill=color, width=w)
    draw.line([(s / 2, s / 2), (s * 0.7, s * 0.62)], fill=color, width=w)
    save(image, size, name)


def gauge(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    w = int(s * 0.1)
    draw.arc([s * 0.08, s * 0.14, s * 0.92, s * 0.98], 150, 390, fill=color, width=w)
    draw.line([(s / 2, s * 0.56), (s * 0.72, s * 0.34)], fill=color, width=w)
    r = s * 0.08
    draw.ellipse([s / 2 - r, s * 0.56 - r, s / 2 + r, s * 0.56 + r], fill=color)
    save(image, size, name)


def swab(size, name, color):
    """A cotton swab, tilted, with a small sparkle: cleaning."""
    s = size * SS
    image, draw = canvas(size)
    w = s * 0.07
    draw.rounded_rectangle([s / 2 - w / 2, s * 0.15, s / 2 + w / 2, s * 0.92], radius=w / 2, fill=color)
    # A cotton tip at both ends, so it doesn't read as a spoon.
    for top in (0.02, 0.72):
        draw.rounded_rectangle([s / 2 - s * 0.1, s * top, s / 2 + s * 0.1, s * (top + 0.27)], radius=s * 0.1, fill=color)
    image = image.rotate(-35, resample=Image.BICUBIC, center=(s * 0.42, s * 0.55))
    draw = ImageDraw.Draw(image)
    cx, cy, r = s * 0.22, s * 0.22, s * 0.15
    draw.polygon([(cx, cy - r), (cx + r * 0.25, cy - r * 0.25), (cx + r, cy), (cx + r * 0.25, cy + r * 0.25),
                  (cx, cy + r), (cx - r * 0.25, cy + r * 0.25), (cx - r, cy), (cx - r * 0.25, cy - r * 0.25)], fill=color)
    save(image, size, name)


def battery(size, name, color):
    s = size * SS
    image, draw = canvas(size)
    w = int(s * 0.08)
    draw.rounded_rectangle([s * 0.06, s * 0.28, s * 0.84, s * 0.72], radius=s * 0.1, outline=color, width=w)
    draw.rounded_rectangle([s * 0.86, s * 0.4, s * 0.96, s * 0.6], radius=s * 0.03, fill=color)
    draw.rounded_rectangle([s * 0.16, s * 0.38, s * 0.56, s * 0.62], radius=s * 0.04, fill=color)
    save(image, size, name)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    for scale, suffix in ((1, ""), (2, "@2x")):
        mark(256 * scale, f"plugin{suffix}", (20, 20, 22, 255), ORANGE)
        mark(28 * scale, f"category{suffix}", None, WHITE)
        session(20 * scale, f"session{suffix}", WHITE)
        profiles(20 * scale, f"profile{suffix}", WHITE)
        heat(20 * scale, f"heat{suffix}", WHITE)
        clock(20 * scale, f"time{suffix}", WHITE)
        gauge(20 * scale, f"status{suffix}", WHITE)
        swab(20 * scale, f"clean{suffix}", WHITE)
        battery(20 * scale, f"battery{suffix}", WHITE)
        # Key images, shown until the plugin draws.
        for action, draw_fn, color in (
            ("session", session, ORANGE),
            ("profile", profiles, GRAY),
            ("heat", heat, GRAY),
            ("time", clock, GRAY),
            ("status", gauge, GRAY),
            ("clean", swab, GRAY),
            ("battery", battery, GRAY),
        ):
            size = 72 * scale
            image, _ = canvas(size, BLACK)
            glyph_size = size // 2
            draw_fn(glyph_size, "_glyph", color)
            glyph = Image.open(OUT / "_glyph.png")
            image = image.resize((size, size))
            image.alpha_composite(glyph, ((size - glyph_size) // 2, (size - glyph_size) // 2))
            image.save(OUT / f"key-{action}{suffix}.png")
    (OUT / "_glyph.png").unlink()

    # The companion's own icons: the app, and the notification area when idle or heating.
    app = OUT.parent.parent.parent / "app"
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    images = []
    for size in sizes:
        mark(size, "_mark", (20, 20, 22, 255), ORANGE)
        images.append(Image.open(OUT / "_mark.png").copy())
    images[-1].save(app / "puffy.ico", sizes=[(s, s) for s in sizes], append_images=images[:-1])
    for name, color in (("tray", WHITE), ("tray-heating", ORANGE)):
        tray = []
        for size in (16, 20, 24, 32, 40, 48):
            session(size, "_mark", color)
            tray.append(Image.open(OUT / "_mark.png").copy())
        tray[-1].save(app / f"{name}.ico", sizes=[(s, s) for s in (16, 20, 24, 32, 40, 48)], append_images=tray[:-1])
    (OUT / "_mark.png").unlink()
    print("icons written to", OUT)


if __name__ == "__main__":
    sys.exit(main())

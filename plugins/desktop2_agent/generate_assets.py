#!/usr/bin/env python3
"""Generate crisp 1bpp PNG icon assets for plugins/desktop2_agent."""

from pathlib import Path
from PIL import Image, ImageDraw

ASSETS_DIR = Path(__file__).parent / "assets"
ASSETS_DIR.mkdir(parents=True, exist_ok=True)

BLACK = 0
WHITE = 255


def make_canvas(w: int, h: int, bg: int = WHITE):
    img = Image.new("L", (w, h), bg)
    draw = ImageDraw.Draw(img)
    return img, draw


def gen_codex():
    """24x24 solid rounded square with crisp OpenAI-inspired hex knot."""
    img, d = make_canvas(24, 24, WHITE)
    d.rounded_rectangle([1, 1, 22, 22], radius=5, fill=BLACK)
    # Outer hexagon ring (white)
    outer = [(12, 4), (19, 8), (19, 16), (12, 20), (5, 16), (5, 8)]
    d.polygon(outer, outline=WHITE)
    # Thicken outer edges by drawing adjacent ring
    outer2 = [(12, 5), (18, 8), (18, 15), (12, 19), (6, 15), (6, 8)]
    d.polygon(outer2, outline=WHITE)
    # Inner hexagon core
    inner = [(12, 8), (15, 10), (15, 14), (12, 16), (9, 14), (9, 10)]
    d.polygon(inner, outline=WHITE)
    # Three radial spokes for the distinctive knot look
    d.line([(12, 4), (12, 8)], fill=WHITE, width=2)
    d.line([(18, 15), (15, 13)], fill=WHITE, width=2)
    d.line([(6, 15), (9, 13)], fill=WHITE, width=2)
    img.save(ASSETS_DIR / "codex.png")


def gen_agy():
    """24x24 outlined rounded badge with bold Antigravity upward delta + arc."""
    img, d = make_canvas(24, 24, WHITE)
    d.rounded_rectangle([1, 1, 22, 22], radius=5, fill=WHITE, outline=BLACK, width=2)
    # Upward delta chevrons
    d.line([(6, 18), (12, 5)], fill=BLACK, width=2)
    d.line([(12, 5), (18, 18)], fill=BLACK, width=2)
    d.line([(7, 18), (12, 6)], fill=BLACK, width=1)
    d.line([(12, 6), (17, 18)], fill=BLACK, width=1)
    # Crossbar / orbit arc
    d.arc([7, 11, 17, 19], start=200, end=340, fill=BLACK, width=2)
    # Core dot
    d.ellipse([10, 16, 14, 20], fill=BLACK)
    img.save(ASSETS_DIR / "agy.png")


def gen_zcode():
    """24x24 chamfered solid badge with bold geometric Z."""
    img, d = make_canvas(24, 24, WHITE)
    d.polygon([(5, 1), (22, 1), (22, 18), (18, 22), (1, 22), (1, 5)], fill=BLACK)
    # Crisp Z strokes
    d.rectangle([6, 6, 17, 8], fill=WHITE)
    d.rectangle([6, 15, 17, 17], fill=WHITE)
    d.line([(16, 8), (7, 15)], fill=WHITE, width=3)
    img.save(ASSETS_DIR / "zcode.png")


def gen_claude():
    """24x24 outlined rounded badge with Claude's signature 8-ray starburst."""
    img, d = make_canvas(24, 24, WHITE)
    d.rounded_rectangle([1, 1, 22, 22], radius=5, fill=WHITE, outline=BLACK, width=2)
    # Crisp 8-ray starburst (14x14) centered with clean 2px breathing margin inside border
    rays = [
        "......##......",
        "......##......",
        ".##...##...##.",
        "..##..##..##..",
        "...########...",
        "....######....",
        "##############",
        "##############",
        "....######....",
        "...########...",
        "..##..##..##..",
        ".##...##...##.",
        "......##......",
        "......##......",
    ]
    px = img.load()
    ox, oy = 5, 5
    for ry, row in enumerate(rays):
        for rx, ch in enumerate(row):
            if ch == "#":
                px[ox + rx, oy + ry] = BLACK
    img.save(ASSETS_DIR / "claude.png")


def gen_dsh():
    """24x24 solid rounded badge with DeepSeek whale silhouette."""
    img, d = make_canvas(24, 24, WHITE)
    d.rounded_rectangle([1, 1, 22, 22], radius=5, fill=BLACK)
    # Crisp white DeepSeek whale silhouette (16x13) centered inside 24x24 badge
    whale = [
        "....######......",
        "..##########....",
        ".###########..##",
        ".##########..###",
        ".##.#######.###.",
        ".##########.##..",
        ".#############..",
        ".############...",
        "..##########....",
        "...#########....",
        "....#######.....",
        ".....###..##....",
        "......#.........",
    ]
    px = img.load()
    ox, oy = 4, 6
    for ry, row in enumerate(whale):
        for rx, ch in enumerate(row):
            if ch == "#":
                px[ox + rx, oy + ry] = WHITE
    img.save(ASSETS_DIR / "dsh.png")


def gen_generic():
    """24x24 fallback generic agent badge."""
    img, d = make_canvas(24, 24, WHITE)
    d.rounded_rectangle([1, 1, 22, 22], radius=5, fill=WHITE, outline=BLACK, width=2)
    d.ellipse([6, 9, 10, 13], fill=BLACK)
    d.ellipse([14, 9, 18, 13], fill=BLACK)
    d.line([(8, 16), (16, 16)], fill=BLACK, width=2)
    img.save(ASSETS_DIR / "generic.png")


def gen_hub_dots():
    """8x8 hub online (solid) & offline (hollow) indicator dots."""
    img_on, d_on = make_canvas(8, 8, WHITE)
    d_on.ellipse([1, 1, 6, 6], fill=BLACK)
    img_on.save(ASSETS_DIR / "hub_on.png")

    img_off, d_off = make_canvas(8, 8, WHITE)
    d_off.ellipse([1, 1, 6, 6], outline=BLACK, width=1)
    img_off.save(ASSETS_DIR / "hub_off.png")


def gen_err_bar():
    """4x44 dashed urgency vertical bar for error status."""
    img, d = make_canvas(4, 44, WHITE)
    y = 0
    while y < 44:
        d.rectangle([0, y, 3, min(43, y + 4)], fill=BLACK)
        y += 8
    img.save(ASSETS_DIR / "err_bar.png")


def save_pixel_grid(filename: str, rows: list[str]):
    h = len(rows)
    w = len(rows[0])
    img = Image.new("L", (w, h), WHITE)
    px = img.load()
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch == "#":
                px[x, y] = BLACK
    img.save(ASSETS_DIR / filename)


def gen_status_icons():
    """10x10 crisp 1bpp status glyphs matching prototype/desktop2_agent.html."""
    # approval: padlock icon
    save_pixel_grid(
        "st_approval.png",
        [
            "...####...",
            "..##..##..",
            "..#....#..",
            "..#....#..",
            ".########.",
            ".##....##.",
            ".#......#.",
            ".#......#.",
            ".########.",
            "..........",
        ],
    )

    # confirm: question mark icon
    save_pixel_grid(
        "st_confirm.png",
        [
            "..######..",
            ".##....##.",
            ".##....##.",
            "......##..",
            ".....##...",
            "....##....",
            "....##....",
            "..........",
            "....##....",
            "....##....",
        ],
    )

    # error: cross / alert X icon
    save_pixel_grid(
        "st_error.png",
        [
            "..........",
            ".##....##.",
            ".###..###.",
            "..######..",
            "...####...",
            "...####...",
            "..######..",
            ".###..###.",
            ".##....##.",
            "..........",
        ],
    )

    # running: right-pointing play triangle
    save_pixel_grid(
        "st_running.png",
        [
            "..........",
            "..#.......",
            "..###.....",
            "..#####...",
            "..#######.",
            "..#######.",
            "..#####...",
            "..###.....",
            "..#.......",
            "..........",
        ],
    )

    # done: checkmark icon
    save_pixel_grid(
        "st_done.png",
        [
            "..........",
            "..........",
            "........#.",
            ".......##.",
            "......###.",
            ".##..###..",
            ".######...",
            "..####....",
            "...##.....",
            "..........",
        ],
    )


def main():
    gen_codex()
    gen_agy()
    gen_zcode()
    gen_claude()
    gen_dsh()
    gen_generic()
    gen_hub_dots()
    gen_err_bar()
    gen_status_icons()
    print(f"Generated icons in {ASSETS_DIR}")


if __name__ == "__main__":
    main()

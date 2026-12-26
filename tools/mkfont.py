#!/usr/bin/env python3
"""
mkfont.py - Generate the kernel console face from the glyph art below.

The face is drawn here, in the tree, rather than copied from an existing
font: "a new operating system from scratch" excludes borrowed artifacts.

The cell is 8 pixels wide and 16 tall, the proportions of a PC or Linux
text console. A glyph is drawn in the left 7 columns, so column 7 is the
space between letters, and in rows 2 to 14: rows 0, 1 and 15 stay blank,
the space between lines. Within the art (rows 0 to 12 below = cell rows
2 to 14):

    0       ascenders and the top of brackets
    1       capitals and digits start
    4       lowercase starts (the x-height: 7 rows)
    10      the baseline: the last row of every letter without a descender
    11-12   descenders

A byte per row holds a whole line with the leftmost pixel in bit 7. The
table is 0x20..0x7e, then the characters programs draw lines and bars with
(EXTRA: they fill the cell to its edges, so that a line goes on from one cell
to the next), then a box for anything the console cannot draw. The screen
keeps a byte a cell: a character of EXTRA is 0x80 and its place in the list,
which font_cell, generated from the same list, gives for a code point.

Each glyph is a name line (the character, "SP" for the space, "BOX" for
the replacement) followed by rows written as `R pattern` or `R-S pattern`
(the same pattern for art rows R to S); a row not given is blank. A
pattern is 7 cells, '#' for ink.

    tools/mkfont.py --out kernel/core/font8x16.cee
    tools/mkfont.py --preview font.ppm      # look at the face

The output is checked in; regenerate it when the art changes.
"""

import argparse
import sys
import unicodedata

WIDTH = 8
HEIGHT = 16
ART_WIDTH = 7
ART_ROWS = 13
ART_TOP = 2          # art row 0 is cell row 2
FIRST = 0x20
LAST = 0x7E

# The characters past ASCII, in the order of their cells from 0x80: a line's
# arms (up, down, left, right), sixteen rows, or art below under this name.
EXTRA = [
    ("\u2500", "lr"), ("\u2502", "ud"), ("\u250c", "dr"), ("\u2510", "dl"),
    ("\u2514", "ur"), ("\u2518", "ul"), ("\u251c", "udr"), ("\u2524", "udl"),
    ("\u252c", "dlr"), ("\u2534", "ulr"), ("\u253c", "udlr"),
    ("\u2588", [0xFF] * 16), ("\u2580", [0xFF] * 8 + [0] * 8), ("\u2584", [0] * 8 + [0xFF] * 8),
    ("\u258c", [0xF0] * 16), ("\u2590", [0x0F] * 16),
    ("\u2591", [0x88, 0x22] * 8), ("\u2592", [0xAA, 0x55] * 8), ("\u2593", [0x77, 0xDD] * 8),
    # A VT100's scan lines 1, 3, 7 and 9 (the graphics set's o, p, r, s).
    ("\u23ba", [0] + [0xFF] + [0] * 14), ("\u23bb", [0] * 5 + [0xFF] + [0] * 10),
    ("\u23bc", [0] * 11 + [0xFF] + [0] * 4), ("\u23bd", [0] * 14 + [0xFF] + [0]),
    ("\u25c6", None), ("\u00b0", None), ("\u00b1", None), ("\u00b7", None),
    ("\u2264", None), ("\u2265", None), ("\u2260", None), ("\u03c0", None), ("\u00a3", None),
    ("\u2190", None), ("\u2191", None), ("\u2192", None), ("\u2193", None),
]
EXTRA_CELL = 0x80
BOX_CELL = 0x7F

# Characters drawn as another one: typography ASCII has a plain form of, and
# shapes near enough to one of the above.
LIKE = {
    "\u00a0": " ", "\u2010": "-", "\u2011": "-", "\u2012": "-", "\u2013": "-", "\u2014": "-", "\u2015": "-",
    "\u2212": "-", "\u2018": "'", "\u2019": "'", "\u201a": ",", "\u201c": '"', "\u201d": '"', "\u201e": '"',
    "\u2022": "\u00b7", "\u2219": "\u00b7", "\u25cf": "\u00b7", "\u2026": ".", "\u2039": "<", "\u203a": ">",
    "\u25a0": "\u2588", "\u25b2": "^", "\u25b4": "^", "\u25b6": ">", "\u25b8": ">", "\u25ba": ">",
    "\u25bc": "v", "\u25be": "v", "\u25c0": "<", "\u25c2": "<", "\u25c4": "<",
}

ART = r"""
SP
!
1-7 ...#...
9-10 ...#...
"
1-3 .#...#.
#
2-3 ..#.#..
4 #######
5-6 ..#.#..
7 #######
8-9 ..#.#..
$
0 ...#...
1 .#####.
2 #..#..#
3-4 #..#...
5 .#####.
6-7 ...#..#
8 #..#..#
9 .#####.
10 ...#...
%
1 .##...#
2 #..#.#.
3 .##..#.
4 ....#..
5-6 ...#...
7 ..#....
8 .#..##.
9 .#.#..#
10 #...##.
&
1 ..##...
2-3 .#..#..
4 ..##...
5 .##....
6 #..#..#
7 #...##.
8 #....#.
9 #...#.#
10 .###..#
'
1-3 ...#...
(
0 ....#..
1 ...#...
2-9 ..#....
10 ...#...
11 ....#..
)
0 ..#....
1 ...#...
2-9 ....#..
10 ...#...
11 ..#....
*
4 .#.#.#.
5 ..###..
6 #######
7 ..###..
8 .#.#.#.
+
4-5 ...#...
6 #######
7-8 ...#...
,
9-10 ...##..
11 ...#...
12 ..#....
-
6 .#####.
.
9-10 ...##..
/
1 ......#
2-3 .....#.
4 ....#..
5-6 ...#...
7 ..#....
8-9 .#.....
10 #......
0
1 .#####.
2 #.....#
3 #....##
4 #...#.#
5 #..#..#
6 #.#...#
7 ##....#
8-9 #.....#
10 .#####.
1
1 ...#...
2 ..##...
3 .#.#...
4-9 ...#...
10 .#####.
2
1 .#####.
2 #.....#
3-4 ......#
5 .....#.
6 ....#..
7 ...#...
8 ..#....
9 .#.....
10 #######
3
1 .#####.
2 #.....#
3-4 ......#
5 ..####.
6-8 ......#
9 #.....#
10 .#####.
4
1 ....##.
2 ...#.#.
3 ..#..#.
4 .#...#.
5 #....#.
6 #######
7-10 .....#.
5
1 #######
2-4 #......
5 ######.
6-8 ......#
9 #.....#
10 .#####.
6
1 ..####.
2 .#.....
3-4 #......
5 ######.
6-9 #.....#
10 .#####.
7
1 #######
2 ......#
3 .....#.
4 ....#..
5-10 ...#...
8
1 .#####.
2-4 #.....#
5 .#####.
6-9 #.....#
10 .#####.
9
1 .#####.
2-5 #.....#
6 .######
7-8 ......#
9 .....#.
10 .####..
:
4-5 ...##..
9-10 ...##..
;
4-5 ...##..
9-10 ...##..
11 ...#...
12 ..#....
<
2 .....#.
3 ....#..
4 ...#...
5 ..#....
6 .#.....
7 ..#....
8 ...#...
9 ....#..
10 .....#.
=
5 #######
8 #######
>
2 .#.....
3 ..#....
4 ...#...
5 ....#..
6 .....#.
7 ....#..
8 ...#...
9 ..#....
10 .#.....
?
1 .#####.
2 #.....#
3 ......#
4 .....#.
5 ....#..
6-7 ...#...
9-10 ...#...
@
1 .#####.
2 #.....#
3 #..####
4-6 #.#...#
7 #..####
8-9 #......
10 .######
A
1 ..###..
2 .#...#.
3-5 #.....#
6 #######
7-10 #.....#
B
1 ######.
2-4 #.....#
5 ######.
6-9 #.....#
10 ######.
C
1 .#####.
2 #.....#
3-8 #......
9 #.....#
10 .#####.
D
1 #####..
2 #....#.
3-8 #.....#
9 #....#.
10 #####..
E
1 #######
2-4 #......
5 #####..
6-9 #......
10 #######
F
1 #######
2-4 #......
5 #####..
6-10 #......
G
1 .#####.
2 #.....#
3-5 #......
6 #..####
7-9 #.....#
10 .#####.
H
1-4 #.....#
5 #######
6-10 #.....#
I
1 .#####.
2-9 ...#...
10 .#####.
J
1 ...####
2-7 .....#.
8-9 #....#.
10 .####..
K
1 #.....#
2 #....#.
3 #...#..
4 #..#...
5 ###....
6 #..#...
7 #...#..
8 #....#.
9-10 #.....#
L
1-9 #......
10 #######
M
1 #.....#
2 ##...##
3 #.#.#.#
4 #..#..#
5-10 #.....#
N
1 #.....#
2-3 ##....#
4 #.#...#
5-6 #..#..#
7 #...#.#
8-9 #....##
10 #.....#
O
1 .#####.
2-9 #.....#
10 .#####.
P
1 ######.
2-4 #.....#
5 ######.
6-10 #......
Q
1 .#####.
2-7 #.....#
8 #...#.#
9 #....#.
10 .####.#
R
1 ######.
2-4 #.....#
5 ######.
6 #..#...
7 #...#..
8 #....#.
9-10 #.....#
S
1 .#####.
2 #.....#
3-4 #......
5 .#####.
6-8 ......#
9 #.....#
10 .#####.
T
1 #######
2-10 ...#...
U
1-9 #.....#
10 .#####.
V
1-4 #.....#
5-7 .#...#.
8-9 ..#.#..
10 ...#...
W
1-5 #.....#
6-7 #..#..#
8 #.#.#.#
9 ##...##
10 #.....#
X
1 #.....#
2-3 .#...#.
4 ..#.#..
5-6 ...#...
7 ..#.#..
8-9 .#...#.
10 #.....#
Y
1-2 #.....#
3 .#...#.
4 ..#.#..
5-10 ...#...
Z
1 #######
2 ......#
3 .....#.
4 ....#..
5 ...#...
6 ..#....
7 .#.....
8-9 #......
10 #######
[
0 ..####.
1-10 ..#....
11 ..####.
\
1 #......
2-3 .#.....
4 ..#....
5-6 ...#...
7 ....#..
8-9 .....#.
10 ......#
]
0 .####..
1-10 ....#..
11 .####..
^
1 ...#...
2 ..#.#..
3 .#...#.
4 #.....#
_
12 #######
`
1 ..#....
2 ...#...
3 ....#..
a
4 .#####.
5-6 ......#
7 .######
8-9 #.....#
10 .######
b
1-3 #......
4 ######.
5-9 #.....#
10 ######.
c
4 .#####.
5 #.....#
6-8 #......
9 #.....#
10 .#####.
d
1-3 ......#
4 .######
5-9 #.....#
10 .######
e
4 .#####.
5-6 #.....#
7 #######
8-9 #......
10 .#####.
f
1 ...###.
2-3 ..#....
4 ######.
5-10 ..#....
g
4 .######
5-9 #.....#
10 .######
11 ......#
12 .#####.
h
1-3 #......
4 #.####.
5 ##....#
6-10 #.....#
i
1 ...#...
4 ..##...
5-9 ...#...
10 ..###..
j
1 .....#.
4 ....##.
5-10 .....#.
11 #....#.
12 .####..
k
1-3 #......
4 #....#.
5 #...#..
6 #..#...
7 ###....
8 #..#...
9 #...#..
10 #....#.
l
1 ..##...
2-9 ...#...
10 ..###..
m
4 ###.##.
5-10 #..#..#
n
4 #.####.
5 ##....#
6-10 #.....#
o
4 .#####.
5-9 #.....#
10 .#####.
p
4 ######.
5-9 #.....#
10 ######.
11-12 #......
q
4 .######
5-9 #.....#
10 .######
11-12 ......#
r
4 #.####.
5 ##....#
6-10 #......
s
4 .######
5-6 #......
7 .#####.
8-9 ......#
10 ######.
t
1-3 ..#....
4 ######.
5-9 ..#....
10 ...###.
u
4-9 #.....#
10 .######
v
4-5 #.....#
6-7 .#...#.
8-9 ..#.#..
10 ...#...
w
4-5 #.....#
6-8 #..#..#
9 #.#.#.#
10 .#...#.
x
4 #.....#
5 .#...#.
6 ..#.#..
7 ...#...
8 ..#.#..
9 .#...#.
10 #.....#
y
4-9 #.....#
10 .######
11 ......#
12 .#####.
z
4 #######
5 .....#.
6 ....#..
7 ...#...
8 ..#....
9 .#.....
10 #######
{
0 ....##.
1-4 ...#...
5 .##....
6-10 ...#...
11 ....##.
|
0-12 ...#...
}
0 .##....
1-4 ...#...
5 ....##.
6-10 ...#...
11 .##....
~
5 .##....
6 #..#..#
7 ....##.
BOX
1 #######
2-9 #.....#
10 #######
◆
3 ...#...
4 ..###..
5 .#####.
6 #######
7 .#####.
8 ..###..
9 ...#...
°
1 ..##...
2-3 .#..#..
4 ..##...
±
3-4 ...#...
5 .#####.
6-7 ...#...
10 .#####.
·
5-6 ..##...
≤
2 .....#.
3 ...##..
4 .##....
5 #......
6 .##....
7 ...##..
8 .....#.
10 ######.
≥
2 #......
3 .##....
4 ...##..
5 .....#.
6 ...##..
7 .##....
8 #......
10 ######.
≠
3 .....#.
4 ######.
5 ...#...
6 ..#....
7 ######.
8 #......
π
4 #######
5-9 .#...#.
10 .#...##
£
1 ...###.
2-3 ..#...#
4 ..#....
5 #####..
6-8 ..#....
9 .#.....
10 #######
←
4 ..#....
5 .#.....
6 #######
7 .#.....
8 ..#....
↑
2 ...#...
3 ..###..
4 .#.#.#.
5-10 ...#...
→
4 ....#..
5 .....#.
6 #######
7 .....#.
8 ....#..
↓
2-7 ...#...
8 .#.#.#.
9 ..###..
10 ...#...
"""


def parse():
    """Return {name: [ART_ROWS row strings]}."""
    lines = [ln.rstrip() for ln in ART.strip("\n").split("\n")]
    glyphs = {}
    name = None
    for ln in lines:
        if not ln:
            continue
        head, _, pat = ln.partition(" ")
        rows = head.split("-")
        if name is not None and pat and all(r.isdigit() for r in rows) and len(rows) <= 2:
            lo, hi = int(rows[0]), int(rows[-1])
            if not (0 <= lo <= hi < ART_ROWS):
                sys.exit(f"mkfont: glyph {name!r}: rows {head} outside 0..{ART_ROWS - 1}")
            if len(pat) != ART_WIDTH or set(pat) - {".", "#"}:
                sys.exit(f"mkfont: glyph {name!r}: bad pattern {pat!r}")
            for r in range(lo, hi + 1):
                if glyphs[name][r] is not None:
                    sys.exit(f"mkfont: glyph {name!r}: row {r} given twice")
                glyphs[name][r] = pat
            continue
        name = ln
        if name in glyphs:
            sys.exit(f"mkfont: glyph {name!r} defined twice")
        glyphs[name] = [None] * ART_ROWS
    return {n: [r if r is not None else "." * ART_WIDTH for r in rows] for n, rows in glyphs.items()}


def name_of(code):
    return "SP" if code == 0x20 else chr(code)


def rows_to_bytes(art):
    """The 16 cell rows, leftmost pixel in bit 7; blank outside the art."""
    vals = [0] * HEIGHT
    for i, r in enumerate(art):
        b = 0
        for x, cell in enumerate(r):
            if cell == "#":
                b |= 1 << (WIDTH - 1 - x)
        vals[ART_TOP + i] = b
    return vals


def arms_to_bytes(arms):
    """A box-drawing character from the cell's middle to the edges in `arms`: column 3 and row 8."""
    vals = [0] * HEIGHT
    for y in range(HEIGHT):
        if (y <= 8 and "u" in arms) or (y >= 8 and "d" in arms):
            vals[y] |= 0x10
    vals[8] |= (0xF0 if "l" in arms else 0) | (0x1F if "r" in arms else 0)
    return vals


def cell_of(ch):
    """The byte the screen keeps for a character it can draw."""
    if FIRST <= ord(ch) <= LAST:
        return ord(ch)
    return EXTRA_CELL + [c for c, _ in EXTRA].index(ch)


def line_cells():
    """The cells of U+2500 to U+259F: every box-drawing character, whatever its weight, as the light line with the same
    arms, and every block as the nearest of the five there are."""
    by_arms = {frozenset(how): cell_of(ch) for ch, how in EXTRA if isinstance(how, str)}
    cells = []
    for cp in range(0x2500, 0x25A0):
        name = unicodedata.name(chr(cp))
        if cp >= 0x2580:
            if chr(cp) in {c for c, _ in EXTRA}:
                cells.append(cell_of(chr(cp)))
            elif name.startswith("LOWER"):
                cells.append(cell_of("\u2584" if cp < 0x2586 else "\u2588"))
            elif name.startswith("UPPER"):
                cells.append(cell_of("\u2580"))
            elif name.startswith("LEFT"):
                cells.append(cell_of("\u258c" if cp >= 0x258B else "\u2588"))
            elif name.startswith("RIGHT"):
                cells.append(cell_of("\u2590"))
            else:
                cells.append(cell_of("\u2592"))   # quadrants
            continue
        if "DIAGONAL" in name:
            cells.append(ord({0x2571: "/", 0x2572: "\\", 0x2573: "X"}[cp]))
            continue
        arms = set()
        for word, arm in (("HORIZONTAL", "lr"), ("VERTICAL", "ud"), ("UP", "u"), ("DOWN", "d"), ("LEFT", "l"), ("RIGHT", "r")):
            if word in name.split():
                arms |= set(arm)
        if arms <= {"l", "r"}:
            arms = {"l", "r"}   # half a line, or a dashed one
        elif arms <= {"u", "d"}:
            arms = {"u", "d"}
        cells.append(by_arms[frozenset(arms)])
    return cells


def table(glyphs):
    out = []
    for code in range(FIRST, LAST + 1):
        name = name_of(code)
        if name not in glyphs:
            sys.exit(f"mkfont: no glyph for 0x{code:02x} ({name!r})")
        out.append((code, name, rows_to_bytes(glyphs[name])))
    for ch, how in EXTRA:
        rows = rows_to_bytes(glyphs[ch]) if how is None else arms_to_bytes(how) if isinstance(how, str) else how
        if len(rows) != HEIGHT:
            sys.exit(f"mkfont: glyph {ch!r}: {len(rows)} rows")
        out.append((ord(ch), ch, rows))
    out.append((None, "BOX", rows_to_bytes(glyphs["BOX"])))
    extra = set(glyphs) - {name_of(c) for c in range(FIRST, LAST + 1)} - {"BOX"} - {ch for ch, how in EXTRA if how is None}
    if extra:
        sys.exit(f"mkfont: glyphs for no character: {sorted(extra)}")
    return out


def emit_cee(entries, path):
    """The table in CeeSafe, font_glyph, through which font.h gives it to C, and font_cell."""
    lines_table = line_cells()
    others = sorted([(ord(c), cell_of(c)) for c, _ in EXTRA if not 0x2500 <= ord(c) < 0x25A0] +
                    [(ord(c), cell_of(to)) for c, to in LIKE.items() if not 0x2500 <= ord(c) < 0x25A0])
    lines = [
        "// font8x16.cee - The kernel console face. GENERATED by tools/mkfont.py; edit the glyph art there and",
        "// regenerate, never this file.",
        "//",
        f"// {len(entries)} glyphs of {HEIGHT} rows: 0x{FIRST:02x}..0x{LAST:02x}, {len(EXTRA)} characters lines and bars are drawn with (cells",
        f"// 0x{EXTRA_CELL:02x} and up) and a box for everything else. The leftmost pixel of a row is bit 7. C reads it through",
        "// font_glyph (kernel/include/kernel/font.h).",
        "",
        "/// The glyph's 16 rows; an index past the table is the box's (font.h's font_index gives one in range).",
        '@export("font_glyph")',
        "fn glyph(index: u32) -> *u8 {",
        "    let i = if (index as usize < FONT.length) index as usize else FONT.length - 1;",
        "    return borrow FONT[i] as *[u8; 16] as *u8;",
        "}",
        "",
        "/// The cell a character of the screen is kept as: itself in ASCII, 0x80 and up for the others there are glyphs of,",
        f"/// 0x{BOX_CELL:02x} (the box) for the rest.",
        '@export("font_cell")',
        "fn cell(cp: u32) -> u32 {",
        f"    if (cp >= 0x{FIRST:02x} && cp <= 0x{LAST:02x}) {{",
        "        return cp;",
        "    }",
        "    if (cp >= 0x2500 && cp < 0x25a0) {",
        "        return LINES[(cp - 0x2500) as usize] as u32;",
        "    }",
        "    return match (cp) {",
        *[f"        0x{cp:04x} => 0x{c:02x}," for cp, c in others],
        f"        _ => 0x{BOX_CELL:02x},",
        "    };",
        "}",
        "",
        "/// U+2500 to U+259F, the lines and the blocks.",
        "static LINES: [u8; 160] = [",
        *["    " + ", ".join(f"0x{c:02x}" for c in lines_table[i:i + 16]) + "," for i in range(0, 160, 16)],
        "];",
        "",
        f"static FONT: [[u8; {HEIGHT}]; {len(entries)}] = [",
    ]
    for code, label, vals in entries:
        where = f"0x{code:02x} '{label}'" if code is not None else "replacement"
        body = ", ".join(f"0x{v:02x}" for v in vals)
        lines.append(f"    [{body}], // {where}")
    lines += ["];", ""]
    with open(path, "w") as f:
        f.write("\n".join(lines))


def emit_preview(entries, path, columns=16, scale=3):
    """A PPM of the whole face, so it can be looked at rather than trusted."""
    rows = (len(entries) + columns - 1) // columns
    w = columns * WIDTH * scale
    h = rows * HEIGHT * scale
    px = [[0] * w for _ in range(h)]
    for i, (_, _, vals) in enumerate(entries):
        cx = (i % columns) * WIDTH * scale
        cy = (i // columns) * HEIGHT * scale
        for y, v in enumerate(vals):
            for x in range(WIDTH):
                if v & (1 << (WIDTH - 1 - x)):
                    for dy in range(scale):
                        for dx in range(scale):
                            px[cy + y * scale + dy][cx + x * scale + dx] = 255
    with open(path, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h))
        f.write(bytes(v for row in px for v in row for _ in range(3)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", help="write the CeeSafe table here")
    ap.add_argument("--preview", help="write a PPM of the face here")
    args = ap.parse_args()
    entries = table(parse())
    if args.out:
        emit_cee(entries, args.out)
    if args.preview:
        emit_preview(entries, args.preview)
    if not args.out and not args.preview:
        ap.error("nothing to do: pass --out or --preview")


if __name__ == "__main__":
    main()
